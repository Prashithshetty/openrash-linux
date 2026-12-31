#pragma once

#include "haptics.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace openrash::input {

struct GamepadState {
    bool connected = false;
    bool rumble_supported = false;
    std::string name;

    // Analog axes (normalized)
    float left_x = 0.0f;   // [-1, 1]
    float left_y = 0.0f;   // [-1, 1]
    float right_x = 0.0f;  // [-1, 1]
    float right_y = 0.0f;  // [-1, 1]
    float lt = 0.0f;       // [0, 1]
    float rt = 0.0f;       // [0, 1]
    int dpad_x = 0;        // -1, 0, 1
    int dpad_y = 0;        // -1, 0, 1

    // Standard gamepad buttons (Xbox/GameSir layout)
    bool a = false;        // BTN_SOUTH
    bool b = false;        // BTN_EAST
    bool x = false;        // BTN_NORTH (physical X on Xbox/GameSir)
    bool y = false;        // BTN_WEST  (physical Y on Xbox/GameSir)
    bool lb = false;       // BTN_TL
    bool rb = false;       // BTN_TR
    bool lt_btn = false;   // BTN_TL2 (for digital-trigger controllers)
    bool rt_btn = false;   // BTN_TR2
    bool select = false;   // BTN_SELECT (View)
    bool start = false;    // BTN_START  (Menu)
    bool mode = false;     // BTN_MODE   (Xbox)
    bool ls = false;       // BTN_THUMBL
    bool rs = false;       // BTN_THUMBR

    std::string to_json() const;
};

class GamepadManager {
public:
    GamepadManager();
    ~GamepadManager();

    GamepadManager(const GamepadManager&) = delete;
    GamepadManager& operator=(const GamepadManager&) = delete;

    // Polls the connected controller (or periodically scans /dev/input/event*).
    // Returns true if the state changed since the previous poll.
    bool poll();

    const GamepadState& state() const { return state_; }

    // Triggers dual-motor FF_RUMBLE force feedback on the connected controller.
    // Returns true if the effect was submitted to the kernel driver.
    bool rumble(const HapticEffect& effect);

    void close();

private:
    struct AxisInfo {
        bool present = false;
        int32_t min = -32768;
        int32_t max = 32767;
        int32_t flat = 0;
        int32_t value = 0;
    };

    bool try_open_device();
    bool is_gamepad_fd(int fd, std::string* out_name, bool* out_rumble) const;
    void read_initial_axes(int fd);
    void recompute_axes();
    bool states_differ(const GamepadState& a, const GamepadState& b) const;

    int fd_ = -1;
    int ff_effect_id_ = -1;
    bool writable_ = false;
    std::string device_path_;
    AxisInfo axes_[64]{};

    GamepadState state_{};
    GamepadState last_emitted_{};
    std::chrono::steady_clock::time_point last_scan_{};
};

}  // namespace openrash::input
