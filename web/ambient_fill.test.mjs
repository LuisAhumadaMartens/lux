import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import {
  AMBIENT_FRAME_EVENT, AMBIENT_MAX_EFFECT_NAME_LENGTH, AMBIENT_MAX_EFFECT_PARAMETERS, AMBIENT_NOISE_TILE,
  AMBIENT_SETTLE_MS, AmbientFill, AmbientRenderer, AmbientSchedule, ambientBlurPlan, ambientBlurRadius, ambientCrop,
  ambientEffectRegistration, ambientEffectValues, ambientExposed, ambientFilterStack, ambientNoiseTile,
  ambientWorkingSize,
} from "./ambient_fill.mjs";

const vectors = JSON.parse(await readFile(new URL("../test/fixtures/ambient_fill_vectors.json", import.meta.url)));

const landscape = { width: 1920, height: 1080 };

test("the working image keeps a long edge of at most 256 pixels, as on desktop", () => {
  assert.ok(vectors.working_size.length > 0);
  for (const { box: [width, height], working } of vectors.working_size) {
    assert.deepEqual(ambientWorkingSize({ width, height }), { width: working[0], height: working[1] },
      `${width}x${height}`);
  }
  assert.deepEqual(ambientWorkingSize({ width: Number.NaN, height: 5 }), { width: 0, height: 0 });
});

test("a blur is halved and drawn in the same working pixels as on desktop", () => {
  assert.ok(vectors.blur.length > 0);
  const close = (actual, expected, label) => assert.ok(Math.abs(actual - expected) < 1e-5,
    `${label}: ${actual} against ${expected}`);
  for (const { box: [width, height], percent, radius, levels, sigma } of vectors.blur) {
    const label = `${width}x${height} at ${percent}%`;
    const box = { width, height };
    const working = ambientWorkingSize(box);
    const blur = ambientBlurRadius(box, working, percent);
    close(blur.x, radius[0], label);
    close(blur.y, radius[1], label);
    const plan = ambientBlurPlan(working, blur);
    assert.deepEqual(plan.sizes.map((size) => [size.width, size.height]), levels, label);
    close(plan.sigma.x, sigma[0], label);
    close(plan.sigma.y, sigma[1], label);
  }
});

test("a blur radius is a share of the shorter box side, scaled into working pixels on each axis", () => {
  const working = ambientWorkingSize(landscape);
  const radius = ambientBlurRadius(landscape, working, 10);
  assert.ok(Math.abs(radius.x - 14.4) < 1e-9);
  assert.ok(Math.abs(radius.y - 14.4) < 1e-9);
  const portrait = { width: 1080, height: 1920 };
  const turned = ambientBlurRadius(portrait, ambientWorkingSize(portrait), 25);
  assert.ok(Math.abs(turned.x - 36) < 1e-9);
  assert.ok(Math.abs(turned.y - 36) < 1e-9);
  assert.deepEqual(ambientBlurRadius(landscape, working, 40), ambientBlurRadius(landscape, working, 25));
  assert.deepEqual(ambientBlurRadius(landscape, working, 0), { x: 0, y: 0 });
  assert.deepEqual(ambientBlurRadius({ width: 0, height: 0 }, working, 10), { x: 0, y: 0 });
});

test("a stack is one leading percentage blur and up to eight operations, and no name means no filter", () => {
  const filters = {
    soft: { operations: [{ op: "blur", radius_percent: 8 }] },
    wide: { operations: [{ op: "blur", radius_percent: 90 }] },
    empty: { operations: [] },
    dim: { operations: [{ op: "blur", radius_percent: 8 }, { op: "brightness", amount: 0.5 }] },
    ordered: {
      operations: [{ op: "vignette", amount: 0.5 }, {
        op: "tint", amount: 0.25, color: { space: "srgb", red: 0, green: 0.5, blue: 1, alpha: 1 },
      }, { op: "noise", amount: 0.1 }],
    },
    glass: { operations: [{ op: "blur", radius_px: 12 }] },
    late: { operations: [{ op: "opacity", amount: 1 }, { op: "blur", radius_percent: 1 }] },
    unknown: { operations: [{ op: "sepia", amount: 1 }] },
    colourless: { operations: [{ op: "tint", amount: 1 }] },
    long: { operations: Array.from({ length: 9 }, () => ({ op: "opacity", amount: 1 })) },
  };
  const none = { blur: 0, operations: [], effect: null };
  assert.deepEqual(ambientFilterStack("", filters), none);
  assert.deepEqual(ambientFilterStack(undefined, undefined), none);
  assert.deepEqual(ambientFilterStack("empty", filters), none);
  assert.deepEqual(ambientFilterStack("soft", filters), { blur: 8, operations: [], effect: null });
  assert.deepEqual(ambientFilterStack("wide", filters), { blur: 25, operations: [], effect: null });
  assert.deepEqual(ambientFilterStack("dim", filters),
    { blur: 8, operations: [{ kind: 0, amount: 0.5, tint: [0, 0, 0, 0] }], effect: null });
  assert.deepEqual(ambientFilterStack("ordered", filters).operations, [
    { kind: 5, amount: 0.5, tint: [0, 0, 0, 0] },
    { kind: 3, amount: 0.25, tint: [0, 128 / 255, 1, 1] },
    { kind: 6, amount: 0.1, tint: [0, 0, 0, 0] },
  ]);
  for (const name of ["glass", "late", "unknown", "colourless", "long", "missing", "toString"]) {
    assert.equal(ambientFilterStack(name, filters), null, name);
  }
  assert.equal(ambientFilterStack("soft", undefined), null);
});

test("a stack names its registered effect beside the fallback operations", () => {
  const operations = [{ op: "blur", radius_percent: 6 }, { op: "saturate", amount: 1.4 }];
  const stack = (effect) => ambientFilterStack("glow", { glow: { effect, operations } });
  const fallback = { blur: 6, operations: [{ kind: 2, amount: 1.4, tint: [0, 0, 0, 0] }] };
  assert.deepEqual(stack({ name: "cat.lux.effect.glow", parameters: { strength: 0.4, spread: 2 } }),
    { ...fallback, effect: { name: "cat.lux.effect.glow", parameters: { strength: 0.4, spread: 2 } } });
  assert.deepEqual(stack({ name: "cat.lux.effect.glow" }),
    { ...fallback, effect: { name: "cat.lux.effect.glow", parameters: {} } });
  for (const malformed of [
    undefined, null, "cat.lux.effect.glow", { parameters: {} }, { name: 7 },
    { name: "cat.lux.effect.glow", parameters: null }, { name: "cat.lux.effect.glow", parameters: [1] },
    { name: "cat.lux.effect.glow", parameters: { strength: "0.4" } },
    { name: "cat.lux.effect.glow", parameters: { strength: Number.NaN } },
  ]) {
    assert.deepEqual(stack(malformed), { ...fallback, effect: null });
  }
  assert.equal(ambientFilterStack("glass", {
    glass: { effect: { name: "cat.lux.effect.glow", parameters: {} }, operations: [{ op: "blur", radius_px: 24 }] },
  }), null);
});

const glowFragment = "#version 300 es\nprecision highp float;\nout vec4 colour;\nvoid main() { colour = vec4(1.0); }";

function glow(overrides = {}) {
  return { name: "cat.lux.effect.glow", fragment: glowFragment, ...overrides };
}

test("a registration is checked field by field and gives a frozen entry", () => {
  const status = (effect) => ambientEffectRegistration(effect).status;
  const { status: registered, entry } = ambientEffectRegistration(glow({
    parameters: [{ name: "strength", value: 0.5 }, { name: "spread" }], blur: true, passes: 1,
  }));
  assert.equal(registered, "registered");
  assert.deepEqual(entry, {
    name: "cat.lux.effect.glow", fragment: glowFragment, blur: true,
    parameters: [{ name: "strength", value: 0.5 }, { name: "spread", value: 0 }],
  });
  assert.ok(Object.isFrozen(entry) && Object.isFrozen(entry.parameters) && Object.isFrozen(entry.parameters[0]));
  assert.deepEqual(ambientEffectRegistration(glow()).entry,
    { name: "cat.lux.effect.glow", fragment: glowFragment, blur: false, parameters: [] });
  for (const effect of [undefined, null, "cat.lux.effect.glow", 7]) {
    assert.deepEqual(ambientEffectRegistration(effect), { status: "invalid_name", entry: null });
  }
  for (const name of [
    undefined, 7, "", "glow", "cat.lux", "Cat.lux.glow", "cat.lux.9glow", "cat.lux.glow\n", "cat..glow",
    "a.b.c.d.e.f.g.h.i", `cat.lux.${"g".repeat(AMBIENT_MAX_EFFECT_NAME_LENGTH)}`,
  ]) {
    assert.equal(status(glow({ name })), "invalid_name", String(name));
  }
  assert.equal(status(glow({ name: "a.b.c.d.e.f.g.h" })), "registered");
  const many = (count) => Array.from({ length: count }, (_, index) => ({ name: `p${index}` }));
  assert.equal(status(glow({ parameters: many(AMBIENT_MAX_EFFECT_PARAMETERS) })), "registered");
  for (const parameters of [
    many(AMBIENT_MAX_EFFECT_PARAMETERS + 1), {}, "strength", [null], ["strength"], [{ value: 1 }],
    [{ name: "Strength" }], [{ name: "9lives" }], [{ name: "s".repeat(33) }],
    [{ name: "strength" }, { name: "strength" }], [{ name: "strength", value: "1" }],
    [{ name: "strength", value: Number.POSITIVE_INFINITY }], [{ name: "strength", value: null }],
  ]) {
    assert.equal(status(glow({ parameters })), "invalid_parameters", JSON.stringify(parameters));
  }
  for (const blur of [1, "true", null]) {
    assert.equal(status(glow({ blur })), "invalid_parameters", String(blur));
  }
  for (const passes of [2, 0, 1.5, "1", null]) {
    assert.equal(status(glow({ passes })), "unsupported_passes", String(passes));
  }
  for (const fragment of [undefined, "", 7, null]) {
    assert.equal(status(glow({ fragment })), "missing_shader", String(fragment));
  }
  assert.equal(status(glow({ name: "glow", parameters: {}, passes: 2, fragment: "" })), "invalid_name");
  assert.equal(status(glow({ parameters: {}, passes: 2, fragment: "" })), "invalid_parameters");
  assert.equal(status(glow({ passes: 2, fragment: "" })), "unsupported_passes");
});

test("theme parameters fill the declared slots by name, and an undeclared one refuses the effect", () => {
  const { entry } = ambientEffectRegistration(glow({
    parameters: [{ name: "strength", value: 0.5 }, { name: "spread" }, { name: "warmth", value: -1 }],
  }));
  const rest = new Array(AMBIENT_MAX_EFFECT_PARAMETERS - 3).fill(0);
  assert.deepEqual(ambientEffectValues(entry, {}), [0.5, 0, -1, ...rest]);
  assert.deepEqual(ambientEffectValues(entry, undefined), [0.5, 0, -1, ...rest]);
  assert.deepEqual(ambientEffectValues(entry, { warmth: 2, strength: 0.25 }), [0.25, 0, 2, ...rest]);
  assert.equal(ambientEffectValues(entry, { strength: 0.25, hue: 1 }), null);
  assert.equal(ambientEffectValues(entry, { toString: 1 }), null);
  assert.equal(ambientEffectValues(entry, { strength: Number.NaN }), null);
  assert.equal(ambientEffectValues(entry, {}).length, AMBIENT_MAX_EFFECT_PARAMETERS);
});

test("a tint from a wider palette is converted to sRGB and clipped", () => {
  const tint = (space, red, green, blue) => ambientFilterStack("t", {
    t: { operations: [{ op: "tint", amount: 1, color: { space, red, green, blue, alpha: 0.5 } }] },
  })?.operations[0].tint.map((value) => Math.round(value * 255));
  assert.deepEqual(tint("display-p3", 1, 0, 0), [255, 0, 0, 128]);
  assert.deepEqual(tint("display-p3", 0.6, 0.6, 0.6), [153, 153, 153, 128]);
  assert.deepEqual(tint("display-p3", 0.8, 0.4, 0.3), [219, 94, 68, 128]);
  assert.deepEqual(tint("rec2020", 0.6, 0.5, 0.4), [163, 117, 89, 128]);
  assert.equal(tint("lab", 0, 0, 0), undefined);
});

test("the noise tile is the integer hash every renderer uses", () => {
  const tile = ambientNoiseTile();
  assert.equal(tile.length, AMBIENT_NOISE_TILE * AMBIENT_NOISE_TILE);
  assert.equal(tile[0], 0);
  const mean = tile.reduce((total, value) => total + value, 0) / tile.length;
  assert.ok(Math.abs(mean - 127.5) < 6, `${mean}`);
});

test("the pass runs only when the picture leaves part of the box exposed", () => {
  const box = { width: 320, height: 180 };
  assert.equal(ambientExposed(box, { width: 4, height: 3 }, "contain"), true);
  assert.equal(ambientExposed(box, { width: 21, height: 9 }, "contain"), true);
  assert.equal(ambientExposed(box, landscape, "contain"), false);
  assert.equal(ambientExposed(box, { width: 4, height: 3 }, "cover"), false);
  assert.equal(ambientExposed(box, { width: 4, height: 3 }, "stretch"), false);
  assert.equal(ambientExposed(box, { width: 0, height: 0 }, "contain"), false);
  assert.equal(ambientExposed({ width: 0, height: 0 }, landscape, "contain"), false);
});

test("the copy is cropped to cover the box from the middle of the picture", () => {
  const wide = ambientCrop({ width: 320, height: 180 }, { width: 4, height: 3 });
  assert.equal(wide.x, 0);
  assert.equal(wide.width, 1);
  assert.ok(Math.abs(wide.height - 0.75) < 1e-9);
  assert.ok(Math.abs(wide.y - 0.125) < 1e-9);
  const tall = ambientCrop({ width: 180, height: 320 }, { width: 16, height: 9 });
  assert.equal(tall.height, 1);
  assert.ok(tall.width < 0.32 && tall.width > 0.31);
  assert.ok(Math.abs(tall.x * 2 + tall.width - 1) < 1e-9);
});

function advance(schedule, now, overrides = {}) {
  return schedule.advance({
    requested: true, source: 1, newFrame: true, canSample: true, box: landscape, now, ...overrides,
  });
}

test("the first sample fades in from the solid colour over 200 ms", () => {
  const schedule = new AmbientSchedule();
  const first = advance(schedule, 1000);
  assert.deepEqual([first.sample, first.under, first.over, first.overOpacity], [0, null, 0, 0]);
  assert.equal(advance(schedule, 1100, { newFrame: false }).overOpacity, 0.5);
  const done = advance(schedule, 1200, { newFrame: false });
  assert.deepEqual([done.sample, done.overOpacity, done.fading], [null, 1, false]);
});

test("later samples are at most every 100 ms and cross-fade from the last one", () => {
  const schedule = new AmbientSchedule();
  advance(schedule, 0);
  assert.equal(advance(schedule, 150).sample, null);
  const second = advance(schedule, 200);
  assert.deepEqual([second.sample, second.under, second.over, second.overOpacity], [1, 0, 1, 0]);
  const half = advance(schedule, 250);
  assert.deepEqual([half.sample, half.under, half.overOpacity], [null, 0, 0.5]);
  const third = advance(schedule, 300);
  assert.deepEqual([third.sample, third.under, third.over], [0, 1, 0]);
  assert.equal(advance(schedule, 399).sample, null);
});

test("a picture that does not change is sampled once and its fade settles", () => {
  const schedule = new AmbientSchedule();
  advance(schedule, 0);
  for (const now of [200, 400, 1000, 5000]) {
    const plan = advance(schedule, now, { newFrame: false });
    assert.deepEqual([plan.sample, plan.fading, plan.over], [null, false, 0]);
  }
});

test("a new source, a new box or a lost request discards every sample", () => {
  const schedule = new AmbientSchedule();
  advance(schedule, 0);
  advance(schedule, 300);
  const other = advance(schedule, 310, { source: 2 });
  assert.deepEqual([other.sample, other.under, other.overOpacity], [0, null, 0]);
  const resized = advance(schedule, 320, { source: 2, box: { width: 1080, height: 1920 } });
  assert.deepEqual([resized.sample, resized.under, resized.overOpacity], [0, null, 0]);
  assert.equal(advance(schedule, 330, { source: 2, requested: false }), null);
  assert.equal(schedule.sampled, false);
  assert.equal(advance(schedule, 340, { source: 2, box: { width: 0, height: 10 } }), null);
  const waiting = advance(schedule, 350, { source: 2, canSample: false });
  assert.deepEqual([waiting.sample, waiting.over], [null, null]);
});

test("a disabled schedule stays solid until the source changes", () => {
  const schedule = new AmbientSchedule();
  advance(schedule, 0);
  schedule.disable();
  assert.equal(advance(schedule, 500), null);
  assert.equal(advance(schedule, 1000), null);
  assert.equal(advance(schedule, 1100, { source: 2 }).sample, 0);
});

class FakeElement extends EventTarget {
  constructor() {
    super();
    this.attributes = new Map();
    this.hidden = false;
    this.style = { values: new Map(), setProperty(name, value) { this.values.set(name, value); } };
  }

  setAttribute(name, value) {
    this.attributes.set(name, value);
  }

  removeAttribute(name) {
    this.attributes.delete(name);
  }

  hasAttribute(name) {
    return this.attributes.has(name);
  }
}

class FakeQuery extends EventTarget {
  matches = false;

  set(matches) {
    this.matches = matches;
    this.dispatchEvent(new Event("change"));
  }
}

function makeHarness({ settings = {}, filters, supported = true, memory = 8, effects } = {}) {
  const video = new FakeElement();
  Object.assign(video, { videoWidth: 640, videoHeight: 480, readyState: 4, seeking: false, currentTime: 0, mediaKeys: null });
  const picture = new FakeElement();
  const surface = new FakeElement();
  const children = [];
  surface.prepend = (child) => children.unshift(child);
  surface.getBoundingClientRect = () => ({ width: 640, height: 360 });
  const document = new EventTarget();
  document.createElement = () => new FakeElement();
  const queries = new Map();
  const frames = new Map();
  const renderer = {
    supported, available: true, samples: [], composites: [], sampleResult: true,
    sample(slot, source, options) {
      this.samples.push({ slot, source, ...options });
      return this.sampleResult;
    },
    composite(plan) {
      this.composites.push(plan);
      return true;
    },
  };
  const observers = [];
  const pressures = [];
  const state = { now: 0, playing: false, dropped: 0n, fit: "contain", requests: 0 };
  const values = { "perf.profile": "auto", "ui.motion.reduce": "system", "ui.video.fill.filter": "", ...settings };
  const ambient = new AmbientFill({
    surface, video, picture,
    setting: (key) => values[key],
    filters: () => filters,
    ...(effects === undefined ? {} : { effects: () => effects }),
    playing: () => state.playing,
    droppedFrames: () => state.dropped,
    fit: () => state.fit,
  }, {
    document,
    matchMedia: (query) => {
      if (!queries.has(query)) queries.set(query, new FakeQuery());
      return queries.get(query);
    },
    requestAnimationFrame: (callback) => {
      state.requests += 1;
      frames.set(state.requests, callback);
      return state.requests;
    },
    cancelAnimationFrame: (id) => frames.delete(id),
    ResizeObserver: class {
      constructor(callback) {
        this.callback = callback;
        observers.push(this);
      }
      observe() {}
      disconnect() {
        this.disconnected = true;
      }
    },
    PressureObserver: class {
      constructor(callback) {
        this.callback = callback;
        pressures.push(this);
      }
      observe() {
        return Promise.resolve();
      }
      disconnect() {
        this.disconnected = true;
      }
    },
    devicePixelRatio: () => 2,
    deviceMemory: () => memory,
    now: () => state.now,
    createRenderer: () => renderer,
  });
  const step = (milliseconds) => {
    state.now += milliseconds;
    const [entry] = frames;
    if (!entry) return false;
    frames.delete(entry[0]);
    entry[1]();
    return true;
  };
  const play = (milliseconds, every = 50) => {
    for (let elapsed = 0; elapsed < milliseconds; elapsed += every) {
      video.currentTime += every / 1000;
      step(every);
    }
  };
  return { ambient, video, picture, surface, children, document, queries, frames, renderer, observers, pressures, state, values, step, play };
}

function shown(harness) {
  const { ambient, picture } = harness;
  assert.equal(picture.hasAttribute("data-lux-backdrop"), ambient.shown);
  assert.equal(ambient.canvas?.hidden ?? true, !ambient.shown);
  return ambient.shown;
}

test("nothing is created until ambient fill is requested", () => {
  const harness = makeHarness();
  assert.equal(harness.ambient.canvas, null);
  harness.ambient.setRequested(false);
  harness.video.dispatchEvent(new Event("playing"));
  assert.equal(harness.children.length, 0);
  assert.equal(harness.frames.size, 0);
});

test("a requested fill goes behind the picture and samples the working image in backing pixels", () => {
  const harness = makeHarness();
  harness.ambient.setRequested(true);
  const { ambient, children, picture, renderer } = harness;
  assert.equal(children[0], ambient.canvas);
  assert.equal(ambient.canvas.attributes.get("part"), "ambient");
  assert.equal(ambient.canvas.attributes.get("aria-hidden"), "true");
  assert.equal(ambient.canvas.style.values.get("pointer-events"), "none");
  assert.equal(picture.hasAttribute("data-lux-frames"), true);
  assert.equal(shown(harness), true);
  assert.deepEqual(renderer.samples[0].working, { width: 256, height: 144 });
  assert.equal(renderer.samples[0].source, harness.video);
  assert.equal(renderer.composites[0].overOpacity, 0);
});

test("a paused picture finishes its fade and then stops asking for frames", () => {
  const harness = makeHarness();
  harness.ambient.setRequested(true);
  harness.step(100);
  harness.step(100);
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 1);
  assert.equal(harness.frames.size, 0);
  assert.equal(harness.renderer.samples.length, 1);
});

test("a playing picture is sampled every 100 ms, and a seek while paused samples the new picture", () => {
  const harness = makeHarness();
  harness.state.playing = true;
  harness.ambient.setRequested(true);
  harness.play(1000);
  assert.ok(harness.renderer.samples.length >= 5 && harness.renderer.samples.length <= 11,
    `${harness.renderer.samples.length}`);
  harness.state.playing = false;
  harness.ambient.refresh();
  harness.play(0);
  while (harness.step(100)) { continue; }
  const before = harness.renderer.samples.length;
  harness.video.currentTime += 30;
  harness.video.dispatchEvent(new Event("seeked"));
  while (harness.step(100)) { continue; }
  assert.equal(harness.renderer.samples.length, before + 1);
});

test("a fit that covers the box skips the pass", () => {
  const harness = makeHarness();
  harness.state.fit = "cover";
  harness.ambient.setRequested(true);
  assert.equal(shown(harness), false);
  assert.equal(harness.renderer.samples.length, 0);
  assert.equal(harness.frames.size, 0);
});

test("protected media is solid from the first protected frame and a new load starts from a fresh sample", () => {
  const harness = makeHarness();
  harness.ambient.setRequested(true);
  harness.step(300);
  assert.equal(shown(harness), true);
  harness.video.dispatchEvent(new Event("encrypted"));
  assert.equal(shown(harness), false);
  const before = harness.renderer.samples.length;
  harness.video.currentTime = 5;
  harness.video.dispatchEvent(new Event("seeked"));
  harness.step(500);
  assert.equal(shown(harness), false);
  assert.equal(harness.renderer.samples.length, before);
  harness.video.dispatchEvent(new Event("emptied"));
  assert.equal(shown(harness), true);
  assert.equal(harness.renderer.samples.length, before + 1);
  assert.equal(harness.renderer.composites.at(-1).under, null);
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 0);
});

test("a video with media keys is never sampled", () => {
  const harness = makeHarness();
  harness.video.mediaKeys = {};
  harness.ambient.setRequested(true);
  assert.equal(shown(harness), false);
  assert.equal(harness.renderer.samples.length, 0);
});

test("each accessibility preference turns the fill solid at once and back with a fresh sample", () => {
  for (const query of ["(prefers-reduced-motion: reduce)", "(prefers-reduced-transparency: reduce)",
    "(prefers-contrast: more)", "(forced-colors: active)"]) {
    const harness = makeHarness();
    harness.ambient.setRequested(true);
    harness.step(300);
    harness.queries.get(query).set(true);
    assert.equal(shown(harness), false, query);
    const before = harness.renderer.samples.length;
    harness.queries.get(query).set(false);
    assert.equal(shown(harness), true, query);
    assert.equal(harness.renderer.samples.length, before + 1, query);
    assert.equal(harness.renderer.composites.at(-1).overOpacity, 0, query);
  }
});

test("reduced motion by setting, the low-memory profile and a low-memory device stay solid", () => {
  for (const options of [
    { settings: { "ui.motion.reduce": "always" } },
    { settings: { "perf.profile": "low_memory" } },
    { memory: 1 },
  ]) {
    const harness = makeHarness(options);
    harness.ambient.setRequested(true);
    assert.equal(shown(harness), false, JSON.stringify(options));
    assert.equal(harness.renderer.samples.length, 0);
  }
  const standard = makeHarness({ settings: { "perf.profile": "standard" }, memory: 1 });
  standard.ambient.setRequested(true);
  assert.equal(shown(standard), true);
});

test("serious thermal pressure turns the fill solid until it eases", () => {
  const harness = makeHarness();
  harness.ambient.setRequested(true);
  harness.pressures[0].callback([{ state: "nominal" }, { state: "serious" }]);
  assert.equal(shown(harness), false);
  harness.pressures[0].callback([{ state: "critical" }]);
  assert.equal(shown(harness), false);
  harness.pressures[0].callback([{ state: "fair" }]);
  assert.equal(shown(harness), true);
});

test("a sampling failure keeps the load solid", () => {
  const harness = makeHarness();
  harness.renderer.sampleResult = false;
  harness.ambient.setRequested(true);
  assert.equal(shown(harness), false);
  harness.renderer.sampleResult = true;
  harness.step(500);
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 1);
  harness.ambient.newLoad();
  assert.equal(shown(harness), true);
});

test("a lost context is solid and samples afresh once restored", () => {
  const harness = makeHarness();
  harness.ambient.setRequested(true);
  harness.renderer.available = false;
  harness.ambient.refresh();
  assert.equal(shown(harness), false);
  harness.renderer.available = true;
  harness.ambient.refresh();
  assert.equal(shown(harness), true);
  assert.equal(harness.renderer.samples.length, 2);
});

test("a dropped frame after playback has settled keeps the load solid", () => {
  const harness = makeHarness();
  harness.state.playing = true;
  harness.ambient.setRequested(true);
  harness.play(AMBIENT_SETTLE_MS / 2);
  harness.state.dropped = 4n;
  harness.play(AMBIENT_SETTLE_MS);
  assert.equal(shown(harness), true);
  harness.state.dropped = 5n;
  harness.play(300);
  assert.equal(shown(harness), false);
  harness.play(1000);
  assert.equal(shown(harness), false);
  harness.ambient.newLoad();
  assert.equal(shown(harness), true);
});

test("frames dropped across a seek or while the page was hidden do not count", () => {
  const harness = makeHarness();
  harness.state.playing = true;
  harness.ambient.setRequested(true);
  harness.play(AMBIENT_SETTLE_MS * 2);
  harness.video.dispatchEvent(new Event("seeking"));
  harness.state.dropped = 3n;
  harness.play(AMBIENT_SETTLE_MS * 2);
  harness.document.dispatchEvent(new Event("visibilitychange"));
  harness.state.dropped = 9n;
  harness.play(AMBIENT_SETTLE_MS * 2);
  assert.equal(shown(harness), true);
});

test("a theme stack sets the radius and the operations, and an unusable stack stays solid", () => {
  const filters = {
    soft: { operations: [{ op: "blur", radius_percent: 10 }] },
    dim: { operations: [{ op: "brightness", amount: 0.5 }] },
    glass: { operations: [{ op: "blur", radius_px: 24 }] },
  };
  const soft = makeHarness({ settings: { "ui.video.fill.filter": "soft" }, filters });
  soft.ambient.setRequested(true);
  assert.ok(Math.abs(soft.renderer.samples[0].radius.x - 14.4) < 1e-9);
  assert.deepEqual(soft.renderer.samples[0].operations, []);
  const dim = makeHarness({ settings: { "ui.video.fill.filter": "dim" }, filters });
  dim.ambient.setRequested(true);
  assert.deepEqual(dim.renderer.samples[0].operations, [{ kind: 0, amount: 0.5, tint: [0, 0, 0, 0] }]);
  const glass = makeHarness({ settings: { "ui.video.fill.filter": "glass" }, filters });
  glass.ambient.setRequested(true);
  assert.equal(shown(glass), false);
});

test("a new stack filters a paused video again and cross-fades to it", () => {
  const harness = makeHarness({ filters: { dim: { operations: [{ op: "brightness", amount: 0.5 }] } } });
  const wait = () => {
    for (let elapsed = 0; elapsed < AMBIENT_SETTLE_MS; elapsed += 50) harness.step(50);
  };
  harness.ambient.setRequested(true);
  wait();
  assert.equal(harness.renderer.samples.length, 1);
  assert.equal(harness.frames.size, 0);
  harness.values["ui.video.fill.filter"] = "dim";
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 2);
  assert.equal(harness.renderer.samples[1].source, harness.video);
  assert.equal(harness.renderer.samples[1].operations.length, 1);
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 0);
  wait();
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 1);
  assert.equal(harness.renderer.samples.length, 2);
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 2);
});

test("a registered effect is resolved with its values, and anything it cannot take leaves the fallback", () => {
  const operations = [{ op: "blur", radius_percent: 10 }, { op: "brightness", amount: 0.5 }];
  const filters = {
    glow: { effect: { name: "cat.lux.effect.glow", parameters: { strength: 0.25 } }, operations },
    stray: { effect: { name: "cat.lux.effect.glow", parameters: { hue: 1 } }, operations },
    other: { effect: { name: "cat.lux.effect.other", parameters: {} }, operations },
  };
  const { entry } = ambientEffectRegistration(glow({ parameters: [{ name: "strength", value: 1 }, { name: "spread", value: 3 }] }));
  const sampled = (name, effects) => {
    const harness = makeHarness({ settings: { "ui.video.fill.filter": name }, filters, effects });
    harness.ambient.setRequested(true);
    assert.equal(shown(harness), true);
    assert.equal(harness.renderer.samples.length, 1);
    return harness.renderer.samples[0];
  };
  const drawn = sampled("glow", new Map([[entry.name, entry]]));
  assert.equal(drawn.effect.entry, entry);
  assert.deepEqual(drawn.effect.values.slice(0, 3), [0.25, 3, 0]);
  assert.ok(Math.abs(drawn.radius.x - 14.4) < 1e-9);
  assert.deepEqual(drawn.operations, [{ kind: 0, amount: 0.5, tint: [0, 0, 0, 0] }]);
  for (const [name, effects] of [
    ["glow", undefined], ["glow", new Map()], ["glow", {}], ["stray", new Map([[entry.name, entry]])],
    ["other", new Map([[entry.name, entry]])],
  ]) {
    const fallback = sampled(name, effects);
    assert.equal(fallback.effect, null, name);
    assert.deepEqual(fallback.operations, drawn.operations);
    assert.ok(Math.abs(fallback.radius.x - 14.4) < 1e-9);
  }
});

test("registering or replacing an effect filters a paused video again and cross-fades to it", () => {
  const filters = {
    glow: {
      effect: { name: "cat.lux.effect.glow", parameters: {} },
      operations: [{ op: "brightness", amount: 0.5 }],
    },
  };
  const effects = new Map();
  const harness = makeHarness({ settings: { "ui.video.fill.filter": "glow" }, filters, effects });
  const wait = () => {
    for (let elapsed = 0; elapsed < AMBIENT_SETTLE_MS; elapsed += 50) harness.step(50);
  };
  harness.ambient.setRequested(true);
  wait();
  assert.equal(harness.renderer.samples.length, 1);
  assert.equal(harness.renderer.samples[0].effect, null);
  assert.equal(harness.frames.size, 0);
  const first = ambientEffectRegistration(glow()).entry;
  effects.set(first.name, first);
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 2);
  assert.equal(harness.renderer.samples[1].source, harness.video);
  assert.equal(harness.renderer.samples[1].effect.entry, first);
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 0);
  wait();
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 1);
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 2);
  const second = ambientEffectRegistration(glow()).entry;
  effects.set(second.name, second);
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 3);
  assert.equal(harness.renderer.samples[2].effect.entry, second);
  wait();
  effects.clear();
  harness.ambient.refresh();
  assert.equal(harness.renderer.samples.length, 4);
  assert.equal(harness.renderer.samples[3].effect, null);
  wait();
  assert.equal(harness.frames.size, 0);
});

test("a new stack filters a paused canvas picture again from the last upload", () => {
  const harness = makeHarness({ filters: { dim: { operations: [{ op: "brightness", amount: 0.5 }] } } });
  harness.video.hidden = true;
  const frame = { frame: { clone: () => ({ close() {} }) }, displayWidth: 640, displayHeight: 480 };
  harness.ambient.setRequested(true);
  harness.picture.dispatchEvent(new CustomEvent(AMBIENT_FRAME_EVENT, { detail: frame }));
  harness.play(AMBIENT_SETTLE_MS);
  assert.equal(harness.renderer.samples.length, 1);
  harness.values["ui.video.fill.filter"] = "dim";
  harness.state.now += 20;
  harness.ambient.refresh();
  harness.play(AMBIENT_SETTLE_MS);
  assert.equal(harness.renderer.samples.length, 2);
  assert.equal(harness.renderer.samples[1].source, null);
  assert.deepEqual(harness.renderer.samples[1].crop, harness.renderer.samples[0].crop);
  assert.equal(harness.renderer.composites.at(-1).overOpacity, 1);
  assert.equal(harness.frames.size, 0);
});

test("a restored context drops the slots it lost, so a new stack cannot filter them", () => {
  const harness = makeHarness({ filters: { dim: { operations: [{ op: "brightness", amount: 0.5 }] } } });
  let restored;
  const create = harness.renderer;
  harness.video.hidden = true;
  const ambient = new AmbientFill({
    surface: harness.surface, video: harness.video, picture: harness.picture,
    setting: (key) => harness.values[key],
    filters: () => ({ dim: { operations: [{ op: "brightness", amount: 0.5 }] } }),
    playing: () => false,
    droppedFrames: () => 0n,
    fit: () => "contain",
  }, {
    document: harness.document,
    matchMedia: undefined,
    requestAnimationFrame: () => 1,
    cancelAnimationFrame() {},
    ResizeObserver: undefined,
    PressureObserver: undefined,
    devicePixelRatio: () => 1,
    deviceMemory: () => 8,
    now: () => harness.state.now,
    createRenderer: (canvas, onRestored) => {
      restored = onRestored;
      return create;
    },
  });
  const frame = { frame: { clone: () => ({ close() {} }) }, displayWidth: 640, displayHeight: 480 };
  ambient.setRequested(true);
  harness.picture.dispatchEvent(new CustomEvent(AMBIENT_FRAME_EVENT, { detail: frame }));
  assert.equal(create.samples.length, 1);
  restored();
  harness.values["ui.video.fill.filter"] = "dim";
  harness.state.now += AMBIENT_SETTLE_MS;
  ambient.refresh();
  assert.equal(create.samples.length, 1);
  assert.equal(ambient.shown, false);
  ambient.dispose();
});

test("a new stack never reuses the upload of an earlier load", () => {
  const harness = makeHarness({ filters: { dim: { operations: [{ op: "brightness", amount: 0.5 }] } } });
  harness.video.hidden = true;
  const frame = { frame: { clone: () => ({ close() {} }) }, displayWidth: 640, displayHeight: 480 };
  harness.ambient.setRequested(true);
  harness.picture.dispatchEvent(new CustomEvent(AMBIENT_FRAME_EVENT, { detail: frame }));
  harness.ambient.newLoad();
  harness.values["ui.video.fill.filter"] = "dim";
  harness.ambient.refresh();
  harness.play(AMBIENT_SETTLE_MS);
  assert.equal(harness.renderer.samples.length, 1);
  assert.equal(shown(harness), false);
});

test("the canvas output is sampled from each announced frame", () => {
  const harness = makeHarness();
  harness.video.hidden = true;
  harness.state.playing = true;
  harness.ambient.setRequested(true);
  assert.equal(shown(harness), false);
  const image = {};
  const announce = () => harness.picture.dispatchEvent(new CustomEvent(AMBIENT_FRAME_EVENT, {
    detail: { frame: image, displayWidth: 640, displayHeight: 480 },
  }));
  announce();
  assert.equal(shown(harness), true);
  assert.equal(harness.renderer.samples.at(-1).source, image);
  harness.step(250);
  assert.equal(harness.renderer.samples.length, 1);
  announce();
  assert.equal(harness.renderer.samples.length, 2);
});

test("a canvas frame that arrives too soon to sample is held until it can be", () => {
  const harness = makeHarness();
  harness.video.hidden = true;
  harness.ambient.setRequested(true);
  const clones = [];
  const frame = () => ({
    clone() {
      const clone = { closed: false, close() { this.closed = true; } };
      clones.push(clone);
      return clone;
    },
  });
  const announce = () => harness.picture.dispatchEvent(new CustomEvent(AMBIENT_FRAME_EVENT, {
    detail: { frame: frame(), displayWidth: 640, displayHeight: 480 },
  }));
  announce();
  assert.equal(clones.length, 0);
  harness.state.now += 20;
  announce();
  harness.state.now += 20;
  announce();
  assert.deepEqual(clones.map((clone) => clone.closed), [true, false]);
  while (harness.step(100)) { continue; }
  assert.equal(harness.renderer.samples.length, 2);
  assert.equal(harness.renderer.samples[1].source, clones[1]);
  assert.equal(clones[1].closed, true);
  assert.equal(harness.frames.size, 0);
  harness.state.now += 20;
  announce();
  announce();
  harness.ambient.newLoad();
  assert.ok(clones.every((clone) => clone.closed));
});

test("turning the fill off releases the observers, the loop and the picture attributes", () => {
  const harness = makeHarness();
  harness.state.playing = true;
  harness.ambient.setRequested(true);
  harness.ambient.setRequested(false);
  assert.equal(shown(harness), false);
  assert.equal(harness.picture.hasAttribute("data-lux-frames"), false);
  assert.equal(harness.frames.size, 0);
  assert.equal(harness.observers[0].disconnected, true);
  assert.equal(harness.pressures[0].disconnected, true);
  const samples = harness.renderer.samples.length;
  harness.queries.get("(prefers-contrast: more)").set(false);
  harness.video.dispatchEvent(new Event("playing"));
  assert.equal(harness.renderer.samples.length, samples);
  harness.ambient.setRequested(true);
  assert.equal(shown(harness), true);
  harness.ambient.dispose();
  harness.video.dispatchEvent(new Event("encrypted"));
  assert.equal(harness.frames.size, 0);
});

test("a page without WebGL 2 keeps the solid fill", () => {
  const harness = makeHarness({ supported: false });
  harness.ambient.setRequested(true);
  assert.equal(harness.ambient.canvas, null);
  assert.equal(harness.children.length, 0);
  assert.equal(harness.picture.hasAttribute("data-lux-frames"), false);
  assert.equal(new AmbientRenderer({ getContext: () => null }).supported, false);
});

test("the renderer asks for a standard-range canvas so the copy never exceeds reference white", () => {
  const requests = [];
  const renderer = new AmbientRenderer({
    getContext: (type, attributes) => {
      requests.push([type, attributes]);
      return null;
    },
  });
  assert.equal(renderer.sample(0, {}, {}), false);
  assert.equal(renderer.composite({}), false);
  renderer.dispose();
  assert.equal(requests.length, 1);
  assert.equal(requests[0][0], "webgl2");
  assert.equal("colorSpace" in requests[0][1], false);
});

test("the page keeps no listener on an element whose fill is off", () => {
  const harness = makeHarness();
  const listening = new Set();
  harness.document.addEventListener = (type) => listening.add(type);
  harness.document.removeEventListener = (type) => listening.delete(type);
  assert.equal(listening.size, 0);
  harness.ambient.setRequested(true);
  assert.deepEqual([...listening], ["visibilitychange"]);
  harness.ambient.setRequested(false);
  assert.equal(listening.size, 0);
});

test("a new working size releases the intermediate textures of the old one", () => {
  const live = new Set();
  const answers = {
    getContext: () => null,
    createTexture: () => {
      const texture = {};
      live.add(texture);
      return texture;
    },
    deleteTexture: (texture) => live.delete(texture),
    isContextLost: () => false,
    getShaderParameter: () => true,
    getProgramParameter: () => true,
    getError: () => 0,
    NO_ERROR: 0,
  };
  const gl = new Proxy(answers, { get: (target, name) => (name in target ? target[name] : () => ({})) });
  const renderer = new AmbientRenderer({ getContext: () => gl, addEventListener() {}, removeEventListener() {} });
  const sample = (height) => renderer.sample(0, {}, {
    working: { width: 256, height }, crop: { x: 0, y: 0, width: 1, height: 1 }, radius: { x: 0, y: 0 },
  });
  assert.equal(sample(144), true);
  const held = live.size;
  for (let height = 100; height < 140; height += 1) {
    assert.equal(sample(height), true);
  }
  assert.equal(live.size, held);
});

function makeEffectGl({ compiles = () => true, uniforms = () => [] } = {}) {
  const constants = {
    NO_ERROR: 0, FRAGMENT_SHADER: 1, VERTEX_SHADER: 2, COMPILE_STATUS: 3, LINK_STATUS: 4, ACTIVE_UNIFORMS: 5,
    SAMPLER_2D: 6, FLOAT_VEC2: 7, FLOAT_VEC4: 8, FLOAT: 9, BLEND: 10, SRC_ALPHA: 11, ZERO: 12, ONE: 13,
    FRAMEBUFFER: 14, TEXTURE_2D: 15,
  };
  const state = { programs: new Set(), calls: [], targets: [], bound: null, program: null, blend: false };
  const record = (name) => (...values) => state.calls.push([name, ...values]);
  const answers = {
    ...constants,
    isContextLost: () => false,
    getError: () => 0,
    createShader: (type) => ({ type, source: "" }),
    shaderSource: (shader, source) => {
      shader.source = source;
    },
    getShaderParameter: (shader) => shader.type === constants.VERTEX_SHADER || compiles(shader.source),
    createProgram: () => {
      const program = { fragment: "" };
      state.programs.add(program);
      return program;
    },
    attachShader: (program, shader) => {
      if (shader.type === constants.FRAGMENT_SHADER) program.fragment = shader.source;
    },
    getProgramParameter: (program, name) => (name === constants.ACTIVE_UNIFORMS ? uniforms(program.fragment).length : true),
    getActiveUniform: (program, index) => uniforms(program.fragment)[index],
    getUniformLocation: (program, name) => ({ program, name }),
    deleteProgram: (program) => state.programs.delete(program),
    createFramebuffer: () => ({}),
    createTexture: () => ({}),
    texImage2D: (target, level, format, width, height) => {
      if (typeof height === "number" && height > 0) state.targets.push({ width, height });
    },
    bindFramebuffer: (target, framebuffer) => {
      state.bound = framebuffer;
    },
    useProgram: (program) => {
      state.program = program;
    },
    enable: (capability) => {
      if (capability === constants.BLEND) state.blend = true;
    },
    disable: (capability) => {
      if (capability === constants.BLEND) state.blend = false;
    },
    drawArrays: () => state.calls.push(["draw", state.program, state.blend]),
    blendFuncSeparate: record("blendFuncSeparate"),
    uniform4fv: record("uniform4fv"),
    uniform2f: record("uniform2f"),
    uniform1f: record("uniform1f"),
    getExtension: () => null,
  };
  const gl = new Proxy(answers, { get: (target, name) => (name in target ? target[name] : () => {}) });
  const listeners = new Map();
  const canvas = {
    getContext: () => gl,
    addEventListener: (type, listener) => listeners.set(type, listener),
    removeEventListener: (type) => listeners.delete(type),
  };
  return { gl, canvas, state, constants, listeners };
}

function effectSample(renderer, overrides = {}) {
  return renderer.sample(0, {}, {
    working: { width: 256, height: 144 }, crop: { x: 0, y: 0, width: 1, height: 1 }, radius: { x: 9, y: 9 },
    operations: [{ kind: 0, amount: 0.5, tint: [0, 0, 0, 0] }], ...overrides,
  });
}

test("oversize pictures are cropped to the working size before upload and restyled from that crop", () => {
  const { canvas, gl } = makeEffectGl();
  const renderer = new AmbientRenderer(canvas);
  const draws = [];
  const uploads = [];
  const crops = [];
  const stages = [];
  canvas.ownerDocument = { createElement() {
    const stage = { getContext: () => painter };
    const painter = { canvas: stage, clearRect() {}, drawImage: (...args) => draws.push(args) };
    stages.push(stage);
    return stage;
  } };
  gl.texImage2D = (...args) => {
    if (args.length === 6) uploads.push(args.at(-1));
  };
  gl.uniform4f = (location, ...values) => {
    if (location.name === "crop") crops.push(values);
  };
  const sample = (source, width, height, crop) => {
    crops.length = 0;
    return renderer.sample(0, source, { working: { width, height }, crop, radius: { x: 0, y: 0 } });
  };
  const video = { videoWidth: 1920, videoHeight: 1080, width: 800, height: 600 };
  const inset = { x: 0.25, y: 0, width: 0.5, height: 1 };
  assert.equal(sample(video, 160, 180, inset), true);
  const [stage] = stages;
  assert.deepEqual(draws, [[video, -80, -0, 320, 180]]);
  assert.deepEqual([stage.width, stage.height], [160, 180]);
  assert.equal(uploads[0], stage);
  assert.deepEqual(crops[0], [0, 0, 1, 1]);
  assert.equal(sample(null, 160, 180, inset), true);
  assert.deepEqual(crops[0], [0, 0, 1, 1]);
  assert.equal(uploads.length, 1);

  const frame = { displayWidth: 1080, displayHeight: 1920, codedWidth: 1920, codedHeight: 1080 };
  const portrait = { x: 0, y: 0.25, width: 1, height: 0.5 };
  assert.equal(sample(frame, 180, 160, portrait), true);
  assert.deepEqual(draws.at(-1), [frame, -0, -80, 180, 320]);
  assert.deepEqual([stage.width, stage.height], [180, 160]);
  assert.equal(uploads.at(-1), stage);
  const picture = { width: 960, height: 1080 };
  assert.equal(sample(picture, 180, 160, portrait), true);
  assert.deepEqual(draws.at(-1), [picture, -0, -80, 180, 320]);
  assert.equal(stages.length, 1);
  const pixels = { width: 2, height: 2, data: new Uint8ClampedArray(16) };
  assert.equal(sample(pixels, 2, 2, inset), true);
  assert.equal(uploads.at(-1), pixels);
  assert.deepEqual(crops[0], [0.25, 0, 0.5, 1]);
});

test("a failed upload drops its cached sample and releases a tainted sampling canvas", () => {
  const { canvas, gl } = makeEffectGl();
  const renderer = new AmbientRenderer(canvas);
  const stages = [];
  canvas.ownerDocument = { createElement() {
    const stage = { getContext: () => ({ canvas: stage, clearRect() {}, drawImage() {} }) };
    stages.push(stage);
    return stage;
  } };
  const video = { videoWidth: 1920, videoHeight: 1080 };
  const options = { working: { width: 256, height: 144 }, crop: { x: 0, y: 0, width: 1, height: 1 },
    radius: { x: 0, y: 0 } };
  assert.equal(renderer.sample(0, video, options), true);
  gl.texImage2D = (...args) => {
    if (args.at(-1) === stages[0]) throw new DOMException("canvas is tainted", "SecurityError");
  };
  assert.equal(renderer.sample(1, video, options), false);
  assert.equal(renderer.sample(1, null, options), false);
  assert.equal(renderer.sample(0, video, options), true);
  assert.equal(stages.length, 2);
  gl.getError = () => 1;
  assert.equal(renderer.sample(1, video, options), false);
  gl.getError = () => 0;
  assert.equal(renderer.sample(1, null, options), false);
});

function sigmas(state) {
  return state.calls.filter(([name, location]) => name === "uniform1f" && location.name === "sigma")
    .map(([, , value]) => value);
}

test("a registered effect is the single final pass, drawn through its own program at the working size", () => {
  const { canvas, state, constants } = makeEffectGl({
    uniforms: () => [
      { name: "image", type: 6, size: 1 }, { name: "extent", type: 7, size: 1 },
      { name: "parameters[0]", type: 8, size: 4 },
    ],
  });
  const renderer = new AmbientRenderer(canvas);
  const builtIn = state.programs.size;
  const { entry } = ambientEffectRegistration(glow({ parameters: [{ name: "strength" }] }));
  const values = ambientEffectValues(entry, { strength: 0.75 });
  state.calls.length = 0;
  assert.equal(effectSample(renderer, { effect: { entry, values } }), true);
  assert.equal(state.programs.size, builtIn + 1);
  const effectProgram = [...state.programs].at(-1);
  assert.equal(effectProgram.fragment, glowFragment);
  const draws = state.calls.filter(([name]) => name === "draw");
  assert.deepEqual(draws.filter(([, program]) => program === effectProgram), [["draw", effectProgram, true]]);
  assert.equal(draws.at(-1)[1], effectProgram);
  assert.ok(draws.slice(0, -1).every(([, , blend]) => blend === false));
  assert.equal(state.blend, false);
  assert.deepEqual(state.calls.find(([name]) => name === "blendFuncSeparate").slice(1),
    [constants.SRC_ALPHA, constants.ZERO, constants.ONE, constants.ZERO]);
  const [, location, uploaded] = state.calls.find(([name]) => name === "uniform4fv");
  assert.equal(location.name, "parameters");
  assert.deepEqual(uploaded, values);
  assert.deepEqual(state.calls.find(([name, at]) => name === "uniform2f" && at.name === "extent").slice(2), [256, 144]);
  assert.ok(sigmas(state).every((sigma) => sigma === 0));
  assert.ok(state.targets.every(({ width, height }) => width <= 256 && height <= 144));
  state.calls.length = 0;
  assert.equal(effectSample(renderer, { effect: { entry, values } }), true);
  assert.equal(state.programs.size, builtIn + 1);
  const blurred = ambientEffectRegistration(glow({ blur: true })).entry;
  state.calls.length = 0;
  assert.equal(effectSample(renderer, { effect: { entry: blurred, values: ambientEffectValues(blurred, {}) } }), true);
  assert.equal(state.programs.size, builtIn + 1);
  assert.equal(state.programs.has(effectProgram), false);
  assert.ok(sigmas(state).some((sigma) => sigma > 0));
  assert.ok(state.targets.every(({ width, height }) => width <= 256 && height <= 144));
  renderer.dispose();
  assert.equal(state.programs.size, 0);
});

test("an effect whose shader does not build, or declares the uniforms differently, leaves the fallback", () => {
  const cases = [
    { compiles: (source) => source !== glowFragment },
    { uniforms: (fragment) => (fragment === glowFragment ? [{ name: "parameters", type: 9, size: 1 }] : []) },
    { uniforms: (fragment) => (fragment === glowFragment ? [{ name: "parameters[0]", type: 8, size: 5 }] : []) },
    { uniforms: (fragment) => (fragment === glowFragment ? [{ name: "extent", type: 8, size: 1 }] : []) },
    { uniforms: (fragment) => (fragment === glowFragment ? [{ name: "image", type: 7, size: 1 }] : []) },
  ];
  for (const [index, options] of cases.entries()) {
    const { canvas, state } = makeEffectGl(options);
    const renderer = new AmbientRenderer(canvas);
    const builtIn = [...state.programs];
    const { entry } = ambientEffectRegistration(glow());
    const effect = { entry, values: ambientEffectValues(entry, {}) };
    state.calls.length = 0;
    assert.equal(effectSample(renderer, { effect }), true, String(index));
    const draws = state.calls.filter(([name]) => name === "draw");
    assert.ok(draws.every(([, program, blend]) => builtIn.includes(program) && blend === false), String(index));
    assert.equal(draws.at(-1)[1], builtIn[1], String(index));
    assert.ok(sigmas(state).some((sigma) => sigma > 0), String(index));
    const built = state.programs.size;
    assert.equal(effectSample(renderer, { effect }), true, String(index));
    assert.equal(state.programs.size, built, String(index));
  }
});

test("a shader with fewer parameter vectors receives only the slots it declares", () => {
  const { canvas, state } = makeEffectGl({
    uniforms: (fragment) => (fragment === glowFragment ? [{ name: "parameters", type: 8, size: 1 }] : []),
  });
  const renderer = new AmbientRenderer(canvas);
  const { entry } = ambientEffectRegistration(glow({ parameters: [{ name: "strength", value: 2 }] }));
  assert.equal(effectSample(renderer, { effect: { entry, values: ambientEffectValues(entry, {}) } }), true);
  assert.deepEqual(state.calls.find(([name]) => name === "uniform4fv")[2], [2, 0, 0, 0]);
});

test("a restored context builds the effect program again", () => {
  const { canvas, state, listeners } = makeEffectGl();
  const renderer = new AmbientRenderer(canvas);
  const { entry } = ambientEffectRegistration(glow());
  const effect = { entry, values: ambientEffectValues(entry, {}) };
  assert.equal(effectSample(renderer, { effect }), true);
  const before = state.programs.size;
  listeners.get("webglcontextlost")({ preventDefault() {} });
  assert.equal(renderer.available, false);
  state.programs.clear();
  listeners.get("webglcontextrestored")();
  assert.equal(effectSample(renderer, { effect }), true);
  assert.equal(state.programs.size, before);
});
