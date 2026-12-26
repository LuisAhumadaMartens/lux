import assert from "node:assert/strict";
import { readdirSync, readFileSync } from "node:fs";
import test from "node:test";

import { CaptionLayer } from "./caption_layer.mjs";

const goldenDirectory = new URL("../test/umbra/player_ui/caption_golden/", import.meta.url);

class FakeStyle {
  constructor() {
    this.values = new Map();
  }

  setProperty(name, value) {
    this.values.set(name, String(value));
  }

  removeProperty(name) {
    this.values.delete(name);
  }

  getPropertyValue(name) {
    return this.values.get(name) ?? "";
  }
}

class FakeNode {
  constructor(ownerDocument, tag) {
    this.ownerDocument = ownerDocument;
    this.tag = tag;
    this.children = [];
    this.parent = null;
    this.attributes = new Map();
    this.style = new FakeStyle();
    this.textContent = "";
    this.animations = [];
  }

  get firstChild() {
    return this.children[0] ?? null;
  }

  get parentNode() {
    return this.parent;
  }

  get nextSibling() {
    if (this.parent === null) {
      return null;
    }
    return this.parent.children[this.parent.children.indexOf(this) + 1] ?? null;
  }

  appendChild(child) {
    child.remove();
    child.parent = this;
    this.children.push(child);
    return child;
  }

  insertBefore(child, reference) {
    child.remove();
    child.parent = this;
    const index = reference === null ? this.children.length : this.children.indexOf(reference);
    this.children.splice(index, 0, child);
    return child;
  }

  remove() {
    if (this.parent !== null) {
      this.parent.children.splice(this.parent.children.indexOf(this), 1);
      this.parent = null;
    }
  }

  setAttribute(name, value) {
    this.attributes.set(name, String(value));
  }

  getAttribute(name) {
    return this.attributes.get(name) ?? null;
  }

  animate(keyframes, options) {
    this.animations.push({ keyframes, options });
  }
}

class FakeDocument {
  createElement(tag) {
    return new FakeNode(this, tag);
  }
}

function textOf(node) {
  return node.children.length === 0
    ? node.textContent
    : node.children.map(textOf).join(node.tag === "div" && node.children[0].tag === "div" ? "\n" : "");
}

function measure(node) {
  const lines = textOf(node).split("\n");
  const longest = Math.max(...lines.map((line) => line.length));
  const maxWidth = node.style.getPropertyValue("max-width");
  const width = Math.max(10, longest * 10);
  return { width, height: lines.length * 20 };
}

function makeLayer(options = {}) {
  const document = new FakeDocument();
  const container = document.createElement("div");
  container.ownerDocument = document;
  const size = options.size ?? { width: 1000, height: 500 };
  const layer = new CaptionLayer(container, {
    measure,
    size: () => size,
    lineHeight: () => 20,
    observeResize: false,
    requestFrame: null,
    ...options.layer,
  });
  return { layer, container, document, size };
}

function axis(overrides = {}) {
  return { from: "start", anchor: "start", unit: "percent", offset: 0, extent: null, ...overrides };
}

function run(text, overrides = {}) {
  return {
    text, voice: "", language: "", classes: [], bold: false, italic: false, underline: false,
    font_family: null, font_size: 0, colour: null, background: null, ...overrides,
  };
}

function cue(id, text, overrides = {}) {
  return {
    track: 0, id, start_us: 0, end_us: 5_000_000, region: null, writing_mode: "horizontal", direction: "ltr",
    text_align: "centre", placement: "flow",
    box: {
      horizontal: axis({ anchor: "centre", offset: 50, extent: 100 }),
      vertical: axis({ from: "end", anchor: "end", unit: "lines", offset: 0 }),
    },
    fade_in_us: 0, fade_out_us: 0, runs: [run(text)], ruby: null, ...overrides,
  };
}

const noPreferences = Object.freeze({
  enabled: null, font_family: null, font_size_scale: null, text_color: null, text_opacity: null,
  background_color: null, background_opacity: null, window_color: null, window_opacity: null,
  edge_style: null, position_offset_percent: null,
});

function documentOf(cues, overrides = {}) {
  return {
    version: 1, showing: 1, safe_area: { inset_percent: 0 }, avoid_controls: true,
    preferences: noPreferences, cues, bitmap_cues: [], ...overrides,
  };
}

function rectOf(node) {
  const { width, height } = measure(node);
  return {
    x: Number.parseFloat(node.style.getPropertyValue("left")),
    y: Number.parseFloat(node.style.getPropertyValue("top")),
    width,
    height,
  };
}

function cueNodes(layer) {
  return layer.safe.children;
}

test("a cue element is painted for each cue of the document, in order", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One"), cue("2", "Two", {
    box: { horizontal: axis({ anchor: "start", offset: 10, extent: 40 }), vertical: axis({ offset: 10 }) },
  })]));
  const nodes = cueNodes(layer);
  assert.equal(nodes.length, 2);
  assert.deepEqual(nodes.map((node) => node.getAttribute("data-caption-cue")), ["1", "2"]);
  assert.equal(nodes[1].style.getPropertyValue("max-width"), "40%");
  assert.equal(nodes[1].style.getPropertyValue("visibility"), "visible");
});

test("the safe rectangle takes the inset of the document", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One")], { safe_area: { inset_percent: 5 } }));
  for (const edge of ["top", "right", "bottom", "left"]) {
    assert.equal(layer.safe.style.getPropertyValue(edge), "5%");
  }
});

test("boxes sit where the percentages of the document put them", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("centre", "Centre", {
      box: { horizontal: axis({ anchor: "centre", offset: 50, extent: 100 }), vertical: axis({ offset: 20 }) },
    }),
    cue("start", "Start", {
      box: { horizontal: axis({ anchor: "start", offset: 10, extent: 60 }), vertical: axis({ anchor: "centre", offset: 50 }) },
    }),
    cue("end", "End", {
      box: { horizontal: axis({ anchor: "end", offset: 75, extent: 40 }), vertical: axis({ anchor: "end", offset: 90 }) },
    }),
  ]));
  const [centre, start, end] = [...cueNodes(layer)].map(rectOf);
  assert.ok(Math.abs(centre.x - (500 - centre.width / 2)) <= 1);
  assert.ok(Math.abs(centre.y - 100) <= 1);
  assert.ok(Math.abs(start.x - 100) <= 1);
  assert.ok(Math.abs(start.y - (250 - start.height / 2)) <= 1);
  assert.ok(Math.abs(end.x - (750 - end.width)) <= 1);
  assert.ok(Math.abs(end.y - (450 - end.height)) <= 1);
});

test("snapped lines count from the top or from the bottom in line heights", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("top", "Top", { box: { horizontal: axis({ anchor: "centre", offset: 50 }), vertical: axis({ unit: "lines", offset: 2 }) } }),
    cue("bottom", "Bottom", {
      box: { horizontal: axis({ anchor: "centre", offset: 50 }), vertical: axis({ from: "end", anchor: "end", unit: "lines", offset: 3 }) },
    }),
  ]));
  const [top, bottom] = [...cueNodes(layer)].map(rectOf);
  assert.equal(top.y, 40);
  assert.equal(bottom.y, 500 - 60 - bottom.height);
});

test("a box stays inside the safe rectangle", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("left", "A long caption", {
      box: { horizontal: axis({ anchor: "centre", offset: 0 }), vertical: axis({ anchor: "end", offset: 100 }) },
    }),
  ]));
  const [rect] = [...cueNodes(layer)].map(rectOf);
  assert.equal(rect.x, 0);
  assert.equal(rect.y, 500 - rect.height);
});

test("vertical text swaps the axes of the document", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("tall", "Tall", {
      writing_mode: "vertical_rl",
      box: {
        horizontal: axis({ from: "end", anchor: "end", unit: "lines", offset: 1 }),
        vertical: axis({ anchor: "centre", offset: 30, extent: 100 }),
      },
    }),
  ]));
  const node = cueNodes(layer)[0];
  assert.equal(node.style.getPropertyValue("writing-mode"), "vertical-rl");
  assert.equal(node.style.getPropertyValue("max-height"), "100%");
  const rect = rectOf(node);
  assert.equal(rect.x, 1000 - 20 - rect.width);
});

test("vertical text that grows right counts its lines from the left edge", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("tall", "Tall", {
      writing_mode: "vertical_lr",
      box: {
        horizontal: axis({ unit: "lines", offset: 1 }),
        vertical: axis({ anchor: "centre", offset: 30, extent: 60 }),
      },
    }),
  ]));
  const node = cueNodes(layer)[0];
  assert.equal(node.style.getPropertyValue("writing-mode"), "vertical-lr");
  assert.equal(node.style.getPropertyValue("max-height"), "60%");
  assert.equal(node.style.getPropertyValue("max-width"), "");
  assert.equal(rectOf(node).x, 20);
});

test("a reused cue follows the inline extent when its writing axis changes", () => {
  const { layer } = makeLayer();
  const horizontal = cue("1", "One", {
    box: { horizontal: axis({ extent: 40 }), vertical: axis() },
  });
  const vertical = cue("1", "One", {
    writing_mode: "vertical_lr",
    box: { horizontal: axis(), vertical: axis({ extent: 10 }) },
  });
  layer.paint(documentOf([horizontal]));
  const [node] = cueNodes(layer);
  assert.equal(node.style.getPropertyValue("max-width"), "40%");

  layer.paint(documentOf([vertical]));
  assert.equal(cueNodes(layer)[0], node);
  assert.equal(node.style.getPropertyValue("max-height"), "10%");
  assert.equal(node.style.getPropertyValue("max-width"), "");

  layer.paint(documentOf([horizontal]));
  assert.equal(cueNodes(layer)[0], node);
  assert.equal(node.style.getPropertyValue("max-width"), "40%");
  assert.equal(node.style.getPropertyValue("max-height"), "");
});

test("overlapping vertical cues stack in the direction their lines grow", () => {
  const column = (id, mode, horizontal) => cue(id, id, {
    writing_mode: mode,
    box: { horizontal, vertical: axis({ anchor: "centre", offset: 50, extent: 100 }) },
  });
  const fromRight = axis({ from: "end", anchor: "end", unit: "lines", offset: 0 });
  const fromLeft = axis({ unit: "lines", offset: 0 });
  const { layer: growingLeft } = makeLayer();
  growingLeft.paint(documentOf([
    column("1", "vertical_rl", fromRight), column("2", "vertical_rl", fromRight),
  ]));
  const [first, second] = [...cueNodes(growingLeft)].map(rectOf);
  assert.equal(first.x, 1000 - first.width);
  assert.equal(second.x, first.x - second.width);
  assert.equal(second.y, first.y);
  const { layer: growingRight } = makeLayer();
  growingRight.paint(documentOf([
    column("1", "vertical_lr", fromLeft), column("2", "vertical_lr", fromLeft),
  ]));
  const [left, next] = [...cueNodes(growingRight)].map(rectOf);
  assert.equal(left.x, 0);
  assert.equal(next.x, left.width);
  assert.equal(next.y, left.y);
});

test("flow cues that overlap stack away from the bottom edge", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "First"), cue("2", "Second")]));
  const [first, second] = [...cueNodes(layer)].map(rectOf);
  assert.equal(first.y, 500 - first.height);
  assert.equal(second.y, first.y - second.height);
});

test("cues of different regions do not move one another", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("1", "First", { region: "a" }),
    cue("2", "Second", { region: "b" }),
  ]));
  const [first, second] = [...cueNodes(layer)].map(rectOf);
  assert.equal(second.y, first.y);
});

test("captions rise above the controls while the chrome is visible and return when it hides", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Caption")]));
  const node = cueNodes(layer)[0];
  const resting = rectOf(node);
  assert.equal(resting.y, 500 - resting.height);
  layer.setControlsTop(420);
  assert.equal(rectOf(node).y, 420 - resting.height);
  layer.setControlsTop(null);
  assert.equal(rectOf(node).y, resting.y);
});

function displayedRect(node) {
  const rect = rectOf(node);
  const [dx = 0, dy = 0] = node.style.getPropertyValue("translate").split(" ")
    .filter(Boolean).map(Number.parseFloat);
  return { ...rect, x: rect.x + dx, y: rect.y + dy };
}

test("a fixed cue takes the nearest clear corner and stays at home beside a badge", () => {
  const { layer } = makeLayer();
  const sign = cue("sign", "AB", { placement: "fixed", box: {
    horizontal: axis({ offset: 10 }), vertical: axis({ offset: 20 }),
  } });
  const obstacles = [
    { x: 116, y: 0, width: 4, height: 500 },
    { x: 0, y: 116, width: 1000, height: 4 },
  ];
  layer.setOccupiedRects(obstacles);
  layer.paint(documentOf([sign]));
  const node = cueNodes(layer)[0];
  assert.deepEqual(displayedRect(node), { x: 96, y: 96, width: 20, height: 20 });
  layer.paint(documentOf([sign], { avoid_controls: false }));
  assert.deepEqual(displayedRect(node), { x: 100, y: 100, width: 20, height: 20 });
  layer.setOccupiedRects([{ x: 120, y: 100, width: 20, height: 20 }]);
  layer.paint(documentOf([sign]));
  assert.deepEqual(displayedRect(node), { x: 100, y: 100, width: 20, height: 20 });
});

test("touching stacked captions keep distinct targets above a full width bar", () => {
  const { layer } = makeLayer();
  layer.setOccupiedRects([{ x: 0, y: 450, width: 1000, height: 50 }]);
  layer.paint(documentOf([cue("a", "AA"), cue("b", "BB")]));
  assert.deepEqual([...cueNodes(layer)].map(displayedRect), [
    { x: 490, y: 430, width: 20, height: 20 },
    { x: 490, y: 410, width: 20, height: 20 },
  ]);
});

test("a displaced cue leaves the clear home of another authored cue available", () => {
  const sign = (id, y) => cue(id, "AB", { placement: "fixed", box: {
    horizontal: axis({ offset: 10 }), vertical: axis({ offset: y }),
  } });
  const { layer } = makeLayer();
  layer.setOccupiedRects([{ x: 100, y: 100, width: 20, height: 20 }]);
  layer.paint(documentOf([sign("covered", 20), sign("clear", 16)]));
  assert.deepEqual([...cueNodes(layer)].map(displayedRect), [
    { x: 80, y: 100, width: 20, height: 20 }, { x: 100, y: 80, width: 20, height: 20 },
  ]);
});

test("the cue and its authored region background clear an intersecting badge together", () => {
  const { layer } = makeLayer();
  const bg = regionBackground({ x: 10, y: 20, width: 10, height: 10 });
  layer.setOccupiedRects([{ x: 100, y: 146, width: 100, height: 10 }]);
  layer.paint(documentOf([cue("a", "AB", { region: "r", placement: "fixed", box: {
    horizontal: axis({ offset: 10 }), vertical: axis({ offset: 20 }),
  } })], { region_backgrounds: [bg] }));
  assert.equal(displayedRect(cueNodes(layer)[0]).y, 96);
  assert.equal(regionNodes(layer)[0].style.getPropertyValue("translate"), "0px -4px");
});

test("avoidance eases, holds through flicker, and starts its return from the displayed position", () => {
  let now = 0;
  const { layer } = makeLayer({ layer: { now: () => now, requestFrame: () => 1 } });
  const badge = { x: 360, y: 460, width: 280, height: 40 };
  layer.paint(documentOf([cue("a", "AB")]));
  const node = cueNodes(layer)[0];
  layer.setOccupiedRects([badge]);
  const step = (time) => { now = time; layer.refresh(); return displayedRect(node).y; };
  assert.equal(step(0), 480);
  assert.equal(step(67.5), 445);
  assert.equal(step(135), 440);
  layer.setOccupiedRects([{ ...badge, y: 460.75 }]);
  assert.equal(step(150), 440);
  layer.setOccupiedRects([]);
  assert.equal(step(249), 440);
  layer.setOccupiedRects([badge]);
  assert.equal(step(260), 440);
  layer.setOccupiedRects([]);
  assert.equal(step(360), 440);
  assert.equal(step(427.5), 475);
  layer.setOccupiedRects([badge]);
  assert.equal(step(427.5), 475);
  assert.equal(step(562.5), 440);
  layer.setOccupiedRects([]);
  assert.equal(step(662.5), 440);
  assert.equal(step(797.5), 480);
});

test("a move that no collision forces waits for the hold, then follows without a second wait", () => {
  let now = 0;
  const { layer } = makeLayer({ layer: { now: () => now, requestFrame: () => 1 } });
  const bar = { x: 0, y: 470, width: 1000, height: 30 };
  const menu = { x: 400, y: 300, width: 200, height: 170 };
  layer.paint(documentOf([cue("a", "AB")]));
  const node = cueNodes(layer)[0];
  const step = (time) => {
    now = time;
    layer.refresh();
    const { x, y } = displayedRect(node);
    return [x, y];
  };
  layer.setOccupiedRects([bar, menu]);
  assert.deepEqual(step(135), [380, 450]);
  layer.setOccupiedRects([bar]);
  assert.deepEqual(step(234), [380, 450]);
  layer.setOccupiedRects([bar, menu]);
  layer.setOccupiedRects([bar]);
  assert.deepEqual(step(333), [380, 450]);
  assert.deepEqual(step(334), [380, 450]);
  layer.setOccupiedRects([{ ...bar, y: 475 }]);
  assert.deepEqual(step(469), [490, 455]);
  layer.setOccupiedRects([]);
  assert.deepEqual(step(568), [490, 455]);
  assert.deepEqual(step(569), [490, 455]);
  assert.deepEqual(step(704), [490, 480]);
});

test("shrinking the safe area during motion keeps the displayed cue inside it", () => {
  let now = 0;
  const { layer, size } = makeLayer({ layer: { now: () => now, requestFrame: () => 1 } });
  layer.paint(documentOf([cue("a", "AB")]));
  layer.setOccupiedRects([{ x: 0, y: 450, width: 1000, height: 50 }]);
  now = 67.5;
  layer.refresh();
  assert.equal(displayedRect(cueNodes(layer)[0]).y, 436.25);
  size.height = 30;
  layer.relayout();
  assert.equal(displayedRect(cueNodes(layer)[0]).y, 0);
  now += 135;
  layer.refresh();
  assert.equal(displayedRect(cueNodes(layer)[0]).y, 10);
});

test("controls do not move captions when the setting is off or the cue is fixed", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Caption")], { avoid_controls: false }));
  layer.setControlsTop(300);
  const resting = rectOf(cueNodes(layer)[0]);
  assert.equal(resting.y, 500 - resting.height);
  layer.paint(documentOf([cue("2", "Sign", {
    placement: "fixed",
    box: { horizontal: axis({ anchor: "centre", offset: 50 }), vertical: axis({ anchor: "end", offset: 100 }) },
  })], { avoid_controls: true }));
  const sign = rectOf(cueNodes(layer)[0]);
  assert.equal(sign.y, 500 - sign.height);
});

test("the position offset preference moves the group within the safe rectangle", () => {
  const { layer } = makeLayer();
  const preferences = { ...noPreferences, position_offset_percent: -10 };
  layer.paint(documentOf([cue("1", "Caption")], { preferences }));
  const rect = rectOf(cueNodes(layer)[0]);
  assert.equal(rect.y, 500 - rect.height - 50);
  layer.paint(documentOf([cue("1", "Caption")], { preferences: { ...noPreferences, position_offset_percent: 20 } }));
  assert.equal(rectOf(cueNodes(layer)[0]).y, 500 - rect.height);
});

test("the position offset never pushes captions below the safe rectangle when the controls sit lower", () => {
  const { layer } = makeLayer();
  const preferences = { ...noPreferences, position_offset_percent: 20 };
  layer.paint(documentOf([cue("1", "Caption")], { preferences, safe_area: { inset_percent: 10 } }));
  layer.setControlsTop(490);
  const rect = rectOf(cueNodes(layer)[0]);
  assert.equal(rect.y + rect.height, 400);
});

test("a preference for the text size overrides the size and nothing else", () => {
  const { layer } = makeLayer();
  const author = [cue("1", "Hello", { runs: [run("Hello", { colour: "#ff000080", bold: true })] })];
  layer.paint(documentOf(author));
  const before = cueNodes(layer)[0];
  const spanBefore = before.children[0].children[0];
  assert.equal(before.style.getPropertyValue("font-size"), "var(--lux-player-captions-font_size)");
  assert.equal(spanBefore.style.getPropertyValue("color"), "rgb(255 0 0 / 0.5019607843137255)");
  layer.paint(documentOf(author, { preferences: { ...noPreferences, font_size_scale: 1.5 } }));
  const after = cueNodes(layer)[0];
  const spanAfter = after.children[0].children[0];
  assert.equal(after.style.getPropertyValue("font-size"), "calc(var(--lux-player-captions-font_size) * 1.5)");
  assert.equal(spanAfter.style.getPropertyValue("color"), spanBefore.style.getPropertyValue("color"));
  assert.equal(spanAfter.style.getPropertyValue("font-weight"), "bold");
  assert.equal(
    spanAfter.style.getPropertyValue("background-color"),
    spanBefore.style.getPropertyValue("background-color"));
});

test("a preference for the background colour overrides the background only", () => {
  const { layer } = makeLayer();
  const author = [cue("1", "Hello", { runs: [run("Hello", { colour: "#00ff00ff" })] })];
  layer.paint(documentOf(author));
  const spanBefore = cueNodes(layer)[0].children[0].children[0];
  assert.equal(spanBefore.style.getPropertyValue("background-color"), "var(--lux-player-captions-window)");
  layer.paint(documentOf(author, {
    preferences: { ...noPreferences, background_color: "#102030", background_opacity: 0.5 },
  }));
  const span = cueNodes(layer)[0].children[0].children[0];
  assert.equal(span.style.getPropertyValue("background-color"), "rgb(16 32 48 / 0.5)");
  assert.equal(span.style.getPropertyValue("color"), spanBefore.style.getPropertyValue("color"));
});

test("an authored run background replaces the scrim unless a preference overrides it", () => {
  const { layer } = makeLayer();
  const author = [cue("1", "Hello", { runs: [run("Hello", { background: "#33669980" })] })];
  layer.paint(documentOf(author));
  const span = cueNodes(layer)[0].children[0].children[0];
  assert.equal(span.style.getPropertyValue("background-color"), "rgb(51 102 153 / 0.5019607843137255)");
  layer.paint(documentOf(author, {
    preferences: { ...noPreferences, background_color: "#102030", background_opacity: 0.5 },
  }));
  const overridden = cueNodes(layer)[0].children[0].children[0];
  assert.equal(overridden.style.getPropertyValue("background-color"), "rgb(16 32 48 / 0.5)");
});

test("an opacity preference alone keeps the author's colour", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Hello")], {
    preferences: { ...noPreferences, text_opacity: 0.4 },
  }));
  const span = cueNodes(layer)[0].children[0].children[0];
  assert.equal(
    span.style.getPropertyValue("color"),
    "color-mix(in srgb, var(--lux-player-captions-text) 40%, transparent)");
});

test("font family and edge style preferences reach the element", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Hello")], {
    preferences: { ...noPreferences, font_family: "monospace_serif", edge_style: "uniform" },
  }));
  const node = cueNodes(layer)[0];
  assert.match(node.style.getPropertyValue("font-family"), /Courier/);
  assert.match(node.style.getPropertyValue("text-shadow"), /0 0 3px/);
  layer.paint(documentOf([cue("1", "Hello")], {
    preferences: { ...noPreferences, font_family: "small_caps" },
  }));
  assert.equal(cueNodes(layer)[0].style.getPropertyValue("font-variant"), "small-caps");
});

test("captions switched off by a preference paint nothing", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Hello")], { preferences: { ...noPreferences, enabled: false } }));
  assert.equal(cueNodes(layer).length, 0);
});

test("styled runs, voices and ruby reach the markup", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "x", {
    runs: [
      run("a", { italic: true, underline: true, voice: "Bob", language: "en", classes: ["yellow"] }),
      run("b", { font_size: 20, font_family: "Georgia" }),
    ],
    ruby: "annotation",
  })]));
  const line = cueNodes(layer)[0].children[0];
  const ruby = line.children[0];
  assert.equal(ruby.tag, "ruby");
  const [first, second] = ruby.children;
  assert.equal(first.style.getPropertyValue("font-style"), "italic");
  assert.equal(first.style.getPropertyValue("text-decoration"), "underline");
  assert.equal(first.getAttribute("data-voice"), "Bob");
  assert.equal(first.getAttribute("lang"), "en");
  assert.equal(first.getAttribute("data-class"), "yellow");
  assert.equal(second.style.getPropertyValue("font-size"), "20px");
  assert.equal(second.style.getPropertyValue("font-family"), "Georgia");
  assert.equal(ruby.children[2].tag, "rt");
  assert.equal(ruby.children[2].textContent, "annotation");
});

test("frame-relative run sizes follow the frame height and the size preference", () => {
  const { layer, size } = makeLayer();
  layer.paint(documentOf([cue("1", "x", {
    font_size_basis_height: 100,
    runs: [run("a", { font_size: 5 }), run("b")],
  })]));
  const [first, second] = cueNodes(layer)[0].children[0].children;
  assert.equal(first.style.getPropertyValue("font-size"), "calc(var(--lux-caption-frame-height, 0px) * 0.05)");
  assert.equal(second.style.getPropertyValue("font-size"), "");
  assert.equal(layer.safe.style.getPropertyValue("--lux-caption-frame-height"), "500px");
  size.height = 800;
  layer.relayout();
  assert.equal(layer.safe.style.getPropertyValue("--lux-caption-frame-height"), "800px");
  layer.paint(documentOf([cue("1", "x", {
    font_size_basis_height: 100,
    runs: [run("a", { font_size: 5 })],
  })], { preferences: { ...noPreferences, font_size_scale: 2 } }));
  assert.equal(
    cueNodes(layer)[0].children[0].children[0].style.getPropertyValue("font-size"),
    "calc(var(--lux-caption-frame-height, 0px) * 0.1)",
  );
});

function regionBackground(overrides = {}) {
  return { track: 0, region: "r", x: 10, y: 20, width: 50, height: 25, colour: "#33669980", ...overrides };
}

function regionNodes(layer) {
  return layer.regionLayer.children;
}

test("a region background sits beneath the cues at the region rectangle", () => {
  const { layer, container } = makeLayer();
  layer.paint(documentOf([cue("1", "Caption", { region: "r" })], { region_backgrounds: [regionBackground()] }));
  const [node] = regionNodes(layer);
  assert.equal(node.getAttribute("data-caption-region-background"), "r");
  assert.equal(node.style.getPropertyValue("left"), "10%");
  assert.equal(node.style.getPropertyValue("top"), "20%");
  assert.equal(node.style.getPropertyValue("width"), "50%");
  assert.equal(node.style.getPropertyValue("height"), "25%");
  assert.equal(node.style.getPropertyValue("background-color"), "rgb(51 102 153 / 0.5019607843137255)");
  assert.ok(container.children.indexOf(layer.regionLayer) < container.children.indexOf(layer.safe));
  assert.equal(cueNodes(layer).length, 1);
});

test("a region background keeps its element across repaints and leaves with its region", () => {
  const { layer } = makeLayer();
  const cueOf = cue("1", "Caption", { region: "r" });
  layer.paint(documentOf([cueOf], { region_backgrounds: [regionBackground()] }));
  const [node] = regionNodes(layer);
  layer.paint(documentOf([cueOf], { version: 2, region_backgrounds: [regionBackground({ x: 30 })] }));
  assert.equal(regionNodes(layer)[0], node);
  assert.equal(node.style.getPropertyValue("left"), "30%");
  layer.paint(documentOf([cue("1", "Caption")], { version: 3 }));
  assert.equal(regionNodes(layer).length, 0);
  assert.equal(node.parent, null);
});

test("region backgrounds of different tracks do not share an element", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One", { region: "r" }), cue("2", "Two", { track: 1, region: "r" })], {
    region_backgrounds: [regionBackground(), regionBackground({ track: 1, x: 40 })],
  }));
  assert.equal(regionNodes(layer).length, 2);
});

test("viewer window preferences override a region background and disabled captions hide it", () => {
  const { layer } = makeLayer();
  const document = (preferences) => documentOf([cue("1", "Caption", { region: "r" })], {
    preferences, region_backgrounds: [regionBackground()],
  });
  layer.paint(document({ ...noPreferences, window_color: "#102030", window_opacity: 0.5 }));
  assert.equal(regionNodes(layer)[0].style.getPropertyValue("background-color"), "rgb(16 32 48 / 0.5)");
  layer.paint(document({ ...noPreferences, window_opacity: 0.5, enabled: false }));
  assert.equal(regionNodes(layer).length, 0);
});

test("a window colour keeps the authored opacity and a window opacity keeps the authored colour", () => {
  const { layer } = makeLayer();
  const document = (preferences) => documentOf([cue("1", "Caption", { region: "r" })], {
    preferences, region_backgrounds: [regionBackground()],
  });
  layer.paint(document({ ...noPreferences, window_color: "#102030" }));
  assert.equal(regionNodes(layer)[0].style.getPropertyValue("background-color"), "rgb(16 32 48 / 0.5019607843137255)");
  layer.paint(document({ ...noPreferences, window_opacity: 1 }));
  assert.equal(regionNodes(layer)[0].style.getPropertyValue("background-color"), "rgb(51 102 153 / 1)");
});

test("region backgrounds follow the order of the document when it changes", () => {
  const { layer } = makeLayer();
  const cues = [cue("1", "One", { region: "r" }), cue("2", "Two", { track: 1, region: "r" })];
  const first = regionBackground();
  const second = regionBackground({ track: 1 });
  layer.paint(documentOf(cues, { region_backgrounds: [first, second] }));
  const [one, two] = regionNodes(layer);
  layer.paint(documentOf(cues, { version: 2, region_backgrounds: [second, first] }));
  assert.deepEqual(regionNodes(layer), [two, one]);
});

test("a cue without a region never moves a background of a region named null", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Caption")], { region_backgrounds: [regionBackground({ region: "null" })] }));
  layer.setControlsTop(420);
  assert.equal(regionNodes(layer)[0].style.getPropertyValue("transform"), "");
});

test("a region background follows its cue when the controls or the offset preference move it", () => {
  const { layer } = makeLayer();
  const document = (preferences = noPreferences) => documentOf([
    cue("1", "Caption", { region: "r" }),
  ], { preferences, region_backgrounds: [regionBackground()] });
  layer.paint(document());
  const [node] = regionNodes(layer);
  assert.equal(node.style.getPropertyValue("transform"), "translate(0px, 0px)");
  const resting = rectOf(cueNodes(layer)[0]);
  layer.setControlsTop(420);
  assert.equal(node.style.getPropertyValue("transform"), `translate(0px, ${420 - resting.height - resting.y}px)`);
  layer.setControlsTop(null);
  layer.paint(document({ ...noPreferences, position_offset_percent: -20 }));
  const moved = rectOf(cueNodes(layer)[0]);
  assert.equal(node.style.getPropertyValue("transform"), `translate(0px, ${moved.y - resting.y}px)`);
  assert.ok(moved.y < resting.y);
});

test("an authored line height scales with the frame height and the size preference", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One\nTwo", { font_size_basis_height: 100, line_height: 8 })]));
  const [first, second] = cueNodes(layer)[0].children;
  assert.equal(first.style.getPropertyValue("line-height"), "calc(var(--lux-caption-frame-height, 0px) * 0.08)");
  assert.equal(second.style.getPropertyValue("line-height"), first.style.getPropertyValue("line-height"));
  layer.paint(documentOf([cue("1", "One", { font_size_basis_height: 100, line_height: 8 })], {
    preferences: { ...noPreferences, font_size_scale: 2 },
  }));
  assert.equal(
    cueNodes(layer)[0].children[0].style.getPropertyValue("line-height"),
    "calc(var(--lux-caption-frame-height, 0px) * 0.16)",
  );
});

test("an empty row takes the authored line height as its minimum", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One\n\nTwo", { font_size_basis_height: 100, line_height: 8 })]));
  const rows = cueNodes(layer)[0].children;
  const pitch = "calc(var(--lux-caption-frame-height, 0px) * 0.08)";
  assert.equal(rows[1].style.getPropertyValue("min-height"), pitch);
  assert.equal(rows[1].style.getPropertyValue("line-height"), pitch);
});

test("a line height without a size basis or a positive value leaves the line height alone", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("1", "One", { font_size_basis_height: 0, line_height: 8 }),
    cue("2", "Two", { font_size_basis_height: 100, line_height: 0 }),
    cue("3", "Three"),
  ]));
  for (const node of cueNodes(layer)) {
    assert.equal(node.children[0].style.getPropertyValue("line-height"), "");
  }
});

test("a fade-in starts when the cue appears and not when it repaints", () => {
  const { layer } = makeLayer();
  const faded = cue("1", "Hello", { fade_in_us: 500_000 });
  layer.paint(documentOf([faded]));
  const node = cueNodes(layer)[0];
  assert.equal(node.animations.length, 1);
  assert.equal(node.animations[0].options.duration, 500);
  layer.paint(documentOf([faded], { version: 2 }));
  assert.equal(cueNodes(layer)[0], node);
  assert.equal(node.animations.length, 1);
});

test("an unchanged cue keeps its element and a removed cue loses it", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "One"), cue("2", "Two")]));
  const [one, two] = cueNodes(layer);
  layer.paint(documentOf([cue("1", "One")], { version: 2 }));
  assert.equal(cueNodes(layer).length, 1);
  assert.equal(cueNodes(layer)[0], one);
  assert.equal(two.parent, null);
});

test("cues of different tracks that share an identifier are both painted", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "First", { track: 0 }), cue("1", "Second", { track: 1 })]));
  assert.deepEqual(cueNodes(layer).map(textOf), ["First", "Second"]);
  layer.paint(documentOf([cue("1", "Second", { track: 1 })], { version: 2 }));
  assert.deepEqual(cueNodes(layer).map(textOf), ["Second"]);
});

test("a row without text keeps the height of a line", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "", { runs: [run("Top"), run("\n"), run("\n"), run("Bottom")] })]));
  const rows = cueNodes(layer)[0].children.filter((row) => row.tag === "div");
  assert.equal(rows.length, 3);
  assert.equal(rows[1].style.getPropertyValue("min-height"), "1.3em");
  assert.equal(rows[0].style.getPropertyValue("min-height"), "");
});

test("a read that throws leaves the frame loop running and is retried", () => {
  let failures = 1;
  const base = fakeSource([1]);
  const source = {
    calls: base.calls,
    take: () => base.take(),
    read() {
      if (failures > 0) {
        failures -= 1;
        throw new Error("no memory");
      }
      return base.read();
    },
  };
  const clock = frames();
  const { layer } = makeLayer({ layer: { source, requestFrame: clock.request, cancelFrame: clock.cancel } });
  layer.setShowing(true);
  assert.throws(() => clock.run(), /no memory/);
  assert.equal(clock.queue.length, 1);
  assert.equal(cueNodes(layer).length, 0);
  clock.run();
  assert.equal(cueNodes(layer).length, 1);
});

test("a roll-up keeps the elements of the rows that did not change", () => {
  const { layer } = makeLayer();
  const rows = (id, first, second) => cue(id, "", { runs: [run(`${first}\n${second}`)] });
  layer.paint(documentOf([rows("3", "HI", "YO")]));
  const before = cueNodes(layer)[0].children.map((line) => line);
  layer.paint(documentOf([rows("5", "YO", "OK")], { version: 2 }));
  const nodes = cueNodes(layer);
  assert.equal(nodes.length, 1);
  assert.equal(nodes[0].children.length, 2);
  assert.equal(nodes[0].children[0], before[1]);
  assert.notEqual(nodes[0].children[1], before[0]);
  assert.equal(textOf(nodes[0].children[1]), "OK");
});

test("a cue whose text changes under the same id updates in place", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Before")]));
  const node = cueNodes(layer)[0];
  layer.paint(documentOf([cue("1", "After")], { version: 2 }));
  assert.equal(cueNodes(layer)[0], node);
  assert.equal(textOf(node), "After");
});

function fakeSource(versions) {
  const calls = { take: 0, read: 0 };
  let index = 0;
  return {
    calls,
    advance() {
      index += 1;
    },
    take() {
      calls.take += 1;
      return { changed: true, version: versions[Math.min(index, versions.length - 1)], showing: 1, cueCount: 1 };
    },
    read() {
      calls.read += 1;
      return documentOf([cue(String(index), `Cue ${index}`)], { version: versions[Math.min(index, versions.length - 1)] });
    },
  };
}

function frames() {
  const queue = [];
  let next = 1;
  return {
    queue,
    request(callback) {
      const token = next;
      next += 1;
      queue.push({ token, callback });
      return token;
    },
    cancel(token) {
      const index = queue.findIndex((item) => item.token === token);
      if (index >= 0) {
        queue.splice(index, 1);
      }
    },
    run() {
      const item = queue.shift();
      item.callback();
    },
  };
}

test("no caption work happens while no text track is showing", () => {
  const source = fakeSource([1]);
  const clock = frames();
  const { layer } = makeLayer({ layer: { source, requestFrame: clock.request, cancelFrame: clock.cancel } });
  assert.equal(clock.queue.length, 0);
  layer.setShowing(false);
  layer.setControlsTop(100);
  layer.relayout();
  assert.equal(clock.queue.length, 0);
  assert.deepEqual(source.calls, { take: 0, read: 0 });
});

test("the version is checked once per frame and the document read only when it changes", () => {
  const source = fakeSource([1, 1, 2]);
  const clock = frames();
  const { layer } = makeLayer({ layer: { source, requestFrame: clock.request, cancelFrame: clock.cancel } });
  layer.setShowing(true);
  assert.equal(clock.queue.length, 1);
  clock.run();
  assert.deepEqual(source.calls, { take: 1, read: 1 });
  assert.equal(cueNodes(layer).length, 1);
  assert.equal(clock.queue.length, 1);
  clock.run();
  assert.deepEqual(source.calls, { take: 2, read: 1 });
  source.advance();
  source.advance();
  clock.run();
  assert.deepEqual(source.calls, { take: 3, read: 2 });
  assert.equal(clock.queue.length, 1);
});

test("hiding the captions stops the loop, clears the layer and repaints on the next show", () => {
  const source = fakeSource([1]);
  const clock = frames();
  const { layer } = makeLayer({ layer: { source, requestFrame: clock.request, cancelFrame: clock.cancel } });
  layer.setShowing(true);
  clock.run();
  assert.equal(cueNodes(layer).length, 1);
  layer.setShowing(false);
  assert.equal(clock.queue.length, 0);
  assert.equal(cueNodes(layer).length, 0);
  const takes = source.calls.take;
  layer.setShowing(true);
  clock.run();
  assert.equal(source.calls.take, takes + 1);
  assert.equal(cueNodes(layer).length, 1);
});

test("disposing the layer cancels the frame and removes the safe rectangle", () => {
  const source = fakeSource([1]);
  const clock = frames();
  const { layer, container } = makeLayer({ layer: { source, requestFrame: clock.request, cancelFrame: clock.cancel } });
  layer.setShowing(true);
  layer.dispose();
  assert.equal(clock.queue.length, 0);
  assert.equal(container.children.length, 0);
  layer.paint(documentOf([cue("1", "Late")]));
  assert.equal(container.children.length, 0);
});

test("every golden document paints one element per cue inside the safe rectangle at three viewport sizes", () => {
  const names = readdirSync(goldenDirectory).filter((name) => name.endsWith(".json"));
  assert.ok(names.length >= 9);
  for (const name of names) {
    const document = JSON.parse(readFileSync(new URL(name, goldenDirectory), "utf8"));
    for (const size of [{ width: 320, height: 180 }, { width: 1280, height: 720 }, { width: 1920, height: 1080 }]) {
      const { layer } = makeLayer({ size });
      layer.paint(document);
      const nodes = [...cueNodes(layer)];
      assert.equal(nodes.length, document.cues.length, name);
      nodes.forEach((node, index) => {
        const cueDocument = document.cues[index];
        const rect = rectOf(node);
        assert.ok(rect.x >= -1 && rect.x + rect.width <= size.width + 1, `${name} x`);
        assert.ok(rect.y >= -1 && rect.y + rect.height <= size.height + 1, `${name} y`);
        const placement = cueDocument.box.horizontal;
        const inRegionFlow = (document.region_flows ?? []).some((flow) =>
          flow.track === cueDocument.track && flow.region === cueDocument.region);
        if (!inRegionFlow && placement.unit === "percent" && placement.from === "start" && cueDocument.placement === "flow" &&
            cueDocument.writing_mode === "horizontal") {
          const shift = { start: 0, centre: 0.5, end: 1 }[placement.anchor];
          const expected = Math.min(
            Math.max(size.width * placement.offset / 100 - rect.width * shift, 0),
            Math.max(0, size.width - rect.width));
          assert.ok(Math.abs(rect.x - expected) <= 1, `${name} horizontal placement`);
        }
      });
    }
  }
});

function regionFlow(overrides = {}) {
  return { track: 0, region: "r", x: 20, y: 50, width: 40, height: 20, scroll: false, ...overrides };
}

test("cues of a flowing region fill its width and stack from the bottom in order", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([
    cue("1", "First", { region: "r" }),
    cue("2", "Second", { region: "r" }),
  ], { region_flows: [regionFlow()] }));
  const [first, second] = cueNodes(layer);
  assert.equal(first.style.getPropertyValue("width"), "40%");
  assert.equal(first.style.getPropertyValue("max-width"), "");
  assert.equal(rectOf(first).x, 200);
  assert.equal(rectOf(second).x, 200);
  assert.equal(rectOf(second).y + 20, 350);
  assert.equal(rectOf(first).y + 20, rectOf(second).y);
});

test("a flowing region clips cues that overflow it", () => {
  const { layer } = makeLayer();
  const cues = ["1", "2", "3"].map((id) => cue(id, `Line ${id}`, { region: "r", start_us: Number(id) }));
  layer.paint(documentOf(cues, { region_flows: [regionFlow({ height: 8 })] }));
  const [oldest, , newest] = cueNodes(layer);
  assert.equal(newest.style.getPropertyValue("clip-path"), "inset(0px 0px 0px 0px)");
  assert.equal(rectOf(oldest).y, 230);
  assert.equal(oldest.style.getPropertyValue("clip-path"), "inset(20px 0px 0px 0px)");
});

test("only a scrolling region animates the movement of its cues", () => {
  const scrolling = makeLayer();
  const document = (flow) => documentOf([cue("1", "One", { region: "r" })], { region_flows: [flow] });
  scrolling.layer.paint(document(regionFlow({ scroll: true })));
  const [animated] = cueNodes(scrolling.layer);
  assert.equal(animated.style.getPropertyValue("transition"), "top 0.433s linear, clip-path 0.433s linear");
  const still = makeLayer();
  still.layer.paint(document(regionFlow()));
  assert.equal(cueNodes(still.layer)[0].style.getPropertyValue("transition"), "");
});

test("a cue whose region has no flow keeps its own placement", () => {
  const { layer } = makeLayer();
  layer.paint(documentOf([cue("1", "Plain", { region: "r" })], { region_flows: [regionFlow({ region: "other" })] }));
  const [node] = cueNodes(layer);
  assert.equal(node.style.getPropertyValue("width"), "max-content");
  assert.equal(node.style.getPropertyValue("clip-path"), "");
});

test("the layer holds no literal colours", () => {
  const source = readFileSync(new URL("./caption_layer.mjs", import.meta.url), "utf8");
  assert.ok(!/#[0-9a-fA-F]{3,8}\b/.test(source.replace(/"#"/g, "")));
  const tokens = readFileSync(new URL("../antumbra/generated/design-tokens.css", import.meta.url), "utf8");
  for (const name of new Set([...source.matchAll(/var\((--lux-[a-z0-9_-]+)\)/g)].map((match) => match[1]))) {
    assert.ok(tokens.includes(`${name}:`), `${name} is not a generated token`);
  }
});
