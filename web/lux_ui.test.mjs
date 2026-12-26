import assert from "node:assert/strict";
import { readFileSync, readdirSync } from "node:fs";
import { test } from "node:test";

import { LuxBindingError, LuxPlayer } from "./lux.mjs";
import {
  LuxUi,
  LuxUiContrast,
  LuxUiDensity,
  LuxUiDirection,
  LuxUiAdEvent,
  LuxUiAdFlag,
  LuxUiEffect,
  LuxUiGamut,
  LuxUiIntent,
  LuxUiLayout,
  LuxUiPresentation,
  LuxUiSection,
  LuxUiSizeSection,
  LuxUiSlot,
  LuxUiThemeSection,
  LuxUiTriState,
  LuxUiViewSection,
  luxUiSectionNames
} from "./lux_ui.mjs";
import { sectionSchemas, validateSection } from "./lux_ui_schema.mjs";

const repositoryRoot = new URL("../", import.meta.url);

function sectionBody(name, version) {
  return {
    controls: { version, items: [] },
    menu: { version, open: false, path: [], highlighted: 0, root: null },
    seek_bar: {
      version,
      playhead: { position_us: 0, rate: 0, anchor_us: 0 },
      duration_us: 0,
      duration_known: false,
      live: false,
      window_us: [0, 0],
      buffered_us: [],
      ad_markers: [],
      scrub: null
    },
    focus: { version, target: null, restore: "play_pause", edges: [] },
    announcements: { version, queue: [] },
    modes: {
      version,
      phase: "idle",
      spinner: false,
      error: null,
      chrome_visible: true,
      ad: {
        active: false,
        owner: "ui",
        skip: "not_skippable",
        phase: "loading",
        provider_owns_skip: false,
        show_countdown: true,
        show_pod_position: true,
        countdown_seconds: 0,
        pod_index: 0,
        pod_size: 0
      },
      presentation: "inline",
      pip: { suspended: false, held: false, restore: "inline", captions_mirrored: false },
      layout: "desktop",
      rtl: false
    }
  }[name];
}

function createModule({ withUi = true } = {}) {
  const memory = new ArrayBuffer(1024 * 1024);
  const module = {
    HEAPU8: new Uint8Array(memory),
    HEAPU32: new Uint32Array(memory),
    HEAPF64: new Float64Array(memory),
    HEAPU64: new BigUint64Array(memory),
    allocations: new Map(),
    mallocs: 0,
    callbacks: new Map(),
    nextAddress: 64,
    nextHandle: 1n,
    players: new Set(),
    uis: new Map(),
    nextUi: 1n,
    log: [],
    _malloc(size) {
      const pointer = (this.nextAddress + 7) & ~7;
      this.nextAddress = pointer + size;
      this.allocations.set(pointer, size);
      this.mallocs += 1;
      return pointer;
    },
    _free(pointer) { this.allocations.delete(pointer); },
    addFunction(callback) {
      const pointer = this.callbacks.size + 1;
      this.callbacks.set(pointer, callback);
      return pointer;
    },
    removeFunction(pointer) { this.callbacks.delete(pointer); },
    _lux_c_api_version() { return 1; },
    _lux_negotiate_version(pointer) {
      this.HEAPU32[(pointer >>> 2) + 2] = 1;
      return 0;
    },
    _lux_player_create(config, output) {
      const handle = this.nextHandle++;
      this.players.add(handle);
      this.HEAPU64[output >>> 3] = handle;
      this.notify = this.callbacks.get(this.HEAPU32[(config >>> 2) + 1]);
      this.notifyToken = this.HEAPU32[(config >>> 2) + 2];
      return 0;
    },
    _lux_player_destroy(handle) {
      if (!this.players.delete(handle)) return 2;
      for (const [ui, state] of this.uis) {
        if (state.player === handle) this.uis.delete(ui);
      }
      return 0;
    },
    _lux_player_poll_entry_with_detail(handle, entry, detail, detailSize, available) {
      this.HEAPU8[available] = 0;
      return 0;
    },
    UTF8ToString(pointer, size) {
      return new TextDecoder().decode(this.HEAPU8.subarray(pointer, pointer + size));
    },
    stringToUTF8(value, pointer, size) {
      const bytes = new TextEncoder().encode(value);
      this.HEAPU8.set(bytes.subarray(0, size - 1), pointer);
      this.HEAPU8[pointer + Math.min(bytes.length, size - 1)] = 0;
      return Math.min(bytes.length, size - 1);
    },
    lengthBytesUTF8(value) { return new TextEncoder().encode(value).length; },
    now: 1000000n,
    effects: [],
    keys: new Map([["Space", true], ["Shift+Tab", true], ["k", true]]),
    sections: Object.fromEntries(luxUiSectionNames.map((name) => [name, { version: 1, body: sectionBody(name, 1) }])),
    taken: 0,
    previousVersions: null,
    copyText(text, output, sizePointer) {
      const bytes = new TextEncoder().encode(text);
      const capacity = this.HEAPU32[sizePointer >>> 2];
      this.HEAPU32[sizePointer >>> 2] = bytes.length;
      if (output === 0 || capacity < bytes.length) return bytes.length === 0 ? 0 : 4;
      this.HEAPU8.set(bytes, output);
      return 0;
    }
  };
  if (!withUi) {
    return module;
  }
  module._lux_ui_create = function (player, config, output) {
    if (!this.players.has(player)) return 2;
    for (const state of this.uis.values()) {
      if (state.player === player) return 1;
    }
    const handle = this.nextUi++;
    this.uis.set(handle, {
      player,
      config: { size: this.HEAPU32[config >>> 2], layout: this.HEAPU32[(config >>> 2) + 1], rtl: this.HEAPU32[(config >>> 2) + 2], drawsThemeLayout: this.HEAPU32[(config >>> 2) + 3] }
    });
    this.HEAPU64[output >>> 3] = handle;
    return 0;
  };
  module._lux_ui_destroy = function (ui) {
    return this.uis.delete(ui) ? 0 : 2;
  };
  module._lux_ui_dispatch = function (ui, intent) {
    if (!this.uis.has(ui)) return 2;
    const base = intent >>> 2;
    const record = {
      size: this.HEAPU32[base],
      kind: this.HEAPU32[base + 1],
      argument: new Int32Array(this.HEAPU32.buffer, intent + 8, 1)[0],
      reserved: this.HEAPU32[base + 3],
      value: this.HEAPF64[(intent + 16) >>> 3]
    };
    this.log.push(record);
    if (record.kind === LuxUiIntent.TOGGLE_FULLSCREEN) {
      this.effects.push({ kind: LuxUiEffect.REQUEST_PRESENTATION, presentation: LuxUiPresentation.FULLSCREEN, enabled: 0, text: "" });
    }
    if (record.kind === LuxUiIntent.ACTIVATE_CUSTOM) {
      this.effects.push({ kind: LuxUiEffect.CUSTOM_ACTION, presentation: 0, enabled: 0, text: this.customText ?? "share" });
    }
    return 0;
  };
  module._lux_ui_dispatch_key = function (ui, key, keySize, handled) {
    if (!this.uis.has(ui)) return 2;
    const name = this.UTF8ToString(key, keySize);
    this.log.push({ key: name });
    this.HEAPU8[handled] = this.keys.has(name) ? 1 : 0;
    return 0;
  };
  module._lux_ui_report_presentation_available = function (ui, presentation, available) {
    if (!this.uis.has(ui)) return 2;
    if (presentation < 1 || presentation > 2) return 1;
    this.log.push({ presentation, available });
    return 0;
  };
  module._lux_ui_notify_presentation = function (ui, presentation) {
    if (!this.uis.has(ui)) return 2;
    if (presentation > 2) return 1;
    this.log.push({ presentation });
    return 0;
  };
  module._lux_ui_report_gamut = function (ui, gamut) {
    if (!this.uis.has(ui)) return 2;
    if (gamut > 2) return 1;
    this.log.push({ gamut });
    return 0;
  };
  module._lux_ui_report_contexts = function (ui, contexts) {
    if (!this.uis.has(ui)) return 2;
    const base = contexts >>> 2;
    const [size, scheme, contrast, density, motion, dynamicRange] =
      Array.from(this.HEAPU32.subarray(base, base + 6));
    this.log.push({ contexts: { size, scheme, contrast, density, motion, dynamicRange } });
    return 0;
  };
  module._lux_ui_report_ad_event = function (ui, event) {
    if (!this.uis.has(ui)) return 2;
    const base = event >>> 2;
    this.log.push({
      ad: [...this.HEAPU32.subarray(base, base + 6)],
      position: this.HEAPF64[(event + 24) >>> 3],
      skipOffset: this.HEAPF64[(event + 32) >>> 3]
    });
    return 0;
  };
  module._lux_ui_take_frame = function (ui, frame) {
    if (!this.uis.has(ui)) return 2;
    if (this.HEAPU32[frame >>> 2] < 64) return 1;
    Object.values(LuxUiViewSection).forEach((section, index) => {
      this.HEAPU64[((frame + 16) >>> 3) + section] = BigInt(index + 1);
    });
    let changed = 0;
    luxUiSectionNames.forEach((name, index) => {
      const version = this.sections[name].version;
      this.HEAPU64[((frame + 16) >>> 3) + index] = BigInt(version);
      if (this.previousVersions === null || this.previousVersions[index] !== version) changed |= 1 << index;
    });
    this.previousVersions = luxUiSectionNames.map((name) => this.sections[name].version);
    const sizeEnd = 16 + ((LuxUiSizeSection.SIZE + 1) * 8);
    if (this.size !== undefined && this.HEAPU32[frame >>> 2] >= sizeEnd) {
      this.HEAPU64[((frame + 16) >>> 3) + LuxUiSizeSection.SIZE] = BigInt(this.size.version);
      if (this.previousSizeVersion !== this.size.version) changed |= 1 << LuxUiSizeSection.SIZE;
      this.previousSizeVersion = this.size.version;
      this.pinnedSize = JSON.stringify(this.size);
    }
    this.HEAPU32[(frame >>> 2) + 1] = changed;
    this.HEAPU64[(frame + 8) >>> 3] = BigInt.asUintN(64, this.now);
    this.taken += 1;
    this.pinned = Object.fromEntries(luxUiSectionNames.map((name) => [name, JSON.stringify(this.sections[name].body)]));
    return 0;
  };
  module._lux_ui_read_section = function (ui, section, json, sizePointer) {
    if (!this.uis.has(ui)) return 2;
    if (section === LuxUiSizeSection.SIZE && this.pinnedSize !== undefined) {
      this.sectionReads = (this.sectionReads ?? 0) + 1;
      return this.copyText(this.pinnedSize, json, sizePointer);
    }
    const viewSection = Object.entries(LuxUiViewSection).find(([, id]) => id === section);
    if (viewSection !== undefined) {
      return this.copyText(JSON.stringify({ version: 1, name: viewSection[0] }), json, sizePointer);
    }
    if (this.pinned === undefined || section >= luxUiSectionNames.length) return 1;
    this.sectionReads = (this.sectionReads ?? 0) + 1;
    return this.copyText(this.pinned[luxUiSectionNames[section]], json, sizePointer);
  };
  module._lux_ui_poll_effect = function (ui, effect, text, sizePointer, available) {
    if (!this.uis.has(ui)) return 2;
    const front = this.effects[0];
    if (front === undefined) {
      this.HEAPU8[available] = 0;
      this.HEAPU32[sizePointer >>> 2] = 0;
      return 0;
    }
    this.HEAPU8[available] = 1;
    const status = this.copyText(front.text, text, sizePointer);
    if (status !== 0) return status;
    this.effects.shift();
    this.effectSequence = (this.effectSequence ?? 0n) + 1n;
    this.HEAPU32[(effect >>> 2) + 1] = front.kind;
    this.HEAPU64[(effect + 8) >>> 3] = this.effectSequence;
    this.HEAPU32[(effect >>> 2) + 4] = front.presentation;
    this.HEAPU32[(effect >>> 2) + 5] = front.enabled;
    return 0;
  };
  module._lux_ui_register_control = function (ui, name, nameSize, label, labelSize, icon, iconSize, slot, controlId) {
    if (!this.uis.has(ui)) return 2;
    const control = {
      name: this.UTF8ToString(name, nameSize),
      labelKey: this.UTF8ToString(label, labelSize),
      iconToken: this.UTF8ToString(icon, iconSize),
      slot
    };
    this.controls ??= [];
    if (control.name === "" || slot > 2 || this.controls.some((entry) => entry.name === control.name)) return 1;
    this.controls.push(control);
    this.log.push({ register: control });
    this.HEAPU32[controlId >>> 2] = 63 + this.controls.length;
    return 0;
  };
  module._lux_ui_update_control = function (ui, name, nameSize, visible, enabled, pressed) {
    if (!this.uis.has(ui)) return 2;
    const text = this.UTF8ToString(name, nameSize);
    if (!(this.controls ?? []).some((entry) => entry.name === text)) return 1;
    this.log.push({ update: { name: text, visible, enabled, pressed } });
    return 0;
  };
  module._lux_ui_get_time = function (ui, output) {
    if (!this.uis.has(ui)) return 2;
    this.HEAPU64[output >>> 3] = BigInt.asUintN(64, this.now);
    return 0;
  };
  return module;
}

function manualFrames() {
  const frames = {
    pending: [],
    cancelled: 0,
    requested: 0,
    request(callback) {
      frames.requested += 1;
      frames.pending.push(callback);
      return frames.requested;
    },
    cancel() {
      frames.cancelled += 1;
      frames.pending.length = 0;
    },
    run() {
      const callbacks = frames.pending.splice(0);
      callbacks.forEach((callback) => callback());
    }
  };
  return frames;
}

function setup(options = {}) {
  const module = createModule(options.module);
  const player = LuxPlayer.create(module);
  const frames = manualFrames();
  const ui = LuxUi.create(player, {
    layout: "desktop",
    clock: () => frames.clock ?? 0,
    requestFrame: frames.request,
    cancelFrame: frames.cancel,
    ...options.ui
  });
  return { module, player, frames, ui };
}

function teardown({ player, ui }) {
  ui.dispose();
  player.dispose();
}

function header(name) {
  return readFileSync(new URL(name, repositoryRoot), "utf8");
}

function abiConstants(prefix) {
  const constants = {};
  for (const match of header("umbra/c_api/include/umbra/c_api/abi.h").matchAll(
    new RegExp(`#define ${prefix}([A-Z0-9_]+) (\\d+)`, "g"))) {
    constants[match[1]] = Number(match[2]);
  }
  return constants;
}

test("the constant tables equal the C ABI", () => {
  const tables = [
    ["LUX_UI_LAYOUT_", LuxUiLayout],
    ["LUX_UI_GAMUT_", LuxUiGamut],
    ["LUX_UI_PRESENTATION_", LuxUiPresentation],
    ["LUX_UI_DIRECTION_", LuxUiDirection],
    ["LUX_UI_SLOT_", LuxUiSlot],
    ["LUX_UI_TRISTATE_", LuxUiTriState],
    ["LUX_UI_AD_EVENT_", LuxUiAdEvent],
    ["LUX_UI_AD_FLAG_", LuxUiAdFlag],
    ["LUX_UI_EFFECT_", LuxUiEffect],
    ["LUX_UI_INTENT_", LuxUiIntent]
  ];
  for (const [prefix, table] of tables) {
    assert.deepEqual({ ...table }, abiConstants(prefix), prefix);
  }
  const sections = abiConstants("LUX_UI_SECTION_");
  assert.deepEqual({ ...LuxUiSection, ...LuxUiThemeSection, ...LuxUiViewSection, ...LuxUiSizeSection }, sections);
  assert.deepEqual(luxUiSectionNames.map((name) => sections[name.toUpperCase()]), [0, 1, 2, 3, 4, 5]);
});

test("a renderer built against the view model sections keeps its frame size and ignores theme sections", () => {
  const sections = abiConstants("LUX_UI_SECTION_");
  const modelSections = Object.keys(LuxUiSection).length;
  assert.equal(modelSections, luxUiSectionNames.length);
  assert.ok(Object.keys(sections).length > modelSections);
  for (const name of [...Object.keys(LuxUiThemeSection), ...Object.keys(LuxUiSizeSection)]) {
    assert.ok(sections[name] >= modelSections, name);
  }
  const context = setup();
  assert.equal(context.ui.takeFrame().versions.length, Object.keys(sections).length);
  teardown(context);
});

test("the size section has its own version and parses once for it", () => {
  const context = setup();
  const size = { version: 1, active: true, mode: "dynamic", latched: false, aspect_ratio: { width: 16, height: 9 } };
  context.module.size = size;
  const bit = 1 << LuxUiSizeSection.SIZE;
  const first = context.ui.takeFrame();
  assert.equal(first.changed & bit, bit);
  assert.equal(first.versions.length, Object.keys(abiConstants("LUX_UI_SECTION_")).length);
  const parsed = context.ui.section("size");
  assert.deepEqual(parsed, size);
  assert.equal(context.ui.section(LuxUiSizeSection.SIZE), parsed);
  assert.equal(context.module.sectionReads, 1);
  assert.equal(context.ui.takeFrame().changed & bit, 0);
  context.module.size = { ...size, version: 2, latched: true, aspect_ratio: { width: 4, height: 3 } };
  assert.equal(context.ui.takeFrame().changed, bit);
  assert.deepEqual(context.ui.section("size").aspect_ratio, { width: 4, height: 3 });
  assert.equal(context.module.sectionReads, 2);
  teardown(context);
});

test("the widest gamut is reported by name or number", () => {
  const context = setup();
  const { module, ui } = context;
  ui.reportGamut("DISPLAY_P3");
  ui.reportGamut(LuxUiGamut.REC2020);
  ui.reportGamut("SRGB");
  assert.deepEqual(module.log, [{ gamut: 1 }, { gamut: 2 }, { gamut: 0 }]);
  assert.throws(() => ui.reportGamut("p3"), TypeError);
  assert.throws(() => ui.reportGamut(3), TypeError);
  teardown(context);
});

test("the layout, progress and animation sections are read by name or number", () => {
  const sections = abiConstants("LUX_UI_SECTION_");
  assert.deepEqual({ ...LuxUiViewSection }, {
    LAYOUT: sections.LAYOUT, PROGRESS: sections.PROGRESS, ANIMATION: sections.ANIMATION
  });
  const context = setup();
  context.ui.takeFrame();
  assert.equal(context.ui.section("layout").name, "LAYOUT");
  assert.equal(context.ui.section(LuxUiViewSection.PROGRESS).name, "PROGRESS");
  assert.equal(context.ui.section("animation").name, "ANIMATION");
  assert.deepEqual(
    Object.keys(LuxUiThemeSection).map((name) => name.toLowerCase()),
    ["theme_palette", "theme_tokens", "theme_icons", "theme_animations", "theme_surfaces", "theme_fonts"]);
  for (const name of Object.keys(LuxUiThemeSection)) {
    assert.throws(() => context.ui.section(name.toLowerCase()), { status: 1 });
  }
  teardown(context);
});

test("renderer contexts are reported by name or number", () => {
  const context = setup();
  const { module, ui } = context;
  ui.reportContexts({});
  ui.reportContexts({ scheme: "light", contrast: "high", density: "tv", motion: "reduced", dynamicRange: "hdr" });
  ui.reportContexts({ density: LuxUiDensity.TABLET, contrast: LuxUiContrast.HIGH });
  assert.deepEqual(module.log.map((entry) => entry.contexts), [
    { size: 24, scheme: 0, contrast: 0, density: 0, motion: 0, dynamicRange: 0 },
    { size: 24, scheme: 1, contrast: 1, density: 3, motion: 1, dynamicRange: 1 },
    { size: 24, scheme: 0, contrast: 1, density: 2, motion: 0, dynamicRange: 0 }
  ]);
  assert.throws(() => ui.reportContexts(), TypeError);
  assert.throws(() => ui.reportContexts({ scheme: "sepia" }), TypeError);
  assert.throws(() => ui.reportContexts({ density: 4 }), TypeError);
  teardown(context);
});

test("a context report names a module built without it", () => {
  const module = createModule();
  delete module._lux_ui_report_contexts;
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  assert.throws(() => ui.reportContexts({}), (error) => error instanceof LuxBindingError && error.status === 3);
  teardown({ player, ui });
});

test("an ad event crosses as one fixed struct", () => {
  const context = setup();
  const { module, ui } = context;
  ui.reportAdEvent({
    type: "adstart", podPosition: 1, podSize: 3, skipOffset: 5, skippable: true, providerRendersUi: true,
    providerOwnsSkip: true
  });
  ui.reportAdEvent({ type: "adprogress", currentTime: 2.5, podPosition: -1, podSize: 1.5 });
  ui.reportAdEvent({ type: "alladscompleted", currentTime: Number.NaN });
  assert.deepEqual(module.log[0], {
    ad: [40, LuxUiAdEvent.AD_START, 7, 1, 3, 0], position: Number.NaN, skipOffset: 5
  });
  assert.deepEqual(module.log[1], {
    ad: [40, LuxUiAdEvent.PROGRESS, 0, 0, 0, 0], position: 2.5, skipOffset: Number.NaN
  });
  assert.equal(module.log[2].ad[1], LuxUiAdEvent.BREAK_END);
  assert.throws(() => ui.reportAdEvent({ type: "adquartile" }), TypeError);
  assert.throws(() => ui.reportAdEvent(null), TypeError);
  teardown(context);
});

test("an ad event report names a module built without it", () => {
  const module = createModule();
  delete module._lux_ui_report_ad_event;
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  assert.throws(() => ui.reportAdEvent({ type: "adbreakstart" }),
    (error) => error instanceof LuxBindingError && error.status === 3);
  teardown({ player, ui });
});

test("a gamut report names a module built without it", () => {
  const module = createModule();
  delete module._lux_ui_report_gamut;
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  assert.throws(() => ui.reportGamut("SRGB"), (error) => error instanceof LuxBindingError && error.status === 3);
  teardown({ player, ui });
});

test("creation passes the layout and direction and refuses a second UI", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { layout: "tv", rtl: true, requestFrame: null });
  const [state] = module.uis.values();
  assert.deepEqual(state.config, { size: 16, layout: LuxUiLayout.TV, rtl: 1, drawsThemeLayout: 0 });
  assert.throws(() => LuxUi.create(player), (error) => error instanceof LuxBindingError && error.status === 1);
  ui.dispose();
  const mobile = LuxUi.create(player, { layout: LuxUiLayout.MOBILE, drawsThemeLayout: true, requestFrame: null });
  assert.equal([...module.uis.values()][0].config.layout, LuxUiLayout.MOBILE);
  assert.equal([...module.uis.values()][0].config.drawsThemeLayout, 1);
  mobile.dispose();
  assert.throws(() => LuxUi.create(player, { layout: "wide" }), TypeError);
  assert.equal(module.uis.size, 0);
  player.dispose();
});

test("creation reports a module built without the UI", () => {
  const module = createModule({ withUi: false });
  const player = LuxPlayer.create(module);
  assert.throws(() => LuxUi.create(player), (error) => error instanceof LuxBindingError && error.status === 3);
  player.dispose();
});

test("creation fails on a disposed player and releases memory on failure", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  player.dispose();
  assert.throws(() => LuxUi.create(player), LuxBindingError);
  assert.equal(module.uis.size, 0);
});

test("dispatch writes one reused intent and passes its arguments through", () => {
  const context = setup();
  const { module, ui } = context;
  ui.dispatch("SEEK_STEPS", { argument: -3 });
  ui.dispatch(LuxUiIntent.SCRUB_MOVE, { value: 0.25 });
  ui.dispatch("TOGGLE_PLAY");
  assert.deepEqual(module.log, [
    { size: 24, kind: LuxUiIntent.SEEK_STEPS, argument: -3, reserved: 0, value: 0 },
    { size: 24, kind: LuxUiIntent.SCRUB_MOVE, argument: 0, reserved: 0, value: 0.25 },
    { size: 24, kind: LuxUiIntent.TOGGLE_PLAY, argument: 0, reserved: 0, value: 0 }
  ]);
  const before = module.mallocs;
  for (let index = 0; index < 100; index += 1) {
    ui.dispatch("SCRUB_MOVE", { value: index / 100 });
  }
  assert.equal(module.mallocs, before);
  teardown(context);
});

test("dispatch rejects intents it cannot encode before reaching the module", () => {
  const context = setup();
  const { module, ui } = context;
  assert.throws(() => ui.dispatch("NOT_AN_INTENT"), TypeError);
  assert.throws(() => ui.dispatch(99), TypeError);
  assert.throws(() => ui.dispatch(LuxUiIntent.ACTIVATE, { argument: 1.5 }), TypeError);
  assert.throws(() => ui.dispatch(LuxUiIntent.ACTIVATE, { argument: 2 ** 31 }), TypeError);
  assert.throws(() => ui.dispatch(LuxUiIntent.SET_VOLUME, { value: "loud" }), TypeError);
  assert.deepEqual(module.log, []);
  teardown(context);
});

test("an effect reaches its listener before dispatch returns", () => {
  const context = setup();
  const { ui } = context;
  const seen = [];
  ui.addEventListener("effect", (event) => seen.push(event.detail));
  ui.dispatch("TOGGLE_FULLSCREEN");
  assert.deepEqual(seen, [{
    kind: LuxUiEffect.REQUEST_PRESENTATION,
    sequence: 1,
    presentation: LuxUiPresentation.FULLSCREEN,
    enabled: false,
    text: ""
  }]);
  ui.dispatch("TOGGLE_FULLSCREEN");
  assert.equal(seen[1].sequence, 2);
  teardown(context);
});

test("effects drain in order and their text may be larger than the buffer", () => {
  const context = setup();
  const { module, ui } = context;
  const long = "é".repeat(5000);
  const seen = [];
  ui.addEventListener("effect", (event) => seen.push(event.detail.text));
  module.customText = long;
  ui.dispatch("ACTIVATE_CUSTOM", { argument: 64 });
  module.customText = "share";
  ui.dispatch("ACTIVATE_CUSTOM", { argument: 64 });
  assert.deepEqual(seen, [long, "share"]);
  teardown(context);
});

test("an effect raised while a listener runs is delivered after it", () => {
  const context = setup();
  const { ui } = context;
  const order = [];
  ui.addEventListener("effect", (event) => {
    order.push(`start ${event.detail.sequence}`);
    if (event.detail.sequence === 1) {
      ui.dispatch("TOGGLE_FULLSCREEN");
    }
    order.push(`end ${event.detail.sequence}`);
  });
  ui.dispatch("TOGGLE_FULLSCREEN");
  assert.deepEqual(order, ["start 1", "end 1", "start 2", "end 2"]);
  teardown(context);
});

test("keys map to the shared names and report whether the map handled them", () => {
  const context = setup();
  const { module, ui } = context;
  assert.equal(ui.dispatchKey({ key: " " }), true);
  assert.equal(ui.dispatchKey({ key: "Tab", shiftKey: true }), true);
  assert.equal(ui.dispatchKey({ key: "k" }), true);
  assert.equal(ui.dispatchKey({ key: "z" }), false);
  assert.equal(ui.dispatchKey("k"), true);
  assert.equal(ui.dispatchKey({ key: "k", ctrlKey: true }), false);
  assert.equal(ui.dispatchKey({ key: "k", metaKey: true }), false);
  assert.equal(ui.dispatchKey({ key: "k", altKey: true }), false);
  assert.equal(ui.dispatchKey({}), false);
  assert.deepEqual(module.log, [
    { key: "Space" }, { key: "Shift+Tab" }, { key: "k" }, { key: "z" }, { key: "k" }
  ]);
  teardown(context);
});

test("a key dispatch also delivers effects", () => {
  const context = setup();
  const { module, ui } = context;
  module.effects.push({ kind: LuxUiEffect.BACK_TO_APP, presentation: 0, enabled: 0, text: "" });
  const kinds = [];
  ui.addEventListener("effect", (event) => kinds.push(event.detail.kind));
  ui.dispatchKey({ key: "k" });
  assert.deepEqual(kinds, [LuxUiEffect.BACK_TO_APP]);
  teardown(context);
});

test("the host reports which presentation modes it can enter", () => {
  const context = setup();
  const { module, ui } = context;
  ui.reportPresentationAvailable("PICTURE_IN_PICTURE", true);
  ui.reportPresentationAvailable(LuxUiPresentation.FULLSCREEN, false);
  assert.deepEqual(module.log, [{ presentation: 2, available: 1 }, { presentation: 1, available: 0 }]);
  assert.throws(() => ui.reportPresentationAvailable("windowed", true), TypeError);
  assert.throws(() => ui.reportPresentationAvailable("FULLSCREEN", 1), TypeError);
  teardown(context);
});

test("a presentation availability report names a module built without it", () => {
  const module = createModule();
  delete module._lux_ui_report_presentation_available;
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  assert.throws(() => ui.reportPresentationAvailable("FULLSCREEN", true),
    (error) => error instanceof LuxBindingError && error.status === 3);
  teardown({ player, ui });
});

test("the platform's presentation changes are reported by name or number", () => {
  const context = setup();
  const { module, ui } = context;
  ui.notifyPresentation("FULLSCREEN");
  ui.notifyPresentation(LuxUiPresentation.INLINE);
  ui.notifyPresentation("PICTURE_IN_PICTURE");
  assert.deepEqual(module.log, [{ presentation: 1 }, { presentation: 0 }, { presentation: 2 }]);
  assert.throws(() => ui.notifyPresentation("windowed"), TypeError);
  assert.throws(() => ui.notifyPresentation(3), TypeError);
  teardown(context);
});

test("a custom control is registered with its texts and slot and returns its control id", () => {
  const context = setup();
  const { module, ui } = context;
  assert.equal(ui.registerControl({ name: "share", labelKey: "control.share", iconToken: "icon.share" }), 64);
  assert.equal(ui.registerControl({ name: "chapitre é", slot: "leading" }), 65);
  assert.equal(ui.registerControl({ name: "cast", slot: LuxUiSlot.PROGRESS }), 66);
  assert.deepEqual(module.log, [
    { register: { name: "share", labelKey: "control.share", iconToken: "icon.share", slot: LuxUiSlot.TRAILING } },
    { register: { name: "chapitre é", labelKey: "", iconToken: "", slot: LuxUiSlot.LEADING } },
    { register: { name: "cast", labelKey: "", iconToken: "", slot: LuxUiSlot.PROGRESS } }
  ]);
  assert.throws(() => ui.registerControl({ name: "share" }), (error) => error instanceof LuxBindingError && error.status === 1);
  assert.throws(() => ui.registerControl({ name: "other", slot: "middle" }), TypeError);
  assert.throws(() => ui.registerControl({ labelKey: "control.share" }), TypeError);
  assert.throws(() => ui.registerControl(null), TypeError);
  assert.equal(module.log.length, 3);
  teardown(context);
});

test("a control update sends only the fields it sets and delivers effects", () => {
  const context = setup();
  const { module, ui } = context;
  ui.registerControl({ name: "share" });
  module.log.length = 0;
  module.effects.push({ kind: LuxUiEffect.CUSTOM_ACTION, presentation: 0, enabled: 0, text: "share" });
  const names = [];
  ui.addEventListener("effect", (event) => names.push(event.detail.text));
  ui.updateControl("share", { visible: false, pressed: true });
  ui.updateControl("share");
  assert.deepEqual(module.log, [
    { update: { name: "share", visible: LuxUiTriState.OFF, enabled: LuxUiTriState.UNCHANGED, pressed: LuxUiTriState.ON } },
    { update: { name: "share", visible: LuxUiTriState.UNCHANGED, enabled: LuxUiTriState.UNCHANGED, pressed: LuxUiTriState.UNCHANGED } }
  ]);
  assert.deepEqual(names, ["share"]);
  assert.throws(() => ui.updateControl("missing", { visible: true }), (error) => error instanceof LuxBindingError && error.status === 1);
  assert.throws(() => ui.updateControl("share", { enabled: "no" }), TypeError);
  assert.throws(() => ui.updateControl(7), TypeError);
  teardown(context);
});

test("custom controls report a module built without them", () => {
  const module = createModule();
  delete module._lux_ui_register_control;
  delete module._lux_ui_update_control;
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  assert.throws(() => ui.registerControl({ name: "share" }), (error) => error instanceof LuxBindingError && error.status === 3);
  assert.throws(() => ui.updateControl("share"), (error) => error instanceof LuxBindingError && error.status === 3);
  teardown({ player, ui });
});

test("the first frame marks all six sections and carries the machine clock", () => {
  const context = setup();
  const frame = context.ui.takeFrame();
  assert.equal(frame.changed, 0b111111);
  assert.deepEqual([...frame.versions], [1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 1, 2, 0, 0, 3]);
  assert.equal(frame.now, 1000000);
  assert.ok(Object.isFrozen(frame));
  assert.equal(context.ui.takeFrame().changed, 0);
  teardown(context);
});

test("sections parse once per version and read the pinned snapshot", () => {
  const context = setup();
  const { module, ui } = context;
  assert.throws(() => ui.section("modes"), (error) => error instanceof LuxBindingError && error.status === 1);
  ui.takeFrame();
  const first = ui.section("modes");
  assert.equal(ui.section("modes"), first);
  assert.equal(ui.section(LuxUiSection.MODES), first);
  assert.equal(module.sectionReads, 1);
  module.sections.modes = { version: 2, body: { ...sectionBody("modes", 2), phase: "playing" } };
  assert.equal(ui.section("modes"), first);
  const frame = ui.takeFrame();
  assert.equal(frame.changed, 1 << LuxUiSection.MODES);
  const second = ui.section("modes");
  assert.notEqual(second, first);
  assert.equal(second.phase, "playing");
  assert.equal(ui.section("modes"), second);
  assert.equal(module.sectionReads, 2);
  assert.throws(() => ui.section("toolbar"), TypeError);
  assert.throws(() => ui.section(99), TypeError);
  teardown(context);
});

test("a section larger than the buffer is read in full", () => {
  const context = setup();
  const { module, ui } = context;
  const items = Array.from({ length: 400 }, (_, index) => ({
    control_id: 64 + index,
    name: `custom_${index}`,
    kind: "custom",
    role: "button",
    slot: "trailing",
    visible: true,
    enabled: true,
    focusable: true,
    pressed: null,
    expanded: null,
    label_key: "control.custom",
    icon_token: "icon.dot"
  }));
  module.sections.controls = { version: 3, body: { version: 3, items } };
  ui.takeFrame();
  assert.equal(ui.section("controls").items.length, 400);
  assert.deepEqual(validateSection("controls", ui.section("controls")), []);
  teardown(context);
});

test("a notify schedules one frame and the frame raises one event when a section changed", () => {
  const context = setup();
  const { module, frames, ui } = context;
  const events = [];
  ui.addEventListener("frame", (event) => events.push(event.detail));
  module.notify(module.notifyToken);
  module.notify(module.notifyToken);
  module.notify(module.notifyToken);
  assert.equal(frames.requested, 1);
  frames.run();
  assert.equal(events.length, 1);
  assert.equal(events[0].changed, 0b111111);
  module.notify(module.notifyToken);
  frames.run();
  assert.equal(events.length, 1);
  assert.equal(module.taken, 2);
  module.sections.focus = { version: 2, body: sectionBody("focus", 2) };
  module.notify(module.notifyToken);
  frames.run();
  assert.equal(events.length, 2);
  assert.equal(events[1].changed, 1 << LuxUiSection.FOCUS);
  teardown(context);
});

test("every input schedules a frame and a frame in flight is not duplicated", () => {
  const context = setup();
  const { frames, ui } = context;
  ui.dispatch("TOGGLE_PLAY");
  ui.dispatchKey({ key: "k" });
  ui.notifyPresentation("INLINE");
  assert.equal(frames.requested, 1);
  frames.run();
  ui.dispatch("TOGGLE_PLAY");
  assert.equal(frames.requested, 2);
  teardown(context);
});

test("a UI without a frame scheduler takes frames only when asked", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const original = globalThis.requestAnimationFrame;
  delete globalThis.requestAnimationFrame;
  const ui = LuxUi.create(player, { requestFrame: null });
  module.notify(module.notifyToken);
  ui.dispatch("TOGGLE_PLAY");
  assert.equal(module.taken, 0);
  if (original !== undefined) {
    globalThis.requestAnimationFrame = original;
  }
  ui.dispose();
  player.dispose();
});

test("the default scheduler is requestAnimationFrame when the host has one", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const calls = [];
  const original = { request: globalThis.requestAnimationFrame, cancel: globalThis.cancelAnimationFrame };
  globalThis.requestAnimationFrame = (callback) => { calls.push(["request", callback]); return 7; };
  globalThis.cancelAnimationFrame = (token) => { calls.push(["cancel", token]); };
  try {
    const ui = LuxUi.create(player);
    ui.dispatch("TOGGLE_PLAY");
    assert.equal(calls.length, 1);
    assert.equal(calls[0][0], "request");
    ui.dispose();
    assert.deepEqual(calls[1], ["cancel", 7]);
  } finally {
    globalThis.requestAnimationFrame = original.request;
    globalThis.cancelAnimationFrame = original.cancel;
  }
  player.dispose();
});

test("the machine clock follows the host clock from one reading", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  let host = 50;
  const reads = [];
  const ui = LuxUi.create(player, {
    clock: () => { reads.push(host); return host; },
    requestFrame: null
  });
  assert.equal(ui.now(), 1000000);
  host = 62.5;
  module.now = 5000000n;
  assert.equal(ui.now(), 1012500);
  assert.equal(ui.takeFrame().now, 5000000);
  ui.dispose();
  player.dispose();
});

test("disposing the UI releases it, keeps the player, and is idempotent", () => {
  const context = setup();
  const { module, frames, player, ui } = context;
  ui.dispatch("TOGGLE_PLAY");
  assert.equal(frames.pending.length, 1);
  const allocated = module.allocations.size;
  ui.dispose();
  assert.equal(module.uis.size, 0);
  assert.equal(frames.cancelled, 1);
  assert.equal(player.ui, null);
  assert.ok(module.allocations.size < allocated);
  assert.doesNotThrow(() => ui.dispose());
  assert.throws(() => ui.dispatch("PLAY"), (error) => error instanceof LuxBindingError && error.status === 2);
  assert.throws(() => ui.takeFrame(), LuxBindingError);
  assert.throws(() => ui.dispatchKey({ key: "k" }), LuxBindingError);
  assert.doesNotThrow(() => module.notify(module.notifyToken));
  const next = LuxUi.create(player, { requestFrame: null });
  next.dispose();
  player.dispose();
});

test("disposing the player first invalidates the UI without a throw", () => {
  const context = setup();
  const { module, frames, player, ui } = context;
  ui.dispatch("TOGGLE_PLAY");
  const baseline = module.allocations.size;
  player.dispose();
  assert.equal(frames.cancelled, 1);
  assert.ok(module.allocations.size < baseline);
  assert.throws(() => ui.dispatch("PLAY"), (error) => error instanceof LuxBindingError && error.status === 2);
  assert.doesNotThrow(() => ui.dispose());
  assert.doesNotThrow(() => ui.dispose());
});

test("a UI whose handle the module already released disposes quietly", () => {
  const context = setup();
  const { module, player, ui } = context;
  module.uis.clear();
  assert.doesNotThrow(() => ui.dispose());
  player.dispose();
});

test("a frame that arrives after disposal does nothing", () => {
  const context = setup();
  const { module, frames, ui } = context;
  const callbacks = [];
  const events = [];
  ui.addEventListener("frame", (event) => events.push(event));
  ui.dispatch("TOGGLE_PLAY");
  callbacks.push(...frames.pending);
  ui.dispose();
  callbacks.forEach((callback) => callback());
  assert.deepEqual(events, []);
  assert.equal(module.taken, 0);
  context.player.dispose();
});

test("repeated create and dispose cycles return every allocation", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const baseline = module.allocations.size;
  for (let index = 0; index < 200; index += 1) {
    const ui = LuxUi.create(player, { requestFrame: null });
    ui.takeFrame();
    ui.section("menu");
    ui.dispatch("TOGGLE_FULLSCREEN");
    ui.dispose();
  }
  assert.equal(module.allocations.size, baseline);
  assert.equal(module.uis.size, 0);
  player.dispose();
});

const goldenDirectory = new URL("test/umbra/ui/golden/", repositoryRoot);
const goldenFiles = readdirSync(goldenDirectory).filter((name) => name.endsWith(".json")).sort();

test("every golden fixture is accepted by the section schemas", () => {
  assert.ok(goldenFiles.length >= 35);
  for (const file of goldenFiles) {
    const viewModel = JSON.parse(readFileSync(new URL(file, goldenDirectory), "utf8")).view_model;
    assert.deepEqual(Object.keys(viewModel).sort(), [...luxUiSectionNames].sort(), file);
    for (const name of luxUiSectionNames) {
      assert.deepEqual(validateSection(name, viewModel[name]), [], `${file} ${name}`);
    }
  }
});

test("the section schemas reject a member the web types do not know", () => {
  const viewModel = JSON.parse(readFileSync(new URL("playing.json", goldenDirectory), "utf8")).view_model;
  const extra = structuredClone(viewModel.controls);
  extra.items[0].tooltip = "Seek";
  assert.deepEqual(validateSection("controls", extra), ["controls.items[0].tooltip: unknown member"]);
  const missing = structuredClone(viewModel.modes);
  delete missing.rtl;
  assert.deepEqual(validateSection("modes", missing), ["modes.rtl: missing member"]);
  const wrong = structuredClone(viewModel.modes);
  wrong.phase = "stalled";
  assert.equal(validateSection("modes", wrong).length, 1);
  const retyped = structuredClone(viewModel.seek_bar);
  retyped.duration_us = "600";
  assert.equal(validateSection("seek_bar", retyped).length, 1);
  assert.equal(validateSection("seek_bar", { ...viewModel.seek_bar, window_us: [0] }).length, 1);
  assert.equal(Object.keys(sectionSchemas).length, luxUiSectionNames.length);
  assert.throws(() => validateSection("toolbar", {}), RangeError);
});

test("the menu schema accepts nested nodes with label arguments", () => {
  const menu = {
    version: 4,
    open: true,
    path: [0],
    highlighted: 1,
    root: {
      id: "root",
      label_key: "menu.root",
      kind: "submenu",
      selected: false,
      children: [{
        id: "audio",
        label_key: "menu.audio",
        kind: "submenu",
        selected: false,
        children: [{
          id: "audio:1",
          label_key: "menu.literal",
          label_args: { text: "English" },
          kind: "choice",
          selected: true,
          children: []
        }]
      }]
    }
  };
  assert.deepEqual(validateSection("menu", menu), []);
  menu.root.children[0].children[0].kind = "radio";
  assert.equal(validateSection("menu", menu).length, 1);
});

for (const [name, start] of [
  ["an intent", (ui) => ui.dispatch("TOGGLE_PLAY")],
  ["a key", (ui) => ui.dispatchKey({ key: "k" })],
]) {
  test(`${name} that starts playback unlocks the element inside the call`, () => {
    const module = createModule();
    let paused = true;
    module._lux_player_get_paused = function (handle, output) {
      this.HEAPU8[output] = paused ? 1 : 0;
      return 0;
    };
    for (const method of ["_lux_ui_dispatch", "_lux_ui_dispatch_key"]) {
      const dispatch = module[method];
      module[method] = function (...args) {
        paused = false;
        return dispatch.apply(this, args);
      };
    }
    const calls = [];
    const video = Object.assign(new EventTarget(), {
      paused: true,
      ended: false,
      play: () => { calls.push("play"); },
      pause: () => { calls.push("pause"); },
    });
    const player = LuxPlayer.create(module, { video });
    const frames = manualFrames();
    const ui = LuxUi.create(player, { layout: "desktop", requestFrame: frames.request, cancelFrame: frames.cancel });
    start(ui);
    assert.deepEqual(calls, ["play", "pause"]);
    start(ui);
    assert.deepEqual(calls, ["play", "pause"]);
    player.dispose();
  });
}
