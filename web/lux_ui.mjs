import { LuxBindingError } from "./lux.mjs";

export const LuxUiLayout = Object.freeze({ DESKTOP: 0, MOBILE: 1, TV: 2 });

export const LuxUiSection = Object.freeze({
  CONTROLS: 0,
  MENU: 1,
  SEEK_BAR: 2,
  FOCUS: 3,
  ANNOUNCEMENTS: 4,
  MODES: 5
});

export const LuxUiPresentation = Object.freeze({
  INLINE: 0,
  FULLSCREEN: 1,
  PICTURE_IN_PICTURE: 2
});

export const LuxUiDirection = Object.freeze({ UP: 0, DOWN: 1, LEFT: 2, RIGHT: 3 });

export const LuxUiEffect = Object.freeze({
  REQUEST_PRESENTATION: 0,
  BACK_TO_APP: 1,
  CUSTOM_ACTION: 2,
  MENU_CHOICE: 3,
  SKIP_AD: 4,
  SET_CAPTION_MIRRORING: 5
});

export const LuxUiIntent = Object.freeze({
  TOGGLE_PLAY: 0,
  PLAY: 1,
  PAUSE: 2,
  SEEK_STEPS: 3,
  SEEK_TO_FRACTION: 4,
  SCRUB_BEGIN: 5,
  SCRUB_MOVE: 6,
  SCRUB_END: 7,
  SCRUB_CANCEL: 8,
  SET_VOLUME: 9,
  VOLUME_STEPS: 10,
  TOGGLE_MUTE: 11,
  TOGGLE_FULLSCREEN: 12,
  SHOW_CONTROLS: 13,
  HIDE_CONTROLS: 14,
  TOGGLE_CONTROLS: 15,
  POINTER_ACTIVITY: 16,
  POINTER_ENTERED: 17,
  POINTER_LEFT: 18,
  NAVIGATE: 19,
  BACK: 20,
  ACTIVATE_FOCUSED: 21,
  ACTIVATE: 22,
  FOCUS_CONTROL: 23,
  FOCUS_TRAVERSE: 24,
  FOCUS_CHROME: 25,
  MOVE_FOCUS: 26,
  OPEN_MENU: 27,
  MENU_NAVIGATE: 28,
  MENU_BACK: 29,
  MENU_ACTIVATE: 30,
  MENU_PICK: 31,
  SKIP_AD: 32,
  ACTIVATE_CUSTOM: 33,
  PASS_BACK: 34,
  ENTER_PIP: 35,
  EXIT_PIP: 36,
  TOGGLE_PIP: 37,
  CANCEL_PIP: 38,
  APP_BACKGROUNDED: 39,
  APP_FOREGROUNDED: 40,
  TOGGLE_CAPTIONS: 41
});

export const luxUiSectionNames = Object.freeze([
  "controls", "menu", "seek_bar", "focus", "announcements", "modes"
]);

const statusInvalidArgument = 1;
const statusInvalidHandle = 2;
const statusUnsupported = 3;
const statusBufferTooSmall = 4;

const configSize = 12;
const intentSize = 24;
const frameSize = 64;
const effectSize = 24;
const initialTextCapacity = 4096;
const int32Min = -(2 ** 31);
const int32Max = 2 ** 31 - 1;

const noOptions = Object.freeze({});
const layoutNames = Object.freeze({ desktop: 0, mobile: 1, tv: 2 });

function check(status, operation) {
  if (status !== 0) {
    throw new LuxBindingError(status, operation);
  }
}

function allocate(module, size) {
  const pointer = module._malloc(Math.max(size, 1));
  if (pointer === 0) {
    throw new RangeError("Unable to allocate WASM memory");
  }
  return pointer;
}

const tableValues = new Map();

function resolveName(table, value, what) {
  if (typeof value === "number") {
    let values = tableValues.get(table);
    if (values === undefined) {
      values = new Set(Object.values(table));
      tableValues.set(table, values);
    }
    if (values.has(value)) {
      return value;
    }
  } else if (typeof value === "string" && Object.hasOwn(table, value)) {
    return table[value];
  }
  throw new TypeError(`Unknown ${what} ${String(value)}`);
}

function resolveLayout(value) {
  if (typeof value === "string" && Object.hasOwn(layoutNames, value)) {
    return layoutNames[value];
  }
  return resolveName(LuxUiLayout, value, "layout");
}

function resolveSection(value) {
  if (typeof value === "string") {
    const index = luxUiSectionNames.indexOf(value);
    if (index >= 0) {
      return index;
    }
  } else if (Number.isInteger(value) && value >= 0 && value < luxUiSectionNames.length) {
    return value;
  }
  throw new TypeError(`Unknown UI section ${String(value)}`);
}

function keyName(event) {
  const key = typeof event === "string" ? event : event?.key;
  if (typeof key !== "string") {
    return null;
  }
  if (typeof event === "object") {
    if (event.ctrlKey === true || event.metaKey === true || event.altKey === true) {
      return null;
    }
    if (key === "Tab" && event.shiftKey === true) {
      return "Shift+Tab";
    }
  }
  return key === " " ? "Space" : key;
}

export class LuxUi extends EventTarget {
  static create(player, options = {}) {
    player.ensureLive();
    const module = player.module;
    if (typeof module._lux_ui_create !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI creation");
    }
    if (player.ui !== null && player.ui !== undefined) {
      throw new LuxBindingError(statusInvalidArgument, "UI creation");
    }
    const layout = resolveLayout(options.layout ?? "desktop");
    const config = allocate(module, configSize);
    let handlePointer = 0;
    try {
      handlePointer = allocate(module, 8);
      module.HEAPU32[config >>> 2] = configSize;
      module.HEAPU32[(config >>> 2) + 1] = layout;
      module.HEAPU32[(config >>> 2) + 2] = options.rtl === true ? 1 : 0;
      module.HEAPU32[handlePointer >>> 2] = 0;
      module.HEAPU32[(handlePointer >>> 2) + 1] = 0;
      check(module._lux_ui_create(player.handle, config, handlePointer), "UI creation");
      const handle = module.HEAPU64[handlePointer >>> 3];
      let ui;
      try {
        ui = new LuxUi(player, handle, options);
      } catch (error) {
        module._lux_ui_destroy(handle);
        throw error;
      }
      player.ui = ui;
      return ui;
    } finally {
      module._free(config);
      if (handlePointer !== 0) {
        module._free(handlePointer);
      }
    }
  }

  constructor(player, handle, options) {
    super();
    const module = player.module;
    this.player = player;
    this.module = module;
    this.handle = handle;
    this.released = false;
    this.framePending = false;
    this.frameToken = null;
    this.draining = false;
    this.versions = null;
    this.sections = new Array(luxUiSectionNames.length).fill(null);
    this.clock = options.clock ?? (() => globalThis.performance.now());
    this.requestFrame = options.requestFrame ??
      (typeof globalThis.requestAnimationFrame === "function"
        ? (callback) => globalThis.requestAnimationFrame(callback)
        : null);
    this.cancelFrame = options.cancelFrame ??
      (typeof globalThis.cancelAnimationFrame === "function"
        ? (token) => globalThis.cancelAnimationFrame(token)
        : null);
    this.intentPointer = 0;
    this.framePointer = 0;
    this.effectPointer = 0;
    this.sizePointer = 0;
    this.flagPointer = 0;
    this.timePointer = 0;
    this.textPointer = 0;
    this.textCapacity = 0;
    this.runFrame = () => {
      this.framePending = false;
      this.frameToken = null;
      if (this.released) {
        return;
      }
      const frame = this.takeFrame();
      if (frame.changed !== 0) {
        this.dispatchEvent(new CustomEvent("frame", { detail: frame }));
      }
    };
    try {
      this.intentPointer = allocate(module, intentSize);
      this.framePointer = allocate(module, frameSize);
      this.effectPointer = allocate(module, effectSize);
      this.sizePointer = allocate(module, 4);
      this.flagPointer = allocate(module, 4);
      this.timePointer = allocate(module, 8);
      this.textPointer = allocate(module, initialTextCapacity);
      this.textCapacity = initialTextCapacity;
      module.HEAPU32[this.intentPointer >>> 2] = intentSize;
      module.HEAPU32[(this.intentPointer >>> 2) + 3] = 0;
      check(module._lux_ui_get_time(handle, this.timePointer), "UI clock");
      const machineMicros = Number(BigInt.asIntN(64, module.HEAPU64[this.timePointer >>> 3]));
      this.clockOffsetMicros = machineMicros - this.clock() * 1000;
    } catch (error) {
      this.freeMemory();
      throw error;
    }
  }

  freeMemory() {
    for (const name of [
      "intentPointer", "framePointer", "effectPointer", "sizePointer",
      "flagPointer", "timePointer", "textPointer"
    ]) {
      if (this[name] !== 0) {
        this.module._free(this[name]);
        this[name] = 0;
      }
    }
    this.textCapacity = 0;
  }

  ensureLive() {
    if (this.released) {
      throw new LuxBindingError(statusInvalidHandle, "disposed UI access");
    }
  }

  now() {
    return this.clock() * 1000 + this.clockOffsetMicros;
  }

  dispatch(kind, options = noOptions) {
    this.ensureLive();
    const resolved = resolveName(LuxUiIntent, kind, "intent");
    const argument = options.argument ?? 0;
    const value = options.value ?? 0;
    if (!Number.isInteger(argument) || argument < int32Min || argument > int32Max) {
      throw new TypeError("Intent argument must be a 32-bit integer");
    }
    if (typeof value !== "number") {
      throw new TypeError("Intent value must be a number");
    }
    const heap = this.module.HEAPU32;
    const base = this.intentPointer >>> 2;
    heap[base + 1] = resolved;
    heap[base + 2] = argument >>> 0;
    this.module.HEAPF64[(this.intentPointer + 16) >>> 3] = value;
    this.finish(this.module._lux_ui_dispatch(this.handle, this.intentPointer), "UI dispatch");
  }

  dispatchKey(event) {
    this.ensureLive();
    const name = keyName(event);
    if (name === null) {
      return false;
    }
    const size = this.module.lengthBytesUTF8(name);
    this.reserveText(size + 1);
    this.module.stringToUTF8(name, this.textPointer, size + 1);
    this.module.HEAPU8[this.flagPointer] = 0;
    const status = this.module._lux_ui_dispatch_key(
      this.handle, this.textPointer, size, this.flagPointer);
    const handled = this.module.HEAPU8[this.flagPointer] !== 0;
    this.finish(status, "UI key dispatch");
    return handled;
  }

  notifyPresentation(mode) {
    this.ensureLive();
    const resolved = resolveName(LuxUiPresentation, mode, "presentation mode");
    this.finish(this.module._lux_ui_notify_presentation(this.handle, resolved), "UI presentation");
  }

  finish(status, operation) {
    check(status, operation);
    this.drainEffects();
    this.scheduleFrame();
  }

  takeFrame() {
    this.ensureLive();
    const module = this.module;
    module.HEAPU32[this.framePointer >>> 2] = frameSize;
    check(module._lux_ui_take_frame(this.handle, this.framePointer), "UI frame");
    const changed = module.HEAPU32[(this.framePointer >>> 2) + 1];
    const now = Number(BigInt.asIntN(64, module.HEAPU64[(this.framePointer + 8) >>> 3]));
    const versions = new Array(luxUiSectionNames.length);
    for (let index = 0; index < versions.length; index += 1) {
      versions[index] = Number(module.HEAPU64[((this.framePointer + 16) >>> 3) + index]);
    }
    this.versions = versions;
    return Object.freeze({ changed, versions: Object.freeze(versions), now });
  }

  section(name) {
    this.ensureLive();
    const index = resolveSection(name);
    if (this.versions === null) {
      throw new LuxBindingError(statusInvalidArgument, "UI section read before the first frame");
    }
    const version = this.versions[index];
    const cached = this.sections[index];
    if (cached !== null && cached.version === version) {
      return cached.value;
    }
    const value = JSON.parse(this.readSectionText(index));
    this.sections[index] = { version, value };
    return value;
  }

  readSectionText(index) {
    const module = this.module;
    for (;;) {
      module.HEAPU32[this.sizePointer >>> 2] = this.textCapacity;
      const status = module._lux_ui_read_section(
        this.handle, index, this.textPointer, this.sizePointer);
      if (status === statusBufferTooSmall) {
        this.reserveText(module.HEAPU32[this.sizePointer >>> 2]);
        continue;
      }
      check(status, "UI section read");
      return module.UTF8ToString(this.textPointer, module.HEAPU32[this.sizePointer >>> 2]);
    }
  }

  reserveText(size) {
    if (size <= this.textCapacity) {
      return;
    }
    const pointer = allocate(this.module, size);
    this.module._free(this.textPointer);
    this.textPointer = pointer;
    this.textCapacity = size;
  }

  drainEffects() {
    if (this.draining) {
      return;
    }
    this.draining = true;
    try {
      for (;;) {
        if (this.released) {
          return;
        }
        const module = this.module;
        module.HEAPU32[this.effectPointer >>> 2] = effectSize;
        module.HEAPU32[this.sizePointer >>> 2] = this.textCapacity;
        module.HEAPU8[this.flagPointer] = 0;
        let status = module._lux_ui_poll_effect(
          this.handle, this.effectPointer, this.textPointer, this.sizePointer, this.flagPointer);
        if (status === statusBufferTooSmall) {
          this.reserveText(module.HEAPU32[this.sizePointer >>> 2]);
          module.HEAPU32[this.sizePointer >>> 2] = this.textCapacity;
          status = module._lux_ui_poll_effect(
            this.handle, this.effectPointer, this.textPointer, this.sizePointer, this.flagPointer);
        }
        check(status, "UI effect polling");
        if (module.HEAPU8[this.flagPointer] === 0) {
          return;
        }
        const base = this.effectPointer >>> 2;
        const detail = {
          kind: module.HEAPU32[base + 1],
          sequence: Number(module.HEAPU64[(this.effectPointer + 8) >>> 3]),
          presentation: module.HEAPU32[base + 4],
          enabled: module.HEAPU32[base + 5] !== 0,
          text: module.UTF8ToString(this.textPointer, module.HEAPU32[this.sizePointer >>> 2])
        };
        this.dispatchEvent(new CustomEvent("effect", { detail }));
      }
    } finally {
      this.draining = false;
    }
  }

  scheduleFrame() {
    if (this.released || this.framePending || this.requestFrame === null) {
      return;
    }
    this.framePending = true;
    this.frameToken = this.requestFrame(this.runFrame);
  }

  release() {
    if (this.released) {
      return;
    }
    this.released = true;
    if (this.framePending && this.cancelFrame !== null) {
      this.cancelFrame(this.frameToken);
    }
    this.framePending = false;
    this.frameToken = null;
    this.sections.fill(null);
    this.versions = null;
    if (this.player.ui === this) {
      this.player.ui = null;
    }
    this.freeMemory();
  }

  dispose() {
    if (this.released) {
      return;
    }
    const status = this.module._lux_ui_destroy(this.handle);
    if (status !== 0 && status !== statusInvalidHandle) {
      throw new LuxBindingError(status, "UI destruction");
    }
    this.release();
  }
}
