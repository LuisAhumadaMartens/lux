import assert from "node:assert/strict";
import { test } from "node:test";
import { AMBIENT_NOISE_TILE, ambientNoiseTile } from "./ambient_fill.mjs";
import {
  GLASS_QUERIES, GlassSurfaces, glassBackdropFilter, glassNoiseTexels, glassRecipe,
} from "./glass_surface.mjs";

const overlay = { space: "srgb", red: 0, green: 0, blue: 0, alpha: 0.5 };
const wide = { space: "display-p3", red: 0.2, green: 0.4, blue: 0.6, alpha: 0.8 };

function glass(filter = "frost", more = {}) {
  return { kind: "glass", filter, ...more };
}

function stack(...operations) {
  return { frost: { operations } };
}

const frost = stack({ op: "blur", radius_px: 24 }, { op: "saturate", amount: 1.6 }, { op: "noise", amount: 0.03 });

test("a glass stack becomes a blur, filter functions and layers in list order", () => {
  assert.deepEqual(glassRecipe(glass("frost", { tint: overlay }), frost), {
    blur: { unit: "px", amount: 24 },
    functions: ["saturate(1.6)"],
    layers: [{ kind: "noise", amount: 0.03 }, { kind: "tint", colour: "rgb(0% 0% 0% / 0.5)" }],
  });
  assert.deepEqual(glassRecipe(glass(), stack(
    { op: "brightness", amount: 0.5 }, { op: "contrast", amount: 1.5 }, { op: "opacity", amount: 0.5 },
    { op: "tint", amount: 0.5, color: wide }, { op: "vignette", amount: 0.3 },
  )), {
    blur: null,
    functions: ["brightness(0.5)", "contrast(1.5)", "opacity(0.5)"],
    layers: [{ kind: "tint", colour: "color(display-p3 0.2 0.4 0.6 / 0.4)" }, { kind: "vignette", amount: 0.3 }],
  });
});

test("a surface that CSS cannot draw in order has no recipe", () => {
  const cases = [
    [{ kind: "solid", color: overlay }, frost],
    [{ kind: "scrim" }, frost],
    [undefined, frost],
    [{ kind: "glass" }, frost],
    [glass("missing"), frost],
    [glass("constructor"), frost],
    [glass(), undefined],
    [glass(), { frost: {} }],
    [glass(), stack()],
    [glass(), stack({ op: "sepia", amount: 1 })],
    [glass(), stack({ op: "saturate", amount: 1 }, { op: "blur", radius_px: 4 })],
    [glass(), stack({ op: "tint", amount: 1, color: overlay }, { op: "brightness", amount: 1 })],
    [glass(), stack({ op: "vignette", amount: 1 }, { op: "saturate", amount: 1 })],
    [glass(), stack({ op: "noise", amount: 0.1 }, { op: "opacity", amount: 1 })],
    [glass(), stack({ op: "tint", amount: 1 })],
    [glass(), stack(...Array.from({ length: 9 }, () => ({ op: "opacity", amount: 1 })))],
  ];
  for (const [surface, filters] of cases) {
    assert.equal(glassRecipe(surface, filters), null, JSON.stringify([surface, filters]));
  }
});

test("a pixel blur is used as written and a percentage is of the shorter side of the surface", () => {
  const recipe = (blur) => glassRecipe(glass(), stack(blur, { op: "saturate", amount: 2 }));
  const box = { width: 600, height: 80 };
  assert.equal(glassBackdropFilter(recipe({ op: "blur", radius_px: 24 }), box), "blur(24px) saturate(2)");
  assert.equal(glassBackdropFilter(recipe({ op: "blur", radius_px: 90 }), box), "blur(64px) saturate(2)");
  assert.equal(glassBackdropFilter(recipe({ op: "blur", radius_percent: 10 }), box), "blur(8px) saturate(2)");
  assert.equal(glassBackdropFilter(recipe({ op: "blur", radius_percent: 90 }), box), "blur(20px) saturate(2)");
  assert.equal(glassBackdropFilter(recipe({ op: "blur", radius_percent: 10 }), { width: 0, height: 0 }),
    "saturate(2)");
  assert.equal(glassBackdropFilter(glassRecipe(glass(), stack({ op: "noise", amount: 0.1 })), box), "none");
});

test("the noise layer adds the shared tile exactly at mid grey and within the amount elsewhere", () => {
  const amount = 0.2;
  const tile = ambientNoiseTile();
  const texels = glassNoiseTexels(amount);
  assert.equal(texels.length, AMBIENT_NOISE_TILE * AMBIENT_NOISE_TILE * 4);
  for (const [index, sample] of tile.entries()) {
    const [red, green, blue, alpha] = texels.subarray(index * 4, index * 4 + 4);
    assert.equal(red, green);
    assert.equal(green, blue);
    const coverage = alpha / 255;
    for (const colour of [0, 0.25, 0.5, 0.75, 1]) {
      const drawn = colour * (1 - coverage) + red / 255 * coverage;
      const wanted = Math.min(Math.max(colour + amount * (2 * sample / 255 - 1), 0), 1);
      assert.ok(Math.abs(drawn - wanted) <= (colour === 0.5 ? 0.5 / 255 : amount) + 1e-9,
        `texel ${index} over ${colour}: ${drawn} for ${wanted}`);
    }
  }
});

class FakeTarget {
  listeners = new Map();

  addEventListener(type, listener) {
    if (!this.listeners.has(type)) this.listeners.set(type, new Set());
    this.listeners.get(type).add(listener);
  }

  removeEventListener(type, listener) {
    this.listeners.get(type)?.delete(listener);
  }

  dispatch(type) {
    for (const listener of [...this.listeners.get(type) ?? []]) listener();
  }

  count(type) {
    return this.listeners.get(type)?.size ?? 0;
  }
}

class FakeStyle {
  values = new Map();

  setProperty(name, value) {
    this.values.set(name, value);
  }

  removeProperty(name) {
    this.values.delete(name);
  }
}

class FakeNode {
  style = new FakeStyle();
  attributes = new Map();
  children = [];
  parent = null;
  offsetWidth = 600;
  offsetHeight = 80;
  width = 0;
  height = 0;
  fills = [];

  constructor(tag = "div") {
    this.tag = tag;
  }

  setAttribute(name, value) {
    this.attributes.set(name, value);
  }

  removeAttribute(name) {
    this.attributes.delete(name);
  }

  querySelector(selector) {
    const name = selector.slice(":scope > .".length);
    return this.children.find((child) => child.attributes.get("class") === name) ?? null;
  }

  append(child) {
    child.parent = this;
    this.children.push(child);
  }

  prepend(child) {
    child.parent = this;
    this.children.unshift(child);
  }

  remove() {
    this.parent?.children.splice(this.parent.children.indexOf(this), 1);
    this.parent = null;
  }

  getContext() {
    return {
      createImageData: (width, height) => ({ data: new Uint8ClampedArray(width * height * 4) }),
      putImageData: () => {},
      createPattern: () => "pattern",
      fillRect: (...box) => this.fills.push(box),
    };
  }
}

function fixture() {
  const settings = new Map();
  const video = new FakeTarget();
  const queries = new Map(GLASS_QUERIES.map((query) => [query, Object.assign(new FakeTarget(), { matches: false })]));
  const observed = new Set();
  const observers = [];
  const state = { highContrast: false, supported: true, memory: 8 };
  class ResizeObserver {
    constructor(callback) {
      this.callback = callback;
      observers.push(this);
    }

    observe(node) {
      observed.add(node);
    }

    unobserve(node) {
      observed.delete(node);
    }

    disconnect() {
      observed.clear();
    }
  }
  const surfaces = new GlassSurfaces({
    video,
    setting: (key) => settings.get(key),
    highContrast: () => state.highContrast,
  }, {
    document: { createElement: (tag) => new FakeNode(tag) },
    matchMedia: (query) => queries.get(query),
    ResizeObserver,
    supports: () => state.supported,
    devicePixelRatio: () => 2,
    deviceMemory: () => state.memory,
  });
  const node = new FakeNode();
  const entry = { node, recipe: glassRecipe(glass("frost", { tint: overlay }), frost), fallback: "rgb(10% 10% 10%)" };
  return { surfaces, node, entry, video, settings, queries, state, observed, observers };
}

function drawn(node) {
  return node.attributes.has("data-glass") && node.children.length === 1 && !node.style.values.has("background-color");
}

function solid(node) {
  return !node.attributes.has("data-glass") && node.children.length === 0
    && node.style.values.get("background-color") === "rgb(10% 10% 10%)";
}

test("draws glass as a filtered layer with its overlays", () => {
  const { surfaces, node, entry } = fixture();
  surfaces.show([entry]);
  assert.ok(drawn(node));
  const [layer] = node.children;
  assert.equal(layer.attributes.get("class"), "glass");
  assert.equal(layer.style.values.get("backdrop-filter"), "blur(24px) saturate(1.6)");
  assert.equal(layer.style.values.get("-webkit-backdrop-filter"), "blur(24px) saturate(1.6)");
  assert.deepEqual(layer.children.map((child) => child.attributes.get("class")), ["glass-noise", "glass-tint"]);
  const [noise, tint] = layer.children;
  assert.deepEqual([noise.tag, noise.width, noise.height], ["canvas", 1200, 160]);
  assert.deepEqual(noise.fills, [[0, 0, 1200, 160]]);
  assert.equal(tint.style.values.get("background-color"), "rgb(0% 0% 0% / 0.5)");
});

test("a resize redraws the blur and the noise", () => {
  const { surfaces, node, entry, observers } = fixture();
  surfaces.show([{ ...entry, recipe: glassRecipe(glass(), stack({ op: "blur", radius_percent: 10 })) }]);
  const [layer] = node.children;
  assert.equal(layer.style.values.get("backdrop-filter"), "blur(8px)");
  node.offsetHeight = 120;
  observers[0].callback([{ target: node }]);
  assert.equal(layer.style.values.get("backdrop-filter"), "blur(12px)");
});

test("every reason to be solid switches at once and back again", () => {
  const { surfaces, node, entry, settings, queries, state } = fixture();
  surfaces.show([entry]);
  const reasons = [
    ["setting", () => settings.set("ui.surface.glass.enabled", false), () => settings.clear()],
    ["low-memory profile", () => settings.set("perf.profile", "low_memory"), () => settings.clear()],
    ["small device", () => { state.memory = 1; }, () => { state.memory = 8; }],
    ["high contrast", () => { state.highContrast = true; }, () => { state.highContrast = false; }],
    ["no backdrop filter", () => { state.supported = false; }, () => { state.supported = true; }],
  ];
  for (const [name, apply, undo] of reasons) {
    apply();
    surfaces.refresh();
    assert.ok(solid(node), name);
    assert.equal(surfaces.drawn, false, name);
    undo();
    surfaces.refresh();
    assert.ok(drawn(node), name);
  }
  for (const [query, list] of queries) {
    list.matches = true;
    list.dispatch("change");
    assert.ok(solid(node), query);
    list.matches = false;
    list.dispatch("change");
    assert.ok(drawn(node), query);
  }
});

test("protected video is solid from the first protected event until the next load", () => {
  const { surfaces, node, entry, video } = fixture();
  surfaces.show([entry]);
  for (const type of ["encrypted", "webkitneedkey"]) {
    video.dispatch(type);
    assert.ok(solid(node), type);
    surfaces.refresh();
    assert.ok(solid(node), type);
    video.dispatch("emptied");
    assert.ok(drawn(node), type);
  }
  video.mediaKeys = {};
  surfaces.refresh();
  assert.ok(solid(node));
  video.dispatch("emptied");
  assert.ok(solid(node));
});

test("protection seen before there is any glass still applies", () => {
  const { surfaces, node, entry, video } = fixture();
  video.dispatch("encrypted");
  surfaces.show([entry]);
  assert.ok(solid(node));
});

test("a region that leaves the layout loses its layer and its observers", () => {
  const { surfaces, node, entry, queries, observed } = fixture();
  surfaces.show([entry]);
  surfaces.show([entry]);
  assert.equal(node.children.length, 1);
  assert.deepEqual([...observed], [node]);
  surfaces.show([]);
  assert.equal(node.children.length, 0);
  assert.equal(node.attributes.has("data-glass"), false);
  assert.equal(observed.size, 0);
  assert.equal(surfaces.drawn, false);
  for (const list of queries.values()) assert.equal(list.count("change"), 0);
});

test("a disconnected element stops watching and draws again when it returns", () => {
  const { surfaces, node, entry, queries, state, observed } = fixture();
  surfaces.show([entry]);
  surfaces.suspend();
  for (const list of queries.values()) assert.equal(list.count("change"), 0);
  assert.equal(observed.size, 0);
  state.highContrast = true;
  surfaces.resume();
  assert.ok(solid(node));
  for (const list of queries.values()) assert.equal(list.count("change"), 1);
  assert.deepEqual([...observed], [node]);
});
