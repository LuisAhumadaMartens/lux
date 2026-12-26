import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { encodeClip, frameRateShortfalls, playWithFill } from "./ambient-fill-cadence.mjs";
import { decodePng } from "./png-pixels.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}

const repositoryRoot = fileURLToPath(new URL("../../../", import.meta.url));
const modules = new Set(["/ambient_fill.mjs", "/canvas_presenter.mjs"]);
const fillColour = [0, 0, 255];
const stylesheet = `html,body{margin:0;background:#fff}
#stage{position:relative;width:320px;height:180px;background:rgb(0,0,255)}
#surface{position:absolute;inset:0}
#surface>video,#picture{position:absolute;inset:0;width:100%;height:100%;object-fit:contain}`;
const markup = "<!doctype html><html lang=\"en\"><head><title>ambient</title>" +
  "<link rel=\"stylesheet\" href=\"/page.css\"></head><body><div id=\"stage\"><div id=\"surface\">" +
  "<video muted playsinline hidden></video><canvas id=\"picture\"></canvas></div></div></body></html>";

let browser;
let server;
let origin;
let clip;

before(async () => {
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    if (modules.has(path)) {
      response.writeHead(200, { "content-type": "text/javascript" })
        .end(await readFile(resolve(repositoryRoot, `web${path}`)));
      return;
    }
    if (path === "/page.css") {
      response.writeHead(200, { "content-type": "text/css" }).end(stylesheet);
      return;
    }
    if (path === "/clip.webm" && clip !== undefined) {
      response.writeHead(200, { "content-type": "video/webm", "content-length": clip.length }).end(clip);
      return;
    }
    response.writeHead(200, { "content-type": "text/html", "content-security-policy": "default-src 'self'" })
      .end(markup);
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright[browserName].launch({ headless: true });
});

after(async () => {
  await browser?.close();
  await new Promise((resolveClose) => server.close(resolveClose));
});

async function withPage(body, viewport = { width: 320, height: 180 }) {
  const page = await browser.newPage({ viewport });
  const errors = [];
  page.on("pageerror", (error) => errors.push(error.message));
  try {
    await page.goto(origin);
    await body(page);
    assert.deepEqual(errors, []);
    assert.deepEqual(await page.evaluate(() => globalThis.violations ?? []), []);
  } finally {
    await page.close();
  }
}

async function start(page, { output, filter = "", filters }) {
  return page.evaluate(async ({ output, filter, filters }) => {
    globalThis.violations = [];
    document.addEventListener("securitypolicyviolation", (event) => globalThis.violations.push(event.violatedDirective));
    const { AmbientFill } = await import("/ambient_fill.mjs");
    const { CanvasPresenter } = await import("/canvas_presenter.mjs");
    const source = document.createElement("canvas");
    source.width = output === "video" ? 640 : 160;
    source.height = output === "video" ? 480 : 120;
    const paint = source.getContext("2d");
    const stripes = () => {
      paint.fillStyle = "rgb(255,0,0)";
      paint.fillRect(0, 0, source.width, source.height / 2);
      paint.fillStyle = "rgb(0,255,0)";
      paint.fillRect(0, source.height / 2, source.width, source.height / 2);
      if (output === "video") {
        paint.fillStyle = "black";
        paint.fillRect(0, 0, source.width, 60);
        paint.fillRect(0, source.height - 60, source.width, 60);
      }
    };
    stripes();
    const surface = document.getElementById("surface");
    const video = surface.querySelector("video");
    const picture = document.getElementById("picture");
    let playing = false;
    const ambient = new AmbientFill({
      surface, video, picture,
      setting: (key) => (key === "ui.video.fill.filter" ? filter : undefined),
      filters: () => filters,
      playing: () => playing,
      droppedFrames: () => 0,
      fit: () => "contain",
    }, { PressureObserver: undefined });
    let draw;
    if (output === "canvas") {
      video.hidden = true;
      const presenter = new CanvasPresenter({
        canvas: picture,
        frameRegistry: { get: () => source },
        onTick() {},
        onRestored() {},
        devicePixelRatio: () => 1,
      });
      if (!presenter.start()) return "no canvas";
      presenter.setFill(0x0000ffff);
      draw = () => presenter.draw(1, 4, 3);
    } else {
      if (typeof source.captureStream !== "function") return "no capture";
      picture.hidden = true;
      video.hidden = false;
      video.srcObject = source.captureStream(30);
      playing = true;
      setInterval(stripes, 30);
      video.play().catch(() => {});
      draw = () => true;
    }
    ambient.setRequested(true);
    draw();
    globalThis.fixture = { ambient, video, draw };
    return "ready";
  }, { output, filter, filters }).then(async (result) => {
    if (result === "ready" && output === "video") {
      await page.waitForFunction(() => globalThis.fixture.video.readyState >= 2);
    }
    return result;
  });
}

async function pixels(page, points) {
  await page.evaluate(() => globalThis.fixture.draw());
  const reported = await page.evaluate(() => globalThis.violations.length);
  const image = decodePng(await page.screenshot({ scale: "css", caret: "initial" }));
  await page.evaluate((length) => { globalThis.violations.length = length; }, reported);
  return points.map(([x, y]) => image.pixel(x, y));
}

async function eventually(page, points, check) {
  const deadline = Date.now() + 10_000;
  for (;;) {
    const samples = await pixels(page, points);
    try {
      check(samples);
      return;
    } catch (error) {
      if (Date.now() > deadline) throw error;
    }
    await page.waitForTimeout(50);
  }
}

function near(actual, expected, tolerance, label) {
  expected.forEach((value, channel) => {
    assert.ok(Math.abs(actual[channel] - value) <= tolerance,
      `${label} channel ${channel}: ${actual} against ${expected}`);
  });
}

const sides = [[8, 30], [312, 30], [8, 150], [312, 150]];

async function assertFill(page, label) {
  await eventually(page, sides, (samples) => {
    samples.forEach((pixel, index) => near(pixel, fillColour, 8, `${label} ${sides[index]}`));
  });
}

async function assertCopy(page, label) {
  await eventually(page, sides, ([topLeft, topRight, bottomLeft, bottomRight]) => {
    near(topLeft, [255, 0, 0], 24, `${label} top left`);
    near(topRight, [255, 0, 0], 24, `${label} top right`);
    near(bottomLeft, [0, 255, 0], 24, `${label} bottom left`);
    near(bottomRight, [0, 255, 0], 24, `${label} bottom right`);
  });
}

for (const output of ["canvas", "video"]) {
  test(`the letterbox of the ${output} output shows a copy of the picture under default-src 'self'`, async (context) => {
    await withPage(async (page) => {
      const started = await start(page, { output });
      if (started === "no capture") {
        context.skip("this browser cannot capture a canvas stream");
        return;
      }
      assert.equal(started, "ready");
      await assertCopy(page, output);
      if (output === "video") {
        const [top, bottom] = await pixels(page, [[8, 5], [312, 175]]);
        near(top, [255, 0, 0], 24, "cropped top band");
        near(bottom, [0, 255, 0], 24, "cropped bottom band");
      }
      const [picture] = await pixels(page, [[160, 40]]);
      near(picture, [255, 0, 0], 24, "picture");
      const size = await page.evaluate(() => {
        const { canvas } = globalThis.fixture.ambient;
        return [canvas.width, canvas.height];
      });
      assert.ok(size[0] <= 256 && size[1] <= 256 && size[0] > 0, `${size}`);
    });
  });
}

test("protected media and accessibility preferences show the fill colour, then a fresh copy", async () => {
  await withPage(async (page) => {
    assert.equal(await start(page, { output: "canvas" }), "ready");
    await assertCopy(page, "clear");
    await page.emulateMedia({ reducedMotion: "reduce" });
    await assertFill(page, "reduced motion");
    await page.emulateMedia({ reducedMotion: "no-preference", contrast: "more" });
    await assertFill(page, "more contrast");
    await page.emulateMedia({ contrast: "no-preference" });
    await assertCopy(page, "restored");
    await page.evaluate(() => globalThis.fixture.video.dispatchEvent(new Event("encrypted")));
    await assertFill(page, "protected");
    await page.evaluate(() => globalThis.fixture.video.dispatchEvent(new Event("emptied")));
    await assertCopy(page, "next load");
  });
});

test("a theme blur stack softens the copy", async () => {
  const middle = [[8, 80], [8, 100]];
  await withPage(async (page) => {
    assert.equal(await start(page, { output: "canvas" }), "ready");
    await eventually(page, middle, ([above, below]) => {
      near(above, [255, 0, 0], 40, "sharp above");
      near(below, [0, 255, 0], 40, "sharp below");
    });
  });
  await withPage(async (page) => {
    const filters = { soft: { operations: [{ op: "blur", radius_percent: 20 }] } };
    assert.equal(await start(page, { output: "canvas", filter: "soft", filters }), "ready");
    await eventually(page, middle, ([above, below]) => {
      for (const [label, pixel] of [["above", above], ["below", below]]) {
        assert.ok(pixel[0] > 40 && pixel[1] > 40 && pixel[2] < 24, `${label} ${pixel}`);
      }
      assert.ok(above[0] > below[0] && above[1] < below[1], `${above} ${below}`);
    });
  });
});

const timed = process.env.LUX_AMBIENT_CADENCE === "1"
  ? {} : { skip: "set LUX_AMBIENT_CADENCE=1 to time playback, with ffmpeg installed and nothing else running" };

test("the ambient fill holds 60 frames per second over 1080p60", timed, async (context) => {
  clip = await encodeClip({ width: 1920, height: 1080, rate: 60, seconds: 10 });
  const filters = { soft: { operations: [{ op: "blur", radius_percent: 25 }] } };
  const viewport = { width: 1280, height: 800 };
  let shortfalls = [];
  for (let round = 1; round <= 3; round += 1) {
    const results = {};
    for (const [name, filled] of [["solid", false], ["ambient", true]]) {
      await withPage(async (page) => {
        results[name] = await playWithFill(page, { filled, filter: "soft", filters });
      }, viewport);
      const { animationRate, videoRate, intervalP95Ms, dropped, renderer } = results[name];
      context.diagnostic(`${browserName} on ${renderer}, round ${round} ${name}: ` +
        `${animationRate.toFixed(1)} animation frames/s, ` +
        `${videoRate.toFixed(1)} video frames/s, p95 interval ${intervalP95Ms.toFixed(1)} ms, ${dropped} dropped`);
    }
    shortfalls = frameRateShortfalls(results.solid, results.ambient);
    if (shortfalls.length === 0) return;
  }
  assert.deepEqual(shortfalls, []);
});

async function readFixture(name) {
  return JSON.parse(await readFile(resolve(repositoryRoot, `test/fixtures/${name}`), "utf8"));
}

function themeOperations(stack) {
  return stack.map((operation) => {
    if (operation.color === undefined) return operation;
    const [red, green, blue, alpha] = operation.color.map((channel) => channel / 255);
    return { ...operation, color: { space: "srgb", red, green, blue, alpha } };
  });
}

test("the WebGL colour pass matches every shared filter vector", async () => {
  const { tolerance, cases } = await readFixture("video_filter_vectors.json");
  const vectors = cases.map((vector) => ({ ...vector, stack: themeOperations(vector.stack) }));
  await withPage(async (page) => {
    const results = await page.evaluate(async (list) => {
      const { AmbientRenderer, ambientFilterStack } = await import("/ambient_fill.mjs");
      const canvas = document.createElement("canvas");
      const renderer = new AmbientRenderer(canvas);
      const gl = canvas.getContext("webgl2");
      return list.map(({ stack, input, position: [x, y], size: [width, height] }) => {
        const image = new ImageData(width, height);
        for (let offset = 0; offset < image.data.length; offset += 4) image.data.set(input, offset);
        const { operations } = ambientFilterStack("vector", { vector: { operations: stack } });
        const working = { width, height };
        const crop = { x: 0, y: 0, width: 1, height: 1 };
        if (!renderer.sample(0, image, { working, crop, radius: { x: 0, y: 0 }, operations })) return null;
        if (!renderer.composite({ working, under: null, over: 0, overOpacity: 1 })) return null;
        const pixel = new Uint8Array(4);
        gl.readPixels(x, height - 1 - y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
        return [...pixel];
      });
    }, vectors);
    assert.ok(results.length > 0);
    results.forEach((actual, index) => {
      const { name, expected, stack } = vectors[index];
      assert.ok(actual, name);
      const coverage = stack.length === 0 ? 1 : expected[3] / 255;
      near(actual, expected.map((value, channel) => (channel === 3 ? value : value * coverage)), tolerance, name);
    });
  });
});

test("oversized video frames retain the cover crop and replace transparent pixels", async () => {
  await withPage(async (page) => {
    const samples = await page.evaluate(async () => {
      const { AmbientRenderer, ambientCrop } = await import("/ambient_fill.mjs");
      const source = document.createElement("canvas");
      source.width = 512;
      source.height = 128;
      const paint = source.getContext("2d");
      paint.fillStyle = "blue";
      paint.fillRect(0, 0, 512, 128);
      paint.fillStyle = "red";
      paint.fillRect(192, 0, 128, 64);
      paint.fillStyle = "lime";
      paint.fillRect(192, 64, 128, 64);
      const canvas = document.createElement("canvas");
      const renderer = new AmbientRenderer(canvas);
      const gl = canvas.getContext("webgl2");
      const working = { width: 64, height: 64 };
      const crop = ambientCrop(working, source);
      const draw = (timestamp) => {
        const frame = new VideoFrame(source, { timestamp });
        try {
          if (!renderer.sample(0, frame, { working, crop, radius: { x: 0, y: 0 } })) throw new Error("sample failed");
          if (!renderer.composite({ working, under: null, over: 0, overOpacity: 1 })) throw new Error("composite failed");
          return [[8, 8], [56, 56]].map(([x, y]) => {
            const pixel = new Uint8Array(4);
            gl.readPixels(x, working.height - 1 - y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
            return [...pixel];
          });
        } finally {
          frame.close();
        }
      };
      try {
        const first = draw(0);
        paint.clearRect(192, 0, 128, 64);
        return [first, draw(1)];
      } finally {
        renderer.dispose();
      }
    });
    near(samples[0][0], [255, 0, 0, 255], 6, "top of the cropped frame");
    near(samples[0][1], [0, 255, 0, 255], 6, "bottom of the cropped frame");
    near(samples[1][0], [0, 0, 0, 0], 6, "transparent area of the replacement frame");
    near(samples[1][1], [0, 255, 0, 255], 6, "opaque area of the replacement frame");
  });
});

async function startParity(page, parity, { source, stack }) {
  const { box, picture, fill, solid, halves } = parity;
  const colours = source === "halves" ? halves.rgb : [solid.rgb, solid.rgb];
  const filters = { parity: { operations: themeOperations(stack) }, plain: { operations: [] } };
  await page.evaluate(async ({ box, picture, fill, colours, filters }) => {
    globalThis.violations = [];
    const { AmbientFill } = await import("/ambient_fill.mjs");
    const { CanvasPresenter } = await import("/canvas_presenter.mjs");
    const stage = document.getElementById("stage");
    stage.style.width = `${box[0]}px`;
    stage.style.height = `${box[1]}px`;
    stage.style.background = `rgb(${fill.join(",")})`;
    const source = document.createElement("canvas");
    [source.width, source.height] = picture;
    const paint = source.getContext("2d");
    colours.forEach((colour, side) => {
      paint.fillStyle = `rgb(${colour.join(",")})`;
      paint.fillRect(side * source.width / 2, 0, source.width / 2, source.height);
    });
    const canvas = document.getElementById("picture");
    let filter = "parity";
    const ambient = new AmbientFill({
      surface: document.getElementById("surface"),
      video: Object.assign(document.querySelector("video"), { hidden: true }),
      picture: canvas,
      setting: (key) => (key === "ui.video.fill.filter" ? filter : undefined),
      filters: () => filters,
      playing: () => false,
      droppedFrames: () => 0,
      fit: () => "contain",
    }, { PressureObserver: undefined });
    const presenter = new CanvasPresenter({
      canvas,
      frameRegistry: { get: () => source },
      onTick() {},
      onRestored() {},
      devicePixelRatio: () => 1,
    });
    presenter.start();
    presenter.setFill(((fill[0] << 24) | (fill[1] << 16) | (fill[2] << 8) | 255) >>> 0);
    const draw = () => presenter.draw(1, 8, 3);
    ambient.setRequested(true);
    draw();
    globalThis.fixture = {
      ambient,
      draw,
      restyle: (name) => {
        filter = name;
        ambient.refresh();
      },
    };
  }, { box, picture, fill, colours, filters });
}

function assertPoints(points, tolerance, label) {
  return (samples) => samples.forEach((pixel, index) => {
    const [x, y, ...expected] = points[index];
    near(pixel, expected, tolerance, `${label} at ${x},${y}`);
  });
}

test("the letterbox of every filter operation matches the desktop player", async (context) => {
  const parity = await readFixture("video_filter_parity.json");
  assert.ok(parity.cases.length > 0);
  for (const item of parity.cases) {
    await context.test(item.name, async () => {
      await withPage(async (page) => {
        await startParity(page, parity, item);
        await eventually(page, item.points, assertPoints(item.points, item.tolerance, item.name));
      });
    });
  }
});

test("a new stack filters a paused picture again without a new frame", async () => {
  const parity = await readFixture("video_filter_parity.json");
  const item = parity.cases.find(({ name }) => name === "brightness");
  await withPage(async (page) => {
    await startParity(page, parity, item);
    await eventually(page, item.points, assertPoints(item.points, item.tolerance, "filtered"));
    await page.evaluate(() => globalThis.fixture.restyle("plain"));
    const plain = item.points.map(([x, y]) => [x, y, ...parity.solid.rgb]);
    const deadline = Date.now() + 10_000;
    for (;;) {
      const image = decodePng(await page.screenshot({ scale: "css", caret: "initial" }));
      try {
        assertPoints(plain, item.tolerance, "restyled")(plain.map(([x, y]) => image.pixel(x, y)));
        return;
      } catch (error) {
        if (Date.now() > deadline) throw error;
      }
      await page.waitForTimeout(50);
    }
  });
});

const effectPicture = [200, 100, 50];
const swapped = [50, 100, 200];
const dimmed = [100, 50, 25];
const effectFallback = [{ op: "brightness", amount: 0.5 }];
const effectFilters = {
  glow: { effect: { name: "cat.lux.effect.swap", parameters: { strength: 1 } }, operations: effectFallback },
  veil: { effect: { name: "cat.lux.effect.swap", parameters: { strength: 1, cover: 0.5 } }, operations: effectFallback },
  stray: { effect: { name: "cat.lux.effect.swap", parameters: { strength: 1, hue: 2 } }, operations: effectFallback },
  soft: {
    effect: { name: "cat.lux.effect.swap", parameters: { strength: 1 } },
    operations: [{ op: "blur", radius_percent: 20 }],
  },
  dim: { operations: effectFallback },
};
const swapFragment = `#version 300 es
precision highp float;
uniform sampler2D image;
uniform vec2 extent;
uniform vec4 parameters[4];
in vec2 position;
out vec4 colour;
void main() {
  vec4 pixel = texture(image, position);
  float inside = step(gl_FragCoord.x, extent.x) * step(gl_FragCoord.y, extent.y);
  colour = vec4(pixel.bgr * parameters[0].x * inside, parameters[0].y);
}`;
const swap = {
  name: "cat.lux.effect.swap",
  fragment: swapFragment,
  parameters: [{ name: "strength", value: 0 }, { name: "cover", value: 1 }],
};

async function startEffect(page, { filter = "glow", halves = false } = {}) {
  await page.evaluate(async ({ filter, filters, colour, halves }) => {
    globalThis.violations = [];
    document.addEventListener("securitypolicyviolation", (event) => globalThis.violations.push(event.violatedDirective));
    const { AmbientFill, ambientEffectRegistration } = await import("/ambient_fill.mjs");
    const { CanvasPresenter } = await import("/canvas_presenter.mjs");
    const source = document.createElement("canvas");
    source.width = 160;
    source.height = 120;
    const paint = source.getContext("2d");
    paint.fillStyle = `rgb(${colour.join(",")})`;
    paint.fillRect(0, 0, 160, 120);
    if (halves) {
      paint.fillStyle = "rgb(0,0,0)";
      paint.fillRect(0, 60, 160, 60);
    }
    const canvas = document.getElementById("picture");
    const effects = new Map();
    let selected = filter;
    const ambient = new AmbientFill({
      surface: document.getElementById("surface"),
      video: Object.assign(document.querySelector("video"), { hidden: true }),
      picture: canvas,
      setting: (key) => (key === "ui.video.fill.filter" ? selected : undefined),
      filters: () => filters,
      effects: () => effects,
      playing: () => false,
      droppedFrames: () => 0,
      fit: () => "contain",
    }, { PressureObserver: undefined });
    const presenter = new CanvasPresenter({
      canvas,
      frameRegistry: { get: () => source },
      onTick() {},
      onRestored() {},
      devicePixelRatio: () => 1,
    });
    presenter.start();
    presenter.setFill(0x0000ffff);
    const draw = () => presenter.draw(1, 4, 3);
    ambient.setRequested(true);
    draw();
    globalThis.fixture = {
      ambient,
      draw,
      register: (effect) => {
        const { status, entry } = ambientEffectRegistration(effect);
        if (entry !== null) {
          effects.set(entry.name, entry);
          ambient.refresh();
        }
        return status;
      },
      restyle: (name) => {
        selected = name;
        ambient.refresh();
      },
    };
  }, { filter, filters: effectFilters, colour: effectPicture, halves });
}

function register(page, effect) {
  return page.evaluate((descriptor) => globalThis.fixture.register(descriptor), effect);
}

async function assertSides(page, expected, label) {
  await eventually(page, sides, (samples) => {
    samples.forEach((pixel, index) => near(pixel, expected, 6, `${label} ${sides[index]}`));
  });
}

async function settledSides(page, expected, label) {
  const deadline = Date.now() + 10_000;
  let previous = null;
  for (;;) {
    const samples = await pixels(page, sides);
    try {
      assert.deepEqual(samples, previous);
      samples.forEach((pixel, index) => near(pixel, expected, 6, `${label} ${sides[index]}`));
      return samples;
    } catch (error) {
      if (Date.now() > deadline) throw error;
    }
    previous = samples;
    await page.waitForTimeout(50);
  }
}

test("a registered effect draws in place of its fallback, within the working image", async () => {
  await withPage(async (page) => {
    await startEffect(page);
    assert.equal(await register(page, swap), "registered");
    await assertSides(page, swapped, "effect");
    const [picture] = await pixels(page, [[160, 90]]);
    near(picture, effectPicture, 6, "picture");
    const size = await page.evaluate(() => {
      const { canvas } = globalThis.fixture.ambient;
      return [canvas.width, canvas.height];
    });
    assert.deepEqual(size, [256, 144]);
  });
});

test("a registered effect reads the top of the picture at the start of its vertical coordinates", async () => {
  const orientation = {
    name: swap.name,
    parameters: swap.parameters,
    fragment: `#version 300 es
precision highp float;
uniform sampler2D image;
in vec2 position;
out vec4 colour;
void main() {
  colour = vec4(position.y, texture(image, position).g, 0.0, 1.0);
}`,
  };
  await withPage(async (page) => {
    await startEffect(page, { halves: true });
    assert.equal(await register(page, orientation), "registered");
    await eventually(page, [[8, 2], [8, 177]], ([top, bottom]) => {
      near(top, [4, effectPicture[1], 0], 6, "top of the working image");
      near(bottom, [251, 0, 0], 6, "bottom of the working image");
    });
  });
});

test("a translucent effect result shows the fill colour through it", async () => {
  await withPage(async (page) => {
    await startEffect(page, { filter: "veil" });
    assert.equal(await register(page, swap), "registered");
    await assertSides(page, swapped.map((value, channel) => (value + fillColour[channel]) / 2), "veil");
  });
});

test("an unregistered effect draws the fallback exactly as the built-in stack does", async () => {
  await withPage(async (page) => {
    await startEffect(page);
    const fallback = await settledSides(page, dimmed, "fallback");
    await page.evaluate(() => globalThis.fixture.restyle("dim"));
    const builtIn = await settledSides(page, dimmed, "built-in");
    assert.deepEqual(fallback, builtIn);
  });
});

test("registering an effect filters a paused picture again without a new frame", async () => {
  await withPage(async (page) => {
    await startEffect(page);
    await assertSides(page, dimmed, "before");
    assert.equal(await register(page, swap), "registered");
    const deadline = Date.now() + 10_000;
    for (;;) {
      const reported = await page.evaluate(() => globalThis.violations.length);
      const image = decodePng(await page.screenshot({ scale: "css", caret: "initial" }));
      await page.evaluate((length) => { globalThis.violations.length = length; }, reported);
      try {
        sides.forEach(([x, y]) => near(image.pixel(x, y), swapped, 6, `registered ${x},${y}`));
        return;
      } catch (error) {
        if (Date.now() > deadline) throw error;
      }
      await page.waitForTimeout(50);
    }
  });
});

test("an effect that asks for a second pass, lacks a theme parameter or does not compile draws the fallback", async (context) => {
  const cases = [
    ["a second pass", { ...swap, passes: 2 }, "unsupported_passes", "glow"],
    ["an undeclared theme parameter", swap, "registered", "stray"],
    ["a shader that does not compile", { ...swap, fragment: `${swapFragment}\nvoid broken( {` }, "registered", "glow"],
    ["a shader that declares the parameters as one number",
      { ...swap, fragment: swapFragment.replace("uniform vec4 parameters[4];", "uniform float parameters;")
        .replaceAll("parameters[0].x", "parameters").replace("parameters[0].y", "1.0") }, "registered", "glow"],
  ];
  for (const [name, effect, status, filter] of cases) {
    await context.test(name, async () => {
      await withPage(async (page) => {
        await startEffect(page, { filter });
        assert.equal(await register(page, effect), status);
        await settledSides(page, dimmed, name);
      });
    });
  }
});

test("an effect samples the picture after the leading blur only when it asks for it", async () => {
  const middle = [[8, 80], [8, 100]];
  await withPage(async (page) => {
    await startEffect(page, { filter: "soft", halves: true });
    assert.equal(await register(page, swap), "registered");
    await eventually(page, middle, ([above, below]) => {
      near(above, swapped, 12, "sharp above");
      near(below, [0, 0, 0], 12, "sharp below");
    });
  });
  await withPage(async (page) => {
    await startEffect(page, { filter: "soft", halves: true });
    assert.equal(await register(page, { ...swap, blur: true }), "registered");
    await eventually(page, middle, ([above, below]) => {
      for (const [label, pixel] of [["above", above], ["below", below]]) {
        assert.ok(pixel[2] > 40 && pixel[2] < 160 && pixel[0] < 50, `${label} ${pixel}`);
      }
      assert.ok(above[2] > below[2], `${above} ${below}`);
    });
  });
});
