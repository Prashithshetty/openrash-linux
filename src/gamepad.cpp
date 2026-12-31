#include "gamepad.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <vector>

namespace openrash::input {

namespace {

constexpr float kStickDeadzone = 0.16f;
constexpr float kTriggerDeadzone = 0.04f;
constexpr float kAxisEpsilon = 0.01f;

bool test_bit(const unsigned char* bits, int bit) {
    return (bits[bit / 8] & (1U << (bit % 8))) != 0;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

float normalize_stick(int32_t value, int32_t min_v, int32_t max_v) {
    if (max_v <= min_v) return 0.0f;
    const double mid = (static_cast<double>(min_v) + static_cast<double>(max_v)) * 0.5;
    const double half = (static_cast<double>(max_v) - static_cast<double>(min_v)) * 0.5;
    if (half <= 0.0) return 0.0f;
    float norm = static_cast<float>((static_cast<double>(value) - mid) / half);
    norm = std::clamp(norm, -1.0f, 1.0f);
    const float mag = std::fabs(norm);
    if (mag < kStickDeadzone) return 0.0f;
    const float scaled = (mag - kStickDeadzone) / (1.0f - kStickDeadzone);
    return std::copysign(std::clamp(scaled, 0.0f, 1.0f), norm);
}

float normalize_trigger(int32_t value, int32_t min_v, int32_t max_v) {
    if (max_v <= min_v) return 0.0f;
    float norm = static_cast<float>(static_cast<double>(value - min_v) /
                                    static_cast<double>(max_v - min_v));
    norm = std::clamp(norm, 0.0f, 1.0f);
    if (norm < kTriggerDeadzone) return 0.0f;
    return std::clamp((norm - kTriggerDeadzone) / (1.0f - kTriggerDeadzone), 0.0f, 1.0f);
}

float round3(float v) {
    return std::round(v * 1000.0f) / 1000.0f;
}

}  // namespace

std::string GamepadState::to_json() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "{\"connected\":" << (connected ? "true" : "false")
        << ",\"rumble\":" << (rumble_supported ? "true" : "false")
        << ",\"name\":\"" << json_escape(name) << "\""
        << ",\"lx\":" << round3(left_x)
        << ",\"ly\":" << round3(left_y)
        << ",\"rx\":" << round3(right_x)
        << ",\"ry\":" << round3(right_y)
        << ",\"lt\":" << round3(lt)
        << ",\"rt\":" << round3(rt)
        << ",\"dx\":" << dpad_x
        << ",\"dy\":" << dpad_y
        << ",\"btn\":{"
        << "\"a\":" << (a ? 1 : 0)
        << ",\"b\":" << (b ? 1 : 0)
        << ",\"x\":" << (x ? 1 : 0)
        << ",\"y\":" << (y ? 1 : 0)
        << ",\"lb\":" << (lb ? 1 : 0)
        << ",\"rb\":" << (rb ? 1 : 0)
        << ",\"lt\":" << (lt_btn ? 1 : 0)
        << ",\"rt\":" << (rt_btn ? 1 : 0)
        << ",\"select\":" << (select ? 1 : 0)
        << ",\"start\":" << (start ? 1 : 0)
        << ",\"mode\":" << (mode ? 1 : 0)
        << ",\"ls\":" << (ls ? 1 : 0)
        << ",\"rs\":" << (rs ? 1 : 0)
        << "}}";
    return oss.str();
}

GamepadManager::GamepadManager() {
    try_open_device();
    last_scan_ = std::chrono::steady_clock::now();
}

GamepadManager::~GamepadManager() {
    close();
}

void GamepadManager::close() {
    if (fd_ >= 0) {
        if (ff_effect_id_ >= 0 && writable_) {
            struct input_event stop{};
            stop.type = EV_FF;
            stop.code = static_cast<uint16_t>(ff_effect_id_);
            stop.value = 0;
            const ssize_t ignored = ::write(fd_, &stop, sizeof(stop));
            (void)ignored;
            ::ioctl(fd_, EVIOCRMFF, ff_effect_id_);
        }
        ::close(fd_);
    }
    fd_ = -1;
    ff_effect_id_ = -1;
    writable_ = false;
    device_path_.clear();
    for (auto& a : axes_) a = AxisInfo{};
    state_ = GamepadState{};
}

bool GamepadManager::is_gamepad_fd(int fd, std::string* out_name, bool* out_rumble) const {
    unsigned char ev_bits[(EV_MAX / 8) + 1]{};
    if (::ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) {
        return false;
    }
    if (!test_bit(ev_bits, EV_KEY) || !test_bit(ev_bits, EV_ABS)) {
        return false;
    }

    unsigned char key_bits[(KEY_MAX / 8) + 1]{};
    if (::ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) < 0) {
        return false;
    }

    const bool has_gamepad_btn = test_bit(key_bits, BTN_GAMEPAD) ||
                                 test_bit(key_bits, BTN_SOUTH) ||
                                 test_bit(key_bits, BTN_JOYSTICK);
    if (!has_gamepad_btn) {
        return false;
    }

    unsigned char abs_bits[(ABS_MAX / 8) + 1]{};
    if (::ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) < 0) {
        return false;
    }
    if (!test_bit(abs_bits, ABS_X) || !test_bit(abs_bits, ABS_Y)) {
        return false;
    }

    if (out_name) {
        char name[256]{};
        if (::ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 && name[0] != '\0') {
            *out_name = name;
        } else {
            *out_name = "Linux Gamepad";
        }
    }

    if (out_rumble) {
        bool has_ff = false;
        if (test_bit(ev_bits, EV_FF)) {
            unsigned char ff_bits[(FF_MAX / 8) + 1]{};
            if (::ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ff_bits)), ff_bits) >= 0) {
                has_ff = test_bit(ff_bits, FF_RUMBLE);
            }
        }
        *out_rumble = has_ff;
    }

    return true;
}

void GamepadManager::read_initial_axes(int fd) {
    for (auto& a : axes_) a = AxisInfo{};
    unsigned char abs_bits[(ABS_MAX / 8) + 1]{};
    if (::ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) < 0) {
        return;
    }

    for (int code = 0; code < 64 && code <= ABS_MAX; ++code) {
        if (!test_bit(abs_bits, code)) continue;
        struct input_absinfo info{};
        if (::ioctl(fd, EVIOCGABS(code), &info) == 0) {
            axes_[code].present = true;
            axes_[code].min = info.minimum;
            axes_[code].max = info.maximum;
            axes_[code].flat = info.flat;
            axes_[code].value = info.value;
        }
    }
    recompute_axes();
}

void GamepadManager::recompute_axes() {
    if (axes_[ABS_X].present) {
        state_.left_x = normalize_stick(axes_[ABS_X].value, axes_[ABS_X].min, axes_[ABS_X].max);
    }
    if (axes_[ABS_Y].present) {
        state_.left_y = normalize_stick(axes_[ABS_Y].value, axes_[ABS_Y].min, axes_[ABS_Y].max);
    }
    if (axes_[ABS_RX].present) {
        state_.right_x = normalize_stick(axes_[ABS_RX].value, axes_[ABS_RX].min, axes_[ABS_RX].max);
    }
    if (axes_[ABS_RY].present) {
        state_.right_y = normalize_stick(axes_[ABS_RY].value, axes_[ABS_RY].min, axes_[ABS_RY].max);
    }
    if (axes_[ABS_Z].present) {
        state_.lt = normalize_trigger(axes_[ABS_Z].value, axes_[ABS_Z].min, axes_[ABS_Z].max);
    }
    if (axes_[ABS_RZ].present) {
        state_.rt = normalize_trigger(axes_[ABS_RZ].value, axes_[ABS_RZ].min, axes_[ABS_RZ].max);
    }
    if (axes_[ABS_HAT0X].present) {
        const int32_t v = axes_[ABS_HAT0X].value;
        state_.dpad_x = (v < 0) ? -1 : (v > 0 ? 1 : 0);
    }
    if (axes_[ABS_HAT0Y].present) {
        const int32_t v = axes_[ABS_HAT0Y].value;
        state_.dpad_y = (v < 0) ? -1 : (v > 0 ? 1 : 0);
    }
}

bool GamepadManager::try_open_device() {
    DIR* dir = ::opendir("/dev/input");
    if (!dir) return false;

    std::vector<std::string> candidates;
    while (struct dirent* ent = ::readdir(dir)) {
        if (std::strncmp(ent->d_name, "event", 5) == 0) {
            candidates.emplace_back(std::string("/dev/input/") + ent->d_name);
        }
    }
    ::closedir(dir);

    std::sort(candidates.begin(), candidates.end());

    for (const auto& path : candidates) {
        bool rw = true;
        int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            rw = false;
            fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        }
        if (fd < 0) continue;

        std::string name;
        bool has_ff = false;
        if (is_gamepad_fd(fd, &name, &has_ff)) {
            fd_ = fd;
            writable_ = rw;
            device_path_ = path;
            ff_effect_id_ = -1;
            state_ = GamepadState{};
            state_.connected = true;
            state_.name = name;
            state_.rumble_supported = (rw && has_ff);
            read_initial_axes(fd);
            std::cout << "[GAMEPAD] Connected: " << name << " (" << path
                      << ", rumble=" << (state_.rumble_supported ? "on" : "off") << ")\n";
            return true;
        }
        ::close(fd);
    }
    return false;
}

bool GamepadManager::states_differ(const GamepadState& a, const GamepadState& b) const {
    if (a.connected != b.connected || a.rumble_supported != b.rumble_supported ||
        a.name != b.name || a.dpad_x != b.dpad_x || a.dpad_y != b.dpad_y) {
        return true;
    }
    if (a.a != b.a || a.b != b.b || a.x != b.x || a.y != b.y ||
        a.lb != b.lb || a.rb != b.rb || a.lt_btn != b.lt_btn || a.rt_btn != b.rt_btn ||
        a.select != b.select || a.start != b.start || a.mode != b.mode ||
        a.ls != b.ls || a.rs != b.rs) {
        return true;
    }
    return std::fabs(a.left_x - b.left_x) > kAxisEpsilon ||
           std::fabs(a.left_y - b.left_y) > kAxisEpsilon ||
           std::fabs(a.right_x - b.right_x) > kAxisEpsilon ||
           std::fabs(a.right_y - b.right_y) > kAxisEpsilon ||
           std::fabs(a.lt - b.lt) > kAxisEpsilon ||
           std::fabs(a.rt - b.rt) > kAxisEpsilon;
}

bool GamepadManager::poll() {
    if (fd_ < 0) {
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_scan_).count() >= 2000) {
            last_scan_ = now;
            try_open_device();
        }
    }

    if (fd_ >= 0) {
        struct input_event events[64];
        bool disconnected = false;
        while (true) {
            const ssize_t n = ::read(fd_, events, sizeof(events));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                if (errno == EINTR) {
                    continue;
                }
                disconnected = true;
                break;
            }
            if (n == 0) {
                disconnected = true;
                break;
            }
            const size_t count = static_cast<size_t>(n) / sizeof(struct input_event);
            for (size_t i = 0; i < count; ++i) {
                const auto& ev = events[i];
                if (ev.type == EV_ABS && ev.code < 64) {
                    if (axes_[ev.code].present) {
                        axes_[ev.code].value = ev.value;
                    }
                } else if (ev.type == EV_KEY) {
                    const bool down = (ev.value != 0);
                    switch (ev.code) {
                        case BTN_SOUTH:  state_.a = down; break;
                        case BTN_EAST:   state_.b = down; break;
                        case BTN_NORTH:  state_.x = down; break;
                        case BTN_WEST:   state_.y = down; break;
                        case BTN_TL:     state_.lb = down; break;
                        case BTN_TR:     state_.rb = down; break;
                        case BTN_TL2:    state_.lt_btn = down; break;
                        case BTN_TR2:    state_.rt_btn = down; break;
                        case BTN_SELECT: state_.select = down; break;
                        case BTN_START:  state_.start = down; break;
                        case BTN_MODE:   state_.mode = down; break;
                        case BTN_THUMBL: state_.ls = down; break;
                        case BTN_THUMBR: state_.rs = down; break;
                        default: break;
                    }
                }
            }
        }

        if (disconnected) {
            std::cout << "[GAMEPAD] Disconnected: " << state_.name << " (" << device_path_ << ")\n";
            close();
            last_scan_ = std::chrono::steady_clock::now();
        } else {
            recompute_axes();
        }
    }

    if (states_differ(state_, last_emitted_)) {
        last_emitted_ = state_;
        return true;
    }
    return false;
}

bool GamepadManager::rumble(const HapticEffect& effect) {
    if (fd_ < 0 || !state_.rumble_supported || !writable_) {
        return false;
    }

    const float low = std::clamp(effect.low_frequency_rumble, 0.0f, 1.0f);
    const float high = std::clamp(effect.high_frequency_rumble, 0.0f, 1.0f);

    if ((low <= 0.0f && high <= 0.0f) || effect.duration_ms == 0) {
        if (ff_effect_id_ >= 0) {
            struct input_event stop{};
            stop.type = EV_FF;
            stop.code = static_cast<uint16_t>(ff_effect_id_);
            stop.value = 0;
            return ::write(fd_, &stop, sizeof(stop)) == static_cast<ssize_t>(sizeof(stop));
        }
        return true;
    }

    struct ff_effect ff{};
    ff.type = FF_RUMBLE;
    ff.id = static_cast<int16_t>(ff_effect_id_);
    ff.u.rumble.strong_magnitude = static_cast<uint16_t>(std::lround(low * 65535.0f));
    ff.u.rumble.weak_magnitude = static_cast<uint16_t>(std::lround(high * 65535.0f));
    ff.replay.length = static_cast<uint16_t>(std::min<unsigned int>(effect.duration_ms, 5000));
    ff.replay.delay = 0;

    if (::ioctl(fd_, EVIOCSFF, &ff) < 0) {
        return false;
    }
    ff_effect_id_ = ff.id;

    struct input_event play{};
    play.type = EV_FF;
    play.code = static_cast<uint16_t>(ff_effect_id_);
    play.value = 1;
    return ::write(fd_, &play, sizeof(play)) == static_cast<ssize_t>(sizeof(play));
}

}  // namespace openrash::input
