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

export const LuxUiThemeSection = Object.freeze({
  THEME_PALETTE: 6,
  THEME_TOKENS: 7,
  THEME_ICONS: 8,
  THEME_ANIMATIONS: 9,
  THEME_SURFACES: 10,
  THEME_FONTS: 14
});

export const LuxUiViewSection = Object.freeze({ LAYOUT: 11, PROGRESS: 12, ANIMATION: 15 });
export const LuxUiSizeSection = Object.freeze({ SIZE: 13 });

export const LuxUiScheme = Object.freeze({ DARK: 0, LIGHT: 1 });

export const LuxUiContrast = Object.freeze({ STANDARD: 0, HIGH: 1 });

export const LuxUiDensity = Object.freeze({ DESKTOP: 0, PHONE: 1, TABLET: 2, TV: 3 });

export const LuxUiMotion = Object.freeze({ FULL: 0, REDUCED: 1 });

export const LuxUiDynamicRange = Object.freeze({ SDR: 0, HDR: 1 });

export const LuxUiGamut = Object.freeze({ SRGB: 0, DISPLAY_P3: 1, REC2020: 2 });

export const LuxUiPresentation = Object.freeze({
  INLINE: 0,
  FULLSCREEN: 1,
  PICTURE_IN_PICTURE: 2
});

export const LuxUiDirection = Object.freeze({ UP: 0, DOWN: 1, LEFT: 2, RIGHT: 3 });

export const LuxUiSlot = Object.freeze({ PROGRESS: 0, LEADING: 1, TRAILING: 2 });

export const LuxUiTriState = Object.freeze({ OFF: 0, ON: 1, UNCHANGED: 2 });

export const LuxUiAdEvent = Object.freeze({
  BREAK_START: 0,
  AD_START: 1,
  PROGRESS: 2,
  SKIPPABLE_STATE_CHANGE: 3,
  PAUSE: 4,
  RESUME: 5,
  BREAK_END: 6
});

export const LuxUiAdFlag = Object.freeze({ SKIPPABLE: 1, PROVIDER_RENDERS_UI: 2, PROVIDER_OWNS_SKIP: 4 });

export const LuxUiEffect = Object.freeze({
  REQUEST_PRESENTATION: 0,
  BACK_TO_APP: 1,
  CUSTOM_ACTION: 2,
  MENU_CHOICE: 3,
  SKIP_AD: 4,
  SET_CAPTION_MIRRORING: 5,
  AD_CLICK_THROUGH: 6,
  AD_PAUSE: 7,
  AD_RESUME: 8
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
  TOGGLE_CAPTIONS: 41,
  SEEK_TO_LIVE: 42,
  AD_CLICK_THROUGH: 43,
  POINTER_TRACK_DISTANCE: 44,
  CYCLE_TIME_MODE: 45
});

export const luxUiSectionNames = Object.freeze([
  "controls", "menu", "seek_bar", "focus", "announcements", "modes"
]);

const sectionIds = new Map([
  ...luxUiSectionNames.map((name, index) => [name, index]),
  ...Object.entries(LuxUiThemeSection).map(([name, index]) => [name.toLowerCase(), index]),
  ["layout", LuxUiViewSection.LAYOUT],
  ["progress", LuxUiViewSection.PROGRESS],
  ["animation", LuxUiViewSection.ANIMATION],
  ["size", LuxUiSizeSection.SIZE]
]);

const contextFields = Object.freeze([
  ["scheme", LuxUiScheme],
  ["contrast", LuxUiContrast],
  ["density", LuxUiDensity],
  ["motion", LuxUiMotion],
  ["dynamicRange", LuxUiDynamicRange]
]);

const sectionCount = 16;
const contextsSize = 4 + contextFields.length * 4;

const statusInvalidArgument = 1;
const statusInvalidHandle = 2;
const statusUnsupported = 3;
const statusBufferTooSmall = 4;

const configSize = 16;
const intentSize = 24;
const frameSize = 16 + sectionCount * 8;
const effectSize = 24;
const adEventSize = 40;
const uint32Max = 2 ** 32 - 1;
const adEventTypes = Object.freeze({
  adbreakstart: LuxUiAdEvent.BREAK_START,
  adstart: LuxUiAdEvent.AD_START,
  adprogress: LuxUiAdEvent.PROGRESS,
  adskippablestatechange: LuxUiAdEvent.SKIPPABLE_STATE_CHANGE,
  adpause: LuxUiAdEvent.PAUSE,
  adresume: LuxUiAdEvent.RESUME,
  adbreakend: LuxUiAdEvent.BREAK_END,
  alladscompleted: LuxUiAdEvent.BREAK_END
});

function adSeconds(value) {
  return typeof value === "number" && value >= 0 ? value : Number.NaN;
}

function adCount(value) {
  return Number.isInteger(value) && value > 0 ? Math.min(value, uint32Max) : 0;
}
const initialTextCapacity = 4096;
const int32Min = -(2 ** 31);
const int32Max = 2 ** 31 - 1;

const noOptions = Object.freeze({});
const layoutNames = Object.freeze({ desktop: 0, mobile: 1, tv: 2 });
const slotNames = Object.freeze({ progress: 0, leading: 1, trailing: 2 });

function resolveSlot(value) {
  if (typeof value === "string" && Object.hasOwn(slotNames, value)) {
    return slotNames[value];
  }
  return resolveName(LuxUiSlot, value, "control slot");
}

function triState(value, what) {
  if (value === undefined) {
    return LuxUiTriState.UNCHANGED;
  }
  if (typeof value !== "boolean") {
    throw new TypeError(`Control ${what} must be a boolean`);
  }
  return value ? LuxUiTriState.ON : LuxUiTriState.OFF;
}

function controlText(value, what) {
  if (typeof value !== "string") {
    throw new TypeError(`Control ${what} must be a string`);
  }
  return value;
}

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

function upperCaseName(value) {
  return typeof value === "string" ? value.toUpperCase() : value;
}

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
    const index = sectionIds.get(value);
    if (index !== undefined) {
      return index;
    }
  } else if ([...sectionIds.values()].includes(value)) {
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
      module.HEAPU32[(config >>> 2) + 3] = options.drawsThemeLayout === true ? 1 : 0;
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
    this.sections = new Array(sectionCount).fill(null);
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
    const element = this.player.elementAwaitingPlay();
    const status = this.module._lux_ui_dispatch(this.handle, this.intentPointer);
    this.player.unlockElement(element);
    this.finish(status, "UI dispatch");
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
    const element = this.player.elementAwaitingPlay();
    const status = this.module._lux_ui_dispatch_key(
      this.handle, this.textPointer, size, this.flagPointer);
    const handled = this.module.HEAPU8[this.flagPointer] !== 0;
    this.player.unlockElement(element);
    this.finish(status, "UI key dispatch");
    return handled;
  }

  notifyPresentation(mode) {
    this.ensureLive();
    const resolved = resolveName(LuxUiPresentation, mode, "presentation mode");
    this.finish(this.module._lux_ui_notify_presentation(this.handle, resolved), "UI presentation");
  }

  reportPresentationAvailable(mode, available) {
    this.ensureLive();
    const resolved = resolveName(LuxUiPresentation, mode, "presentation mode");
    if (typeof available !== "boolean") {
      throw new TypeError("Presentation availability must be a boolean");
    }
    const module = this.module;
    if (typeof module._lux_ui_report_presentation_available !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI presentation availability");
    }
    this.finish(module._lux_ui_report_presentation_available(this.handle, resolved, available ? 1 : 0), "UI presentation availability");
  }

  reportGamut(gamut) {
    this.ensureLive();
    const resolved = resolveName(LuxUiGamut, gamut, "gamut");
    const module = this.module;
    if (typeof module._lux_ui_report_gamut !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI gamut report");
    }
    this.finish(module._lux_ui_report_gamut(this.handle, resolved), "UI gamut report");
  }

  reportContexts(contexts) {
    this.ensureLive();
    if (contexts === null || typeof contexts !== "object") {
      throw new TypeError("Contexts must be an object");
    }
    const values = contextFields.map(([field, names]) =>
      contexts[field] === undefined
        ? 0
        : resolveName(names, upperCaseName(contexts[field]), field));
    const module = this.module;
    if (typeof module._lux_ui_report_contexts !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI context report");
    }
    this.reserveText(contextsSize);
    const base = this.textPointer >>> 2;
    module.HEAPU32[base] = contextsSize;
    values.forEach((value, index) => {
      module.HEAPU32[base + 1 + index] = value;
    });
    this.finish(module._lux_ui_report_contexts(this.handle, this.textPointer), "UI context report");
  }

  reportAdEvent(event) {
    this.ensureLive();
    const module = this.module;
    if (typeof module._lux_ui_report_ad_event !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI ad event report");
    }
    const type = event?.type;
    if (typeof type !== "string" || !Object.hasOwn(adEventTypes, type)) {
      throw new TypeError(`Unknown ad event ${String(type)}`);
    }
    const flags = (event.skippable === true ? LuxUiAdFlag.SKIPPABLE : 0)
      | (event.providerRendersUi === true ? LuxUiAdFlag.PROVIDER_RENDERS_UI : 0)
      | (event.providerOwnsSkip === true ? LuxUiAdFlag.PROVIDER_OWNS_SKIP : 0);
    const pointer = allocate(module, adEventSize);
    let status;
    try {
      const base = pointer >>> 2;
      module.HEAPU32[base] = adEventSize;
      module.HEAPU32[base + 1] = adEventTypes[type];
      module.HEAPU32[base + 2] = flags;
      module.HEAPU32[base + 3] = adCount(event.podPosition);
      module.HEAPU32[base + 4] = adCount(event.podSize);
      module.HEAPU32[base + 5] = 0;
      module.HEAPF64[(pointer + 24) >>> 3] = adSeconds(event.currentTime);
      module.HEAPF64[(pointer + 32) >>> 3] = adSeconds(event.skipOffset);
      status = module._lux_ui_report_ad_event(this.handle, pointer);
    } finally {
      module._free(pointer);
    }
    this.finish(status, "UI ad event report");
  }

  registerControl(control) {
    this.ensureLive();
    const module = this.module;
    if (typeof module._lux_ui_register_control !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI control registration");
    }
    const texts = [
      controlText(control?.name, "name"),
      controlText(control?.labelKey ?? "", "label key"),
      controlText(control?.iconToken ?? "", "icon token")
    ];
    const slot = resolveSlot(control.slot ?? "trailing");
    const sizes = texts.map((text) => module.lengthBytesUTF8(text));
    const total = sizes.reduce((sum, size) => sum + size + 1, 0);
    this.reserveText(total);
    const pointers = [];
    let offset = this.textPointer;
    texts.forEach((text, index) => {
      module.stringToUTF8(text, offset, sizes[index] + 1);
      pointers.push(offset);
      offset += sizes[index] + 1;
    });
    module.HEAPU32[this.flagPointer >>> 2] = 0;
    const status = module._lux_ui_register_control(
      this.handle, pointers[0], sizes[0], pointers[1], sizes[1], pointers[2], sizes[2], slot,
      this.flagPointer);
    const controlId = module.HEAPU32[this.flagPointer >>> 2];
    this.finish(status, "UI control registration");
    return controlId;
  }

  updateControl(name, changes = noOptions) {
    this.ensureLive();
    const module = this.module;
    if (typeof module._lux_ui_update_control !== "function") {
      throw new LuxBindingError(statusUnsupported, "UI control update");
    }
    const text = controlText(name, "name");
    const visible = triState(changes.visible, "visibility");
    const enabled = triState(changes.enabled, "enabled state");
    const pressed = triState(changes.pressed, "pressed state");
    const size = module.lengthBytesUTF8(text);
    this.reserveText(size + 1);
    module.stringToUTF8(text, this.textPointer, size + 1);
    this.finish(
      module._lux_ui_update_control(this.handle, this.textPointer, size, visible, enabled, pressed),
      "UI control update");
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
    const versions = new Array(sectionCount);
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
