// Unified Linux native (evdev) + Web Gamepad API bridge for OpenRash.
// Handles analog racing controls, combat, camera/pause, menu navigation, and FF_RUMBLE haptics.

const EMPTY_BTN = Object.freeze({
  a: 0, b: 0, x: 0, y: 0, lb: 0, rb: 0, lt: 0, rt: 0,
  select: 0, start: 0, mode: 0, ls: 0, rs: 0,
});

const EMPTY_STATE = Object.freeze({
  connected: false,
  rumble: false,
  name: "",
  lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0, dx: 0, dy: 0,
  btn: EMPTY_BTN,
});

let current = { ...EMPTY_STATE, btn: { ...EMPTY_BTN } };
let prevBtn = { ...EMPTY_BTN };
let menuOwner = true; // true outside active race or while race is paused
let statusListeners = new Set();
let lastRumbleAt = 0;
let lastRumblePriority = 0;

// Menu navigation repeat timers (for holding D-pad or left stick)
let navDir = null;
let navNextAt = 0;
let navTimer = null;

function dispatchKey(key) {
  const target = document.activeElement && document.activeElement !== document.body
    ? document.activeElement
    : window;
  const ev = new KeyboardEvent("keydown", {
    key,
    code: key,
    bubbles: true,
    cancelable: true,
  });
  target.dispatchEvent(ev);
}

function activeMenuActivate() {
  const el = document.activeElement;
  if (el && el.tagName === "BUTTON" && !el.disabled && el.getClientRects().length) {
    el.click();
    return true;
  }
  if (el && el.tagName === "A" && el.getClientRects().length) {
    el.click();
    return true;
  }
  return false;
}

function getNavDir(s) {
  if (!s.connected) return null;
  if (s.dy < 0 || s.ly < -0.55) return "ArrowUp";
  if (s.dy > 0 || s.ly > 0.55) return "ArrowDown";
  if (s.dx < 0 || s.lx < -0.55) return "ArrowLeft";
  if (s.dx > 0 || s.lx > 0.55) return "ArrowRight";
  return null;
}

function tickMenuNav() {
  if (!menuOwner || !current.connected) {
    navDir = null;
    return;
  }
  const dir = getNavDir(current);
  const now = performance.now();
  if (!dir) {
    navDir = null;
    return;
  }
  if (dir !== navDir) {
    navDir = dir;
    navNextAt = now + 320;
    dispatchKey(dir);
  } else if (now >= navNextAt) {
    navNextAt = now + 120;
    dispatchKey(dir);
  }
}

function handleNativeState(raw) {
  if (!raw || typeof raw !== "object") return;
  const wasConnected = current.connected;
  const oldName = current.name;
  const next = {
    connected: !!raw.connected,
    rumble: !!raw.rumble,
    name: String(raw.name || ""),
    lx: Number(raw.lx) || 0,
    ly: Number(raw.ly) || 0,
    rx: Number(raw.rx) || 0,
    ry: Number(raw.ry) || 0,
    lt: Number(raw.lt) || 0,
    rt: Number(raw.rt) || 0,
    dx: Number(raw.dx) || 0,
    dy: Number(raw.dy) || 0,
    btn: { ...EMPTY_BTN, ...(raw.btn || {}) },
  };
  current = next;

  if (menuOwner && next.connected) {
    const justPressed = (k) => !!next.btn[k] && !prevBtn[k];
    if (justPressed("a") || justPressed("start")) {
      if (!activeMenuActivate()) dispatchKey("Enter");
    } else if (justPressed("b") || justPressed("select")) {
      dispatchKey("Escape");
    }
    tickMenuNav();
  }

  if (menuOwner) {
    prevBtn = { ...next.btn };
  }

  if (wasConnected !== next.connected || oldName !== next.name) {
    for (const fn of statusListeners) {
      try { fn(next); } catch (_) {}
    }
  }
}

function pollWebGamepad() {
  if (window.__OPENRASH_NATIVE__) return current;
  const list = navigator.getGamepads?.();
  if (!list) return current;
  const gp = [...list].find((g) => g && g.connected);
  if (!gp) {
    if (current.connected) handleNativeState(EMPTY_STATE);
    return current;
  }
  const dead = (v, dz = 0.16) => (Math.abs(v) < dz ? 0 : Math.sign(v) * ((Math.abs(v) - dz) / (1 - dz)));
  const b = (i) => (gp.buttons[i]?.pressed ? 1 : 0);
  const val = (i) => gp.buttons[i]?.value ?? 0;
  handleNativeState({
    connected: true,
    rumble: !!gp.vibrationActuator,
    name: gp.id || "Gamepad",
    lx: dead(gp.axes[0] || 0),
    ly: dead(gp.axes[1] || 0),
    rx: dead(gp.axes[2] || 0),
    ry: dead(gp.axes[3] || 0),
    lt: val(6) > 0.04 ? val(6) : 0,
    rt: val(7) > 0.04 ? val(7) : 0,
    dx: b(15) - b(14),
    dy: b(13) - b(12),
    btn: {
      a: b(0), b: b(1), x: b(2), y: b(3),
      lb: b(4), rb: b(5), lt: b(6), rt: b(7),
      select: b(8), start: b(9), ls: b(10), rs: b(11),
      mode: b(16),
    },
  });
  return current;
}

window.__openrashGamepadUpdate = handleNativeState;
if (window.__OPENRASH_GAMEPAD_STATE__) {
  handleNativeState(window.__OPENRASH_GAMEPAD_STATE__);
}

if (!navTimer) {
  navTimer = setInterval(() => {
    if (!window.__OPENRASH_NATIVE__) pollWebGamepad();
    else if (menuOwner && navDir) tickMenuNav();
  }, 40);
}

export function isGamepadConnected() {
  return current.connected;
}

export function getGamepadName() {
  return current.name;
}

export function getGamepadState() {
  return current;
}

export function onGamepadChange(fn) {
  statusListeners.add(fn);
  return () => statusListeners.delete(fn);
}

export function setMenuGamepadEnabled(enabled) {
  menuOwner = !!enabled;
  navDir = null;
  prevBtn = { ...current.btn };
}

export function triggerRumble(low = 0, high = 0, durationMs = 0, priority = 1) {
  const l = Math.max(0, Math.min(1, Number(low) || 0));
  const h = Math.max(0, Math.min(1, Number(high) || 0));
  const ms = Math.max(0, Math.min(5000, Math.round(Number(durationMs) || 0)));
  const now = performance.now();

  if (l === 0 && h === 0) {
    lastRumblePriority = 0;
  } else if (now < lastRumbleAt && priority < lastRumblePriority) {
    return;
  } else {
    lastRumbleAt = now + ms;
    lastRumblePriority = priority;
  }

  if (window.webkit?.messageHandlers?.openrash) {
    window.webkit.messageHandlers.openrash.postMessage(
      `rumble:${l.toFixed(2)}:${h.toFixed(2)}:${ms}`
    );
    return;
  }

  const list = navigator.getGamepads?.();
  const gp = list && [...list].find((g) => g && g.connected && g.vibrationActuator);
  if (gp?.vibrationActuator?.playEffect) {
    gp.vibrationActuator.playEffect("dual-rumble", {
      duration: ms,
      strongMagnitude: l,
      weakMagnitude: h,
    }).catch(() => {});
  }
}

export function createRaceGamepadReader() {
  let prev = { ...current.btn };
  let repeatDir = null;
  let repeatAt = 0;

  return {
    poll() {
      if (!window.__OPENRASH_NATIVE__) pollWebGamepad();
      const s = current;
      const b = s.btn;
      const just = (k) => !!b[k] && !prev[k];
      const now = performance.now();

      const navY = s.dy !== 0 ? s.dy : (s.ly < -0.55 ? -1 : s.ly > 0.55 ? 1 : 0);
      let menuUp = false, menuDown = false;
      if (navY !== 0) {
        if (repeatDir !== navY) {
          repeatDir = navY;
          repeatAt = now + 300;
          menuUp = navY < 0;
          menuDown = navY > 0;
        } else if (now >= repeatAt) {
          repeatAt = now + 130;
          menuUp = navY < 0;
          menuDown = navY > 0;
        }
      } else {
        repeatDir = null;
      }

      const steer = Math.max(-1, Math.min(1, s.dx !== 0 ? s.dx : s.lx));
      const throttle = Math.max(s.rt, b.a || b.rt ? 1 : 0);
      const brakeRaw = Math.max(s.lt, b.b || b.lt ? 1 : 0);
      const brake = brakeRaw > 0.08 ? brakeRaw : 0;
      const walkY = s.dy !== 0 ? -s.dy : -s.ly;

      const out = {
        connected: s.connected,
        name: s.name,
        throttle,
        brake,
        steer,
        walkY,
        punch: just("x"),
        kick: just("y"),
        punchLeft: just("lb"),
        punchRight: just("rb"),
        nitro: just("ls") || just("rs"),
        camera: just("select"),
        pause: just("start"),
        confirm: just("a"),
        back: just("b"),
        menuUp,
        menuDown,
      };
      prev = { ...b };
      return out;
    },
    sync() {
      prev = { ...current.btn };
      repeatDir = null;
    },
  };
}
