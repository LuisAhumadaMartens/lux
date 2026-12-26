import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

import { interpolateShape, shapeOf, valueAt } from "../../../web/theme_motion.mjs";
import { drawings } from "./theme-animation-drawings.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER ?? "chromium";

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const scripts = resolve(repositoryRoot, "tools/site/scripts");
const webRoot = resolve(repositoryRoot, "web");
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const media = resolve(repositoryRoot, browserName === "chromium"
  ? "test/fixtures/decode/av1_main.mp4"
  : "test/umbra/demux/fixtures/progressive_faststart.mp4");
const vectors = JSON.parse(await readFile(resolve(repositoryRoot, "test/fixtures/theme_animation_vectors.json"), "utf8"));
const skipEngine = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";
const types = new Map([[".mjs", "text/javascript"], [".css", "text/css"], [".svg", "image/svg+xml"], [".wasm", "application/wasm"]]);
const contentSecurityPolicy = "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; img-src 'self'; "
  + "connect-src 'self'; media-src 'self' blob:";

const stylesheet = `.icon, .box { width: 96px; height: 96px; margin: 24px; }
.icon svg { display: block; width: 100%; height: 100%; }
lux-player { display: block; width: 800px; height: 450px; }
#stage { display: flex; flex-wrap: wrap; width: 900px; }
canvas { position: fixed; inset: 0; width: 960px; height: 540px; z-index: -1; }`;

let browser;
let server;
let origin;

before(async () => {
  server = createServer(async (request, response) => {
    const path = decodeURIComponent(new URL(request.url, "http://localhost").pathname);
    const send = (type, body) => response.writeHead(200, {
      "content-type": type, "content-security-policy": contentSecurityPolicy,
    }).end(body);
    if (path === "/") {
      send("text/html", "<!doctype html><html lang=\"en\"><head><title>animation</title>"
        + "<link rel=\"stylesheet\" href=\"/page.css\"></head><body><div id=\"stage\"></div></body></html>");
      return;
    }
    if (path === "/player") {
      send("text/html", "<!doctype html><html lang=\"en\"><head><title>player</title>"
        + "<link rel=\"icon\" href=\"/web/generated/icons/play.svg\">"
        + "<link rel=\"stylesheet\" href=\"/page.css\"></head><body><lux-player controls></lux-player></body></html>");
      return;
    }
    if (path === "/media.mp4") {
      send("video/mp4", await readFile(media));
      return;
    }
    if (path === "/page.css") {
      send("text/css", stylesheet);
      return;
    }
    const [root, name] = [["/web/", webRoot], ["/engine/", bindingsDirectory], ["/", scripts]]
      .filter(([prefix]) => path.startsWith(prefix))
      .map(([prefix, directory]) => [directory, path.slice(prefix.length)])[0];
    const file = resolve(root, name);
    if (file.startsWith(root + sep)) {
      try {
        send(types.get(extname(file)) ?? "application/octet-stream", await readFile(file));
        return;
      } catch {
        response.writeHead(404).end();
        return;
      }
    }
    response.writeHead(404).end();
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright[browserName].launch();
});

after(async () => {
  try {
    await browser?.close();
  } finally {
    server?.close();
  }
});

async function withStage(layout, body) {
  const context = await browser.newContext({ viewport: { width: 1000, height: 700 } });
  try {
    const tab = await context.newPage();
    const problems = [];
    tab.on("pageerror", (error) => problems.push(String(error)));
    await tab.addInitScript(() => {
      globalThis.violations = [];
      document.addEventListener("securitypolicyviolation", (event) => {
        globalThis.violations.push(`${event.violatedDirective} ${event.blockedURI}`);
      });
    });
    await tab.goto(origin);
    await tab.evaluate(async (wanted) => {
      globalThis.harness = await import("/theme-animation-harness.mjs");
      globalThis.harness.reset(wanted);
    }, layout);
    await body(tab);
    assert.deepEqual(await tab.evaluate(() => globalThis.violations), []);
    assert.deepEqual(problems, []);
  } finally {
    await context.close();
  }
}

const play = (tab, slot, definition, options) => tab.evaluate(
  ([name, resolved, extra]) => globalThis.harness.play(name, resolved, extra), [slot, definition, options]);
const seek = (tab, time) => tab.evaluate((at) => globalThis.harness.seek(at), time);

const linear = { kind: "linear" };
const curve = { kind: "curve", curve: [0.2, 0, 0, 1] };
const spring = { kind: "samples", samples: [0, 0.35, 0.8, 1.12, 1.18, 1.08, 0.98, 0.96, 1] };

function frames(values, easing = linear) {
  return values.map((value, index) => ({ offset: index / (values.length - 1), value, easing }));
}

function track(property, keyframes, extra = {}) {
  return { target: "item0", property, origin: [0.5, 0.5], stop: 0, stagger_ms: 0, keyframes, ...extra };
}

function definition(tracks, extra = {}) {
  return { loop: false, alternate: false, duration_ms: 1000, delay_ms: 0, tracks, ...extra };
}

const colour = (red, green, blue) => ({ space: "srgb", red, green, blue, alpha: 1 });
const times = [0, 130, 250, 500, 620, 750, 999];

function numbers(text) {
  return (text.match(/-?\d*\.?\d+(?:e-?\d+)?/g) ?? []).map(Number);
}

function close(actual, expected, tolerance, message) {
  assert.equal(actual.length, expected.length, `${message}: ${actual} and ${expected}`);
  actual.forEach((value, index) => assert.ok(Math.abs(value - expected[index]) <= tolerance,
    `${message}: ${actual} and ${expected}`));
}

for (const [name, easing] of [["linear", linear], ["a Bézier curve", curve], ["a sampled spring", spring]]) {
  test(`samples opacity along ${name} as the resolved form does`, async () => {
    const opacity = track("opacity", frames([0.1, 0.9], easing));
    await withStage({ item0: "box" }, async (tab) => {
      await play(tab, "playPause", definition([opacity]));
      for (const time of times) {
        await seek(tab, time);
        const shown = await tab.evaluate(() => Number(getComputedStyle(document.querySelector("#item0")).opacity));
        const expected = Math.min(Math.max(valueAt(opacity, time / 1000), 0), 1);
        close([shown], [expected], 0.01, `opacity at ${time}`);
      }
    });
  });
}

test("moves, turns and scales what is drawn about the track's origin", async () => {
  const move = track("translate", frames([[0.5, -0.25], [0, 0]], curve), { target: "item0" });
  const turn = track("rotate", frames([90, 0]), { target: "item1", origin: [0, 0] });
  const grow = track("scale", frames([[2, 0.5], [1, 1]], spring), { target: "item2", origin: [0.5, 1] });
  await withStage({ item0: "box", item1: "box", item2: "box" }, async (tab) => {
    const rest = await tab.evaluate(() => [...document.querySelectorAll(".box")].map((node) => {
      const { left, top } = node.getBoundingClientRect();
      return [left, top];
    }));
    await play(tab, "playPause", definition([move, turn, grow]));
    for (const time of times) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => [...document.querySelectorAll(".box")].map((node) => {
        const { left, top, width, height } = node.getBoundingClientRect();
        return [left, top, width, height];
      }));
      const position = time / 1000;
      const [x, y] = valueAt(move, position);
      close(shown[0], [rest[0][0] + x * 96, rest[0][1] + y * 96, 96, 96], 0.6, `translate at ${time}`);
      const angle = valueAt(turn, position) * Math.PI / 180;
      const extent = 96 * (Math.cos(angle) + Math.sin(angle));
      close(shown[1], [rest[1][0] - 96 * Math.sin(angle), rest[1][1], extent, extent], 0.6, `rotate at ${time}`);
      const [sx, sy] = valueAt(grow, position);
      close(shown[2], [rest[2][0] + 48 * (1 - sx), rest[2][1] + 96 * (1 - sy), 96 * sx, 96 * sy], 0.6, `scale at ${time}`);
    }
  });
});

test("combines the transforms of one target in translate, rotate and scale order", async () => {
  const tracks = [
    track("scale", frames([[2, 2], [2, 2]])),
    track("translate", frames([[1, 0], [1, 0]])),
  ];
  await withStage({ item0: "box" }, async (tab) => {
    const rest = await tab.evaluate(() => document.querySelector("#item0").getBoundingClientRect().left);
    await play(tab, "playPause", definition(tracks));
    await seek(tab, 500);
    const shown = await tab.evaluate(() => {
      const { left, width } = document.querySelector("#item0").getBoundingClientRect();
      return [left, width];
    });
    close(shown, [rest - 48 + 96, 192], 0.6, "combined");
  });
});

test("morphs a path between the outlines the resolved form names", async () => {
  const morph = track("path", frames(["play", "pause"], curve), { target: "icon" });
  const from = shapeOf(drawings.play.nodes[1].commands);
  const to = shapeOf(drawings.pause.nodes[1].commands);
  await withStage({ icon: "pause" }, async (tab) => {
    await play(tab, "playPause", definition([morph]));
    for (const time of times) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => {
        const path = document.querySelector("#icon path");
        const styled = getComputedStyle(path).d;
        return styled === undefined || styled === "none" ? path.getAttribute("d") : styled;
      });
      const amount = valueAt(track("opacity", frames([0, 1], curve)), time / 1000);
      close(numbers(shown), interpolateShape(from, to, amount).numbers, 0.05, `path at ${time}`);
    }
    await seek(tab, 1000);
    const rest = await tab.evaluate(() => {
      const path = document.querySelector("#icon path");
      return path.getAttribute("d");
    });
    close(numbers(rest), [8, 6, 20, 6, 20, 18, 8, 18], 0.05, "the drawn icon is left as it was");
  });
});

test("plays a reversible transition backwards and mirrors a seek", async () => {
  const fade = track("opacity", frames([0.2, 1], curve));
  const move = track("translate", frames([[0.5, 0], [0, 0]]), { target: "item1" });
  await withStage({ item0: "box", item1: "box" }, async (tab) => {
    await play(tab, "playPause", definition([fade]), { direction: "backwards" });
    await seek(tab, 250);
    const shown = await tab.evaluate(() => Number(getComputedStyle(document.querySelector("#item0")).opacity));
    close([shown], [valueAt(fade, 0.75)], 0.01, "backwards");
    const rest = await tab.evaluate(() => document.querySelector("#item1").getBoundingClientRect().left);
    await play(tab, "seek", definition([move]), { mirrored: true });
    await seek(tab, 0);
    const mirrored = await tab.evaluate(() => document.querySelector("#item1").getBoundingClientRect().left);
    close([mirrored], [rest - 48], 0.6, "mirrored");
  });
});

test("draws from and to as the slot's icons in forward order when it plays backwards", async () => {
  const morph = track("path", frames(["from", "to"]), { target: "icon" });
  const play0 = shapeOf(drawings.play.nodes[1].commands);
  const pause0 = shapeOf(drawings.pause.nodes[1].commands);
  await withStage({ icon: "play" }, async (tab) => {
    await play(tab, "playPause", definition([morph]), { direction: "backwards", from: "pause", to: "play" });
    for (const time of [0, 999]) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => {
        const path = document.querySelector("#icon path");
        const styled = getComputedStyle(path).d;
        return styled === undefined || styled === "none" ? path.getAttribute("d") : styled;
      });
      close(numbers(shown), interpolateShape(play0, pause0, 1 - time / 1000).numbers, 0.05, `path at ${time}`);
    }
  });
});

test("takes each pivot from the target as it rests", async () => {
  const move = track("translate", frames([[1, 0], [0, 0]]), { target: "item0" });
  const grow = track("scale", frames([[0.5, 0.5], [1, 1]]), { target: "item0" });
  await withStage({ item0: "box" }, async (tab) => {
    const box = () => tab.evaluate(() => {
      const bounds = document.querySelector("#item0").getBoundingClientRect();
      return [bounds.left + bounds.width / 2, bounds.top + bounds.height / 2];
    });
    const [x, y] = await box();
    await play(tab, "controls.show", definition([move, grow]));
    await seek(tab, 0);
    close(await box(), [x + 96, y], 0.6, "centre");
  });
});

test("stops a hide animation when the controls come back", async () => {
  const fade = track("opacity", frames([1, 0]), { target: "held" });
  await withStage({ held: "box" }, async (tab) => {
    await play(tab, "controls.hide", definition([fade]));
    await seek(tab, 500);
    const count = () => tab.evaluate(() => document.getAnimations().length);
    await tab.evaluate(async () => globalThis.harness.chrome(false));
    assert.ok(await count() > 0);
    await tab.evaluate(async () => globalThis.harness.chrome(true));
    assert.equal(await count(), 0);
  });
});

test("waits out the delay and staggers several targets on their first keyframe", async () => {
  const items = track("opacity", frames([0, 1]), { target: "items", stagger_ms: 100 });
  await withStage({ item0: "box", item1: "box", item2: "box" }, async (tab) => {
    await play(tab, "controls.show", definition([items], { delay_ms: 200 }));
    await seek(tab, 700);
    const shown = await tab.evaluate(() => [...document.querySelectorAll(".box")]
      .map((node) => Number(getComputedStyle(node).opacity)));
    close(shown, [0.5, 0.4, 0.3], 0.01, "stagger");
    await seek(tab, 100);
    const waiting = await tab.evaluate(() => [...document.querySelectorAll(".box")]
      .map((node) => Number(getComputedStyle(node).opacity)));
    close(waiting, [0, 0, 0], 0.01, "delay");
  });
});

test("keeps hidden controls on screen until their hide animation ends", async () => {
  const fade = track("opacity", frames([1, 0]), { target: "held" });
  await withStage({ held: "box" }, async (tab) => {
    await tab.evaluate(() => {
      const node = document.querySelector("#held");
      node.style.visibility = "hidden";
      node.style.opacity = "0";
    });
    const shown = () => tab.evaluate(() => {
      const style = getComputedStyle(document.querySelector("#held"));
      return [style.visibility, Number(style.opacity)];
    });
    await play(tab, "controls.hide", definition([fade]));
    await seek(tab, 500);
    assert.deepEqual(await shown(), ["visible", 0.5]);
    await tab.evaluate(async () => {
      for (const animation of document.getAnimations()) {
        animation.finish();
      }
      await new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(resolveFrame)));
    });
    assert.deepEqual(await shown(), ["hidden", 0]);
  });
});

test("draws a stroke with trim and dash offset", async () => {
  const trim = track("trim", frames([[0, 0.25], [0.5, 1]], curve), { target: "icon.arc" });
  const offset = track("dash_offset", frames([8, 0]), { target: "icon.box" });
  await withStage({ icon: "line" }, async (tab) => {
    await play(tab, "playPause", definition([trim, offset]));
    for (const time of times) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => {
        const [arc, box] = document.querySelectorAll("#icon path");
        return [getComputedStyle(arc).strokeDasharray, getComputedStyle(arc).strokeDashoffset,
          getComputedStyle(box).strokeDashoffset];
      });
      const [start, end] = valueAt(trim, time / 1000);
      close([numbers(shown[0])[0], numbers(shown[1])[0]], [(end - start) * 20, -start * 20], 0.1, `trim at ${time}`);
      close([numbers(shown[2])[0]], [valueAt(offset, time / 1000)], 0.05, `dash offset at ${time}`);
    }
  });
});

test("interpolates fill, stroke and gradient stops", async () => {
  const fill = track("fill", frames([colour(1, 0, 0), colour(0, 0, 1)]), { target: "icon.box" });
  const stroke = track("stroke", frames([colour(0, 1, 0), colour(1, 1, 1)]), { target: "icon.arc" });
  const stopColour = track("stop_color", frames([colour(0, 0, 0), colour(1, 1, 0)]), { target: "icon", stop: 1 });
  const stopOffset = track("stop_offset", frames([1, 0.2], curve), { target: "icon", stop: 1 });
  await withStage({ icon: "line" }, async (tab) => {
    await play(tab, "playPause", definition([fill, stroke, stopColour, stopOffset]));
    for (const time of times) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => {
        const [arc, box] = document.querySelectorAll("#icon path");
        const stop = document.querySelectorAll("#icon stop")[1];
        return [getComputedStyle(box).fill, getComputedStyle(arc).stroke, getComputedStyle(stop).stopColor,
          stop.getAttribute("offset")];
      });
      const position = time / 1000;
      for (const [index, source] of [[0, fill], [1, stroke], [2, stopColour]]) {
        const expected = valueAt(source, position);
        close(numbers(shown[index]).slice(0, 3), [expected.red, expected.green, expected.blue].map((channel) => channel * 255),
          2, `${source.property} at ${time}`);
      }
      close([Number(shown[3])], [valueAt(stopOffset, position)], 0.01, `stop offset at ${time}`);
    }
  });
});

test("clips a target with a decoration outline that morphs, then removes the clip", async () => {
  const clip = track("clip", frames(["clip_small", "clip_large"], curve), { target: "icon" });
  const from = shapeOf(drawings.clip_small.nodes[1].commands);
  const to = shapeOf(drawings.clip_large.nodes[1].commands);
  await withStage({ icon: "line" }, async (tab) => {
    await play(tab, "playPause", definition([clip]));
    for (const time of times) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => {
        const path = document.querySelector("#icon clipPath path");
        const styled = getComputedStyle(path).d;
        return styled === undefined || styled === "none" ? path.getAttribute("d") : styled;
      });
      const amount = valueAt(track("opacity", frames([0, 1], curve)), time / 1000);
      close(numbers(shown), interpolateShape(from, to, amount).numbers, 0.05, `clip at ${time}`);
    }
    await tab.evaluate(async () => {
      for (const animation of document.getAnimations()) {
        animation.finish();
      }
      await new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(resolveFrame)));
    });
    assert.equal(await tab.evaluate(() => document.querySelectorAll("#icon clipPath").length), 0);
  });
});

test("repeats a loop, alternating when the form says so", async () => {
  const spin = track("opacity", frames([0.2, 1]), { target: "icon" });
  await withStage({ icon: "play" }, async (tab) => {
    await play(tab, "loading", definition([spin], { loop: true, alternate: true }), { loop: true });
    for (const [time, position] of [[250, 0.25], [1250, 0.75], [2500, 0.5]]) {
      await seek(tab, time);
      const shown = await tab.evaluate(() => Number(getComputedStyle(document.querySelector("#icon svg")).opacity));
      close([shown], [valueAt(spin, position)], 0.01, `loop at ${time}`);
    }
  });
});

test("rolls back a partial loop and retries when starting it fails", async () => {
  const opacity = track("opacity", frames([0, 1]), { target: "items" });
  const loop = definition([opacity], { loop: true });
  await withStage({ item1: "box", item2: "box" }, async (tab) => {
    const result = await tab.evaluate((motion) => {
      const { animator, play: start } = globalThis.harness;
      const second = document.querySelector("#item2");
      second.animate = () => { throw new Error("animation setup failed"); };
      let message;
      try {
        start("loading", motion, { loop: true });
      } catch (error) {
        message = error.message;
      }
      const failed = { running: animator.running, effects: document.getAnimations().length };
      delete second.animate;
      start("loading", motion, { loop: true });
      return { message, failed, running: animator.running, effects: document.getAnimations().length };
    }, loop);
    assert.deepEqual(result, {
      message: "animation setup failed",
      failed: { running: [], effects: 0 },
      running: ["loading"],
      effects: 2,
    });
  });
});

test("animates twelve icons over a 1080p picture without missing frames", async () => {
  const layout = Object.fromEntries(Array.from({ length: 12 }, (_, index) => [`item${index}`, "line"]));
  const tracks = [
    track("rotate", frames([0, 360]), { target: "items" }),
    track("fill", frames([colour(1, 0, 0), colour(0, 0, 1), colour(1, 0, 0)]), { target: "items" }),
  ];
  const morph = track("path", frames(["play", "pause", "play"], curve), { target: "icon" });
  await withStage({ ...layout, icon: "play" }, async (tab) => {
    const measure = () => tab.evaluate(async () => {
      const canvas = document.createElement("canvas");
      canvas.width = 1920;
      canvas.height = 1080;
      document.body.append(canvas);
      const paint = canvas.getContext("2d");
      const intervals = [];
      let previous = null;
      await new Promise((resolveRun) => {
        const step = (time) => {
          paint.fillStyle = intervals.length % 2 === 0 ? "#203040" : "#405060";
          paint.fillRect(0, 0, canvas.width, canvas.height);
          if (previous !== null) {
            intervals.push(time - previous);
          }
          previous = time;
          if (intervals.length < 90) {
            requestAnimationFrame(step);
          } else {
            resolveRun();
          }
        };
        requestAnimationFrame(step);
      });
      canvas.remove();
      intervals.sort((first, second) => first - second);
      return intervals[Math.floor(intervals.length / 2)];
    });
    const idle = await measure();
    await play(tab, "loading", definition(tracks, { loop: true, duration_ms: 1200 }), { loop: true });
    await play(tab, "playPause", definition([morph], { duration_ms: 2000 }));
    const median = await measure();
    console.log(`${browserName}: median frame interval ${median.toFixed(2)} ms, ${idle.toFixed(2)} ms without icons`);
    assert.ok(median < Math.max(idle, 1000 / 60) + 2, `median frame interval ${median} ms, ${idle} ms without icons`);
  });
});

test("keeps the script morph to a fraction of a millisecond a frame", async () => {
  const morph = track("path", frames(["play", "pause"], curve), { target: "icon" });
  await withStage({ icon: "pause" }, async (tab) => {
    await play(tab, "playPause", definition([morph], { duration_ms: 2000 }));
    const cost = await tab.evaluate(async () => {
      await new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(resolveFrame)));
      const callback = globalThis.harness.timings.scripted.at(-1);
      if (callback === undefined) {
        return null;
      }
      for (const animation of document.getAnimations()) {
        animation.pause();
        animation.currentTime = 700;
      }
      const scheduled = window.requestAnimationFrame;
      window.requestAnimationFrame = () => 0;
      const rounds = 2000;
      const start = performance.now();
      for (let round = 0; round < rounds; round += 1) {
        callback(0);
      }
      const elapsed = performance.now() - start;
      window.requestAnimationFrame = scheduled;
      return elapsed / rounds;
    });
    const scripted = await tab.evaluate(() => !CSS.supports("d", "path(\"M0 0\")"));
    assert.equal(cost !== null, scripted);
    if (cost !== null) {
      console.log(`${browserName}: script morph ${cost.toFixed(4)} ms a frame`);
      assert.ok(cost < 0.5, `script morph ${cost} ms a frame`);
    }
  });
});

async function withEdgePlayer(options, body) {
  const context = await browser.newContext({ colorScheme: "dark", viewport: { width: 1000, height: 700 }, ...options });
  try {
    const tab = await context.newPage();
    const problems = [];
    tab.on("pageerror", (error) => problems.push(String(error)));
    await tab.addInitScript(() => {
      globalThis.violations = [];
      document.addEventListener("securitypolicyviolation", (event) => {
        globalThis.violations.push(`${event.violatedDirective} ${event.blockedURI}`);
      });
    });
    await tab.goto(`${origin}/player`);
    await tab.evaluate(async () => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { LuxPlayer } = await import("/web/lux.mjs");
      const { default: create } = await import("/engine/lux_web_bindings.mjs");
      const module = await create();
      const element = document.querySelector("lux-player");
      defineLuxPlayer();
      const errors = [];
      element.addEventListener("uierror", (event) => errors.push(String(event.detail.error)));
      const player = LuxPlayer.create(module, { video: element.videoElement });
      player.setSetting("ui.theme.id", "cat.lux.theme.edge");
      element.player = player;
      globalThis.fixture = { element, player, errors };
    });
    await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector('.region[data-region="edge"]') !== null);
    await body(tab);
    assert.deepEqual(await tab.evaluate(() => globalThis.fixture.errors), []);
    assert.deepEqual(await tab.evaluate(() => globalThis.violations), []);
    assert.deepEqual(problems, []);
  } finally {
    await context.close();
  }
}

function showControlsAgain(tab) {
  return tab.evaluate(async () => {
    const { element } = globalThis.fixture;
    const shadow = element.shadowRoot;
    const nextFrame = () => new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(resolveFrame)));
    const measure = () => {
      const button = shadow.querySelector('button[data-control="play_pause"]');
      const icon = button.querySelector(".icon");
      return { button: button.getBoundingClientRect().toJSON(), icon: icon.getBoundingClientRect().toJSON() };
    };
    const rest = measure();
    element.ui.dispatch("HIDE_CONTROLS");
    await nextFrame();
    element.ui.dispatch("SHOW_CONTROLS");
    await nextFrame();
    const running = shadow.getAnimations();
    for (const animation of running) {
      animation.pause();
      animation.currentTime = 0;
    }
    const region = shadow.querySelector('.region[data-region="bottom"]');
    const start = {
      ...measure(), count: running.length, opacity: Number(getComputedStyle(region).opacity),
      backdrops: region.querySelectorAll(".region-backdrop").length,
    };
    for (const animation of running.filter((found) => found.effect.getComputedTiming().iterations !== Infinity)) {
      animation.finish();
    }
    await nextFrame();
    return {
      rest, start,
      end: {
        ...measure(), opacity: Number(getComputedStyle(region).opacity),
        backdrops: region.querySelectorAll(".region-backdrop").length, background: region.style.backgroundColor,
      },
    };
  });
}

test("keeps the glass surface on the animated backdrop after a redraw", async () => {
  await withStage({}, async (tab) => {
    const drawn = await tab.evaluate(async () => {
      const { GlassSurfaces } = await import("/web/glass_surface.mjs");
      const { ThemeStage } = await import("/web/theme_stage.mjs");
      const region = document.createElement("div");
      document.querySelector("#stage").append(region);
      let highContrast = false;
      const glass = new GlassSurfaces({
        video: document.createElement("video"),
        setting: () => undefined,
        highContrast: () => highContrast,
      }, { supports: () => true, matchMedia: null });
      const entry = {
        node: region,
        recipe: { blur: { amount: 1, unit: "px" }, functions: [], layers: [] },
        fallback: "black",
      };
      glass.show([entry]);
      const original = region.querySelector(".glass");
      const stage = new ThemeStage({ document, region: () => region });
      const [target] = stage.targets("controls.show", {}, "region.bottom", {
        tracks: [{ target: "region.bottom", property: "translate" }],
      });
      const [backdrop] = target.drawn;
      const moved = original.parentElement === backdrop;
      highContrast = true;
      glass.refresh();
      const fellBack = backdrop.querySelector(".glass") === null;
      highContrast = false;
      glass.refresh();
      const replacement = backdrop.querySelector(".glass");
      target.restore();
      const restored = replacement !== null && replacement.parentElement === region;
      glass.show([]);
      return { moved, fellBack, restored };
    });
    assert.deepEqual(drawn, { moved: true, fellBack: true, restored: true });
  });
});

test("plays the Edge theme's controls animation without moving any hit target", { skip: skipEngine }, async () => {
  await withEdgePlayer({}, async (tab) => {
    const { rest, start, end } = await showControlsAgain(tab);
    assert.ok(start.count > 0);
    assert.equal(start.opacity, 0);
    assert.deepEqual(start.button, rest.button);
    close([start.icon.width], [rest.icon.width * 0.8], 0.5, "icon at the first keyframe");
    assert.equal(end.opacity, 1);
    assert.equal(end.backdrops, 0);
    assert.deepEqual(end.icon, rest.icon);
  });
});

test("plays only the reduced variant under reduced motion", { skip: skipEngine }, async () => {
  await withEdgePlayer({ reducedMotion: "reduce" }, async (tab) => {
    const { rest, start } = await showControlsAgain(tab);
    assert.equal(start.opacity, 0);
    assert.deepEqual(start.icon, rest.icon);
  });
});

for (const end of ["the animation ends", "the theme changes"]) {
  test(`removes the Edge theme's seek feedback when ${end}`, { skip: skipEngine }, async () => {
    await checkSeekFeedback(end === "the theme changes");
  });
}

async function checkSeekFeedback(switchTheme) {
  await withEdgePlayer({}, async (tab) => {
    const shown = await tab.evaluate(async (switchTheme) => {
      const { element, player } = globalThis.fixture;
      const shadow = element.shadowRoot;
      const nextFrame = () => new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(resolveFrame)));
      element.src = new URL("/media.mp4", location.href).href;
      const ready = () => element.ui.section("seek_bar").duration_known && element.ui.section("modes").phase !== "loading";
      for (let frame = 0; frame < 600 && !ready(); frame += 1) {
        await nextFrame();
      }
      element.ui.dispatch("SHOW_CONTROLS");
      await nextFrame();
      for (const animation of shadow.getAnimations().filter((found) => found.effect.getComputedTiming().iterations !== Infinity)) {
        animation.finish();
      }
      await nextFrame();
      element.ui.dispatch("SEEK_STEPS", { argument: -1 });
      await nextFrame();
      const feedback = shadow.querySelector(".seek-feedback");
      const during = {
        side: feedback?.dataset.side, pictures: feedback?.querySelectorAll("svg").length,
        clips: feedback?.querySelectorAll("clipPath").length,
      };
      for (const animation of shadow.getAnimations().filter((found) => found.effect.getComputedTiming().iterations !== Infinity)) {
        if (switchTheme) {
          animation.pause();
          animation.currentTime = 0;
        } else {
          animation.finish();
        }
      }
      if (switchTheme) {
        player.setSetting("ui.theme.id", "cat.lux.theme.classic");
      }
      await nextFrame();
      return { during, after: shadow.querySelectorAll(".seek-feedback").length };
    }, switchTheme);
    assert.deepEqual(shown, { during: { side: "back", pictures: 2, clips: 1 }, after: 0 });
  });
}

test("centres the error icon even when its animation is skipped", { skip: skipEngine }, async () => {
  await withEdgePlayer({ reducedMotion: "reduce" }, async (tab) => {
    const shown = await tab.evaluate(async () => {
      const { element } = globalThis.fixture;
      const shadow = element.shadowRoot;
      element.src = new URL("/missing.mp4", location.href).href;
      for (let frame = 0; frame < 600 && shadow.querySelector(".error-icon svg") === null; frame += 1) {
        await new Promise((resolveFrame) => requestAnimationFrame(resolveFrame));
      }
      const during = shadow.querySelectorAll(".error-icon svg").length;
      const panel = shadow.querySelector(".error");
      const iconBox = panel.querySelector(".error-icon")?.getBoundingClientRect();
      const panelBox = panel.getBoundingClientRect();
      const iconOffset = iconBox === undefined ? null
        : iconBox.x + iconBox.width / 2 - (panelBox.x + panelBox.width / 2);
      element.removeAttribute("src");
      element.ui.dispatch("SHOW_CONTROLS");
      for (let frame = 0; frame < 30; frame += 1) {
        await new Promise((resolveFrame) => requestAnimationFrame(resolveFrame));
      }
      return { during, iconOffset, hidden: panel.hidden, after: shadow.querySelectorAll(".error-icon").length };
    });
    assert.equal(shown.during, 1);
    assert.ok(shown.iconOffset !== null && Math.abs(shown.iconOffset) < 1,
      `error icon is offset by ${shown.iconOffset}px`);
    assert.equal(shown.after, shown.hidden ? 0 : 1);
  });
});

test("animates the volume icon when the player is muted", { skip: skipEngine }, async () => {
  await withEdgePlayer({}, async (tab) => {
    const animated = await tab.evaluate(async () => {
      const { element } = globalThis.fixture;
      const shadow = element.shadowRoot;
      element.ui.dispatch("TOGGLE_MUTE");
      for (let frame = 0; frame < 30; frame += 1) {
        await new Promise((resolveFrame) => requestAnimationFrame(resolveFrame));
        const icon = shadow.querySelector('button[data-control="mute"] .icon svg');
        if (icon !== null && icon.getAnimations().length > 0) {
          return true;
        }
      }
      return false;
    });
    assert.equal(animated, true);
  });
});

const square = (x, y, side) => [[x, y], [x + side, y], [x + side, y + side], [x, y + side]];
const outline = ([first, ...rest]) => [["M", ...first], ...rest.map((point) => ["L", ...point]), ["Z"]];
const outlines = {
  fullscreen_enter: square(2, 2, 8), fullscreen_exit: square(8, 6, 12),
  seek_ripple: square(10, 10, 4), seek_ripple_wide: square(2, 4, 16),
};

function drawing(...nodes) {
  return { view_box: [0, 0, 24, 24], nodes: [{ element: "svg", parent: null, attributes: {} }, ...nodes] };
}

const shape = (points, attributes = {}) => ({
  element: "path", parent: 0, attributes: { id: "body", ...attributes }, commands: outline(points),
});
const line = (attributes) => ({
  element: "path", parent: 0, attributes: { id: "arc", fill: "none", stroke: "#000000", ...attributes },
  commands: [["M", 2, 12], ["L", 22, 12]],
});
const vectorDrawings = {
  ...Object.fromEntries(Object.entries(outlines).map(([name, points]) => [name, drawing(shape(points))])),
  painted: drawing(
    { element: "linearGradient", parent: 0, attributes: { id: "shade" } },
    { element: "stop", parent: 1, attributes: { offset: "0", "stop-color": "#000000" } },
    { element: "stop", parent: 1, attributes: { offset: "1", "stop-color": "#ffffff" } },
    line({}), shape(square(4, 4, 16), { fill: "url(#shade)" })),
  ripple: drawing(line({ "stroke-width": "2" })),
};

const vectorSlots = Object.keys(vectors.animations);
const definitionsOf = (context) => (context === "full" ? vectors.animations : vectors.reduced.animations);

function vectorLayout(slot) {
  return {
    ...Object.fromEntries(Array.from({ length: 31 }, (_, index) => [`item${index}`, "box"])),
    region: "box", "region.bottom": "box", "region.centre": "box", knob: "box", track: "box",
    icon: slot === "fullscreenToggle" ? "fullscreen_exit" : "painted",
    "decoration.seek_ripple": "ripple",
  };
}

async function arrange(tab, slot) {
  await tab.evaluate(([more, layout]) => {
    globalThis.harness.define(more);
    globalThis.harness.reset(layout);
  }, [vectorDrawings, vectorLayout(slot)]);
}

const playAt = (tab, slot, definition, options, time) => tab.evaluate(
  ([name, resolved, extra, at]) => globalThis.harness.playAt(name, resolved, extra, at),
  [slot, definition, options, time]);

const animationCount = (tab) => tab.evaluate(() => document.getAnimations().length);

function appearance(tab) {
  return tab.evaluate(() => [...document.querySelectorAll("#stage *")].map((node) => {
    const style = getComputedStyle(node);
    return [node.localName, style.opacity, style.transform, style.fill, style.stroke, style.strokeDasharray,
      style.strokeDashoffset, style.stopColor, style.clipPath, style.visibility, style.d, node.getAttribute("d"),
      node.getAttribute("offset")].join("|").replace(/lux-icon-\d+-/g, "");
  }));
}

function observe(tab, id) {
  return tab.evaluate((wanted) => {
    const node = document.getElementById(wanted);
    const target = node.querySelector(":scope > svg") ?? node;
    const style = getComputedStyle(target);
    const drawn = (path) => {
      const styled = path === null ? undefined : getComputedStyle(path).d;
      return styled === undefined || styled === "none" ? path?.getAttribute("d") ?? "" : styled;
    };
    const paths = [...target.querySelectorAll("path")].filter((path) => path.closest("clipPath") === null);
    const painted = (property) => paths.map((path) => getComputedStyle(path)[property])
      .find((value) => value !== "none" && !value.startsWith("url(")) ?? "";
    const stop = target.querySelector("stop");
    return {
      opacity: style.opacity,
      transform: style.transform,
      fill: painted("fill"),
      stroke: painted("stroke"),
      path: drawn(paths[0] ?? null),
      clip: drawn(target.querySelector("clipPath path")),
      dashes: paths.length === 0 ? "" : getComputedStyle(paths[0]).strokeDasharray,
      dashOffset: paths.length === 0 ? "" : getComputedStyle(paths[0]).strokeDashoffset,
      length: paths[0]?.getTotalLength() ?? 0,
      stopColor: stop === null ? "" : getComputedStyle(stop).stopColor,
      stopOffset: stop?.getAttribute("offset") ?? "",
    };
  }, id);
}

function matrixOf(transform) {
  return transform === "none" ? [1, 0, 0, 1, 0, 0] : numbers(transform);
}

function anchors(path) {
  const values = numbers(path);
  const points = [[values[0], values[1]]];
  for (let index = 2; index + 5 < values.length; index += 6) {
    points.push([values[index + 4], values[index + 5]]);
  }
  return points.flat();
}

function compareColour(text, expected, tolerance, message) {
  const [red, green, blue, alpha = 1] = numbers(text);
  close([red / 255, green / 255, blue / 255, alpha], expected, tolerance + 0.5 / 255, message);
}

function compare(sample, seen, sharing, message) {
  const { tolerance } = vectors;
  const expected = sample.numbers;
  switch (sample.property) {
    case "opacity":
      close([Number(seen.opacity)], [expected[0]], tolerance, message);
      break;
    case "translate": {
      const [, , , , x, y] = matrixOf(seen.transform);
      close([x / 96, y / 96], expected, tolerance, message);
      break;
    }
    case "rotate": {
      const [a, b] = matrixOf(seen.transform);
      const turned = Math.atan2(b, a) * 180 / Math.PI;
      close([((turned - expected[0]) % 360 + 540) % 360 - 180], [0], tolerance, message);
      break;
    }
    case "scale": {
      const [a, , , d] = matrixOf(seen.transform);
      close([a, d], expected, tolerance, message);
      break;
    }
    case "trim": {
      const [drawn] = numbers(seen.dashes);
      const start = (sharing - numbers(seen.dashOffset)[0]) / seen.length;
      close([start, start + drawn / seen.length], expected, tolerance, message);
      break;
    }
    case "dash_offset":
      close([numbers(seen.dashOffset)[0] + sharing * seen.length], [expected[0]], tolerance, message);
      break;
    case "fill":
    case "stroke":
      compareColour(seen[sample.property], sample.colour, tolerance, message);
      break;
    case "stop_color":
      compareColour(seen.stopColor, sample.colour, tolerance, message);
      break;
    case "stop_offset":
      close([Number(seen.stopOffset)], [expected[0]], tolerance, message);
      break;
    case "path":
    case "clip": {
      const from = outlines[sample.from].flat();
      const to = outlines[sample.to].flat();
      close(anchors(seen[sample.property]), from.map((value, index) => value + (to[index] - value) * sample.mix),
        24 * tolerance, message);
      break;
    }
    default:
      assert.fail(`${message}: no reader for ${sample.property}`);
  }
}

function sharedDash(sample) {
  const other = { trim: "dash_offset", dash_offset: "trim" }[sample.property];
  return vectors.samples.find((found) => found.context === sample.context && found.slot === sample.slot
    && found.property === other && found.elapsed_ms === sample.elapsed_ms)?.numbers[0] ?? 0;
}

for (const slot of vectorSlots) {
  test(`plays ${slot} to the shared reference values`, async () => {
    const samples = vectors.samples.filter((sample) => sample.slot === slot);
    assert.ok(samples.length > 0);
    await withStage({}, async (tab) => {
      for (const sample of samples) {
        const definition = definitionsOf(sample.context)[slot];
        const track = definition.tracks[sample.track];
        assert.equal(track.property, sample.property);
        const id = track.target === "items" ? `item${sample.index}` : track.target;
        const end = definition.delay_ms + Math.min(track.stagger_ms * sample.index, 400) + definition.duration_ms;
        const time = definition.loop ? sample.elapsed_ms : Math.min(sample.elapsed_ms, end - 0.01);
        await arrange(tab, slot);
        await playAt(tab, slot, definition,
          { loop: definition.loop, direction: sample.backwards ? "backwards" : "forwards" }, time);
        compare(sample, await observe(tab, id), sharedDash(sample),
          `${sample.context} ${slot} ${sample.property} item ${sample.index} at ${sample.elapsed_ms} ms`);
      }
    });
  });
}

test("covers every slot with a reduced variant or the end state", async () => {
  await withStage({}, async (tab) => {
    for (const slot of vectorSlots) {
      const { loop } = vectors.animations[slot];
      const reduced = vectors.reduced.animations[slot];
      await arrange(tab, slot);
      const rest = await appearance(tab);
      await playAt(tab, slot, reduced, { loop }, (reduced?.duration_ms ?? 0) / 2);
      if (reduced === undefined) {
        assert.equal(await animationCount(tab), 0, slot);
        assert.deepEqual(await appearance(tab), rest, slot);
        continue;
      }
      assert.ok(await animationCount(tab) > 0, slot);
      assert.notDeepEqual(await appearance(tab), rest, slot);
      if (!loop) {
        await tab.evaluate(() => globalThis.harness.finish());
        assert.deepEqual(await appearance(tab), rest, slot);
      }
    }
  });
});

test("ends every slot where a skipped animation leaves it", async () => {
  await withStage({}, async (tab) => {
    for (const slot of vectorSlots) {
      const definition = vectors.animations[slot];
      const { loop, duration_ms: duration, delay_ms: delay } = definition;
      await arrange(tab, slot);
      const rest = await appearance(tab);
      if (!loop) {
        await playAt(tab, slot, definition, { atEnd: true }, 0);
        assert.equal(await animationCount(tab), 0, `${slot} skipped`);
        assert.deepEqual(await appearance(tab), rest, `${slot} skipped`);
      }
      await arrange(tab, slot);
      await playAt(tab, slot, definition, { loop }, delay + duration / 2);
      assert.notDeepEqual(await appearance(tab), rest, `${slot} playing`);
      if (!loop) {
        await tab.evaluate(() => globalThis.harness.finish());
        assert.equal(await animationCount(tab), 0, `${slot} finished`);
        assert.deepEqual(await appearance(tab), rest, `${slot} finished`);
      }
    }
  });
});

test("jumps every slot to the end state when it gives way", async () => {
  await withStage({}, async (tab) => {
    for (const slot of vectorSlots) {
      const definition = vectors.animations[slot];
      const { loop, duration_ms: duration, delay_ms: delay } = definition;
      await arrange(tab, slot);
      const rest = await appearance(tab);
      await playAt(tab, slot, definition, { loop }, delay + duration / 2);
      assert.ok(await animationCount(tab) > 0, slot);
      await tab.evaluate(([name, resolved]) => globalThis.harness.giveWay(name, resolved), [slot, definition]);
      assert.equal(await animationCount(tab), 0, slot);
      assert.deepEqual(await appearance(tab), rest, slot);
    }
  });
});
