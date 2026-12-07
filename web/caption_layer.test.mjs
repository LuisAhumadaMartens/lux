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
    font_family: null, font_size: 0, colour: null, ...overrides,
  };
}

function cue(id, text, overrides = {}) {
  return {
    id, start_us: 0, end_us: 5_000_000, region: null, writing_mode: "horizontal", direction: "ltr",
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
        if (placement.unit === "percent" && placement.from === "start" && cueDocument.placement === "flow" &&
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

test("the layer holds no literal colours", () => {
  const source = readFileSync(new URL("./caption_layer.mjs", import.meta.url), "utf8");
  assert.ok(!/#[0-9a-fA-F]{3,8}\b/.test(source.replace(/"#"/g, "")));
  const tokens = readFileSync(new URL("../antumbra/generated/design-tokens.css", import.meta.url), "utf8");
  for (const name of new Set([...source.matchAll(/var\((--lux-[a-z0-9_-]+)\)/g)].map((match) => match[1]))) {
    assert.ok(tokens.includes(`${name}:`), `${name} is not a generated token`);
  }
});
