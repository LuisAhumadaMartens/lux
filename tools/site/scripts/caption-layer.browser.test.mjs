import assert from "node:assert/strict";
import { readFile, readdir } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}

const repositoryRoot = fileURLToPath(new URL("../../../", import.meta.url));
const goldenDirectory = resolve(repositoryRoot, "test/umbra/player_ui/caption_golden");
const types = new Map([[".mjs", "text/javascript"], [".css", "text/css"]]);
const viewports = [
  { width: 320, height: 180 },
  { width: 1280, height: 720 },
  { width: 1920, height: 1080 },
];

let browser;
let server;
let origin;

before(async () => {
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    const files = new Map([
      ["/caption_layer.mjs", resolve(repositoryRoot, "web/caption_layer.mjs")],
      ["/tokens.css", resolve(repositoryRoot, "antumbra/generated/design-tokens.css")],
    ]);
    const file = files.get(path);
    if (file !== undefined) {
      response.writeHead(200, { "content-type": types.get(extname(file)) }).end(await readFile(file));
      return;
    }
    response.writeHead(200, { "content-type": "text/html" }).end(
      "<!doctype html><html lang=\"en\"><head><title>captions</title>" +
      "<link rel=\"stylesheet\" href=\"/tokens.css\">" +
      "<style>html,body{margin:0}#stage{position:relative;overflow:hidden}</style></head>" +
      "<body><div id=\"stage\"></div></body></html>");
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

async function goldens() {
  const names = (await readdir(goldenDirectory)).filter((name) => name.endsWith(".json")).sort();
  const documents = new Map();
  for (const name of names) {
    documents.set(name.replace(/\.json$/, ""), JSON.parse(await readFile(resolve(goldenDirectory, name), "utf8")));
  }
  return documents;
}

async function openStage(viewport) {
  const page = await browser.newPage({ viewport });
  const errors = [];
  page.on("pageerror", (error) => errors.push(error.message));
  await page.goto(origin);
  await page.evaluate(async (size) => {
    const stage = document.getElementById("stage");
    stage.style.width = `${size.width}px`;
    stage.style.height = `${size.height}px`;
    const { CaptionLayer } = await import("/caption_layer.mjs");
    globalThis.stage = stage;
    globalThis.layer = new CaptionLayer(stage);
  }, viewport);
  return { page, errors };
}

function boxes(page) {
  return page.evaluate(() => [...document.querySelectorAll("[data-caption-cue]")].map((node) => {
    const stage = globalThis.stage.getBoundingClientRect();
    const rect = node.getBoundingClientRect();
    return {
      id: node.getAttribute("data-caption-cue"),
      x: rect.left - stage.left,
      y: rect.top - stage.top,
      width: rect.width,
      height: rect.height,
    };
  }));
}

test("percent placements land within one CSS pixel of the document at three viewport sizes", async () => {
  const documents = await goldens();
  for (const viewport of viewports) {
    const { page, errors } = await openStage(viewport);
    try {
      for (const [name, document] of documents) {
        await page.evaluate((value) => globalThis.layer.paint(value), document);
        const painted = await boxes(page);
        assert.equal(painted.length, document.cues.length, name);
        painted.forEach((box, index) => {
          const cue = document.cues[index];
          const horizontal = cue.box.horizontal;
          if (cue.writing_mode === "horizontal" && horizontal.unit === "percent" && horizontal.from === "start") {
            const shift = { start: 0, centre: 0.5, end: 1 }[horizontal.anchor];
            const wanted = viewport.width * horizontal.offset / 100 - box.width * shift;
            const expected = Math.min(Math.max(wanted, 0), Math.max(0, viewport.width - box.width));
            assert.ok(Math.abs(box.x - expected) <= 1, `${name} ${viewport.width}: ${box.x} vs ${expected}`);
          }
          const vertical = cue.box.vertical;
          if (cue.writing_mode === "horizontal" && vertical.unit === "percent" && vertical.from === "start" &&
              cue.placement === "flow") {
            const shift = { start: 0, centre: 0.5, end: 1 }[vertical.anchor];
            const wanted = viewport.height * vertical.offset / 100 - box.height * shift;
            const expected = Math.min(Math.max(wanted, 0), Math.max(0, viewport.height - box.height));
            if (painted.length === 1) {
              assert.ok(Math.abs(box.y - expected) <= 1, `${name} ${viewport.height}: ${box.y} vs ${expected}`);
            }
          }
          assert.ok(box.x >= -1 && box.x + box.width <= viewport.width + 1, `${name} inside horizontally`);
          assert.ok(box.y >= -1 && box.y + box.height <= viewport.height + 1, `${name} inside vertically`);
        });
      }
      assert.deepEqual(errors, []);
    } finally {
      await page.close();
    }
  }
});

test("snapped lines keep the bottom line on the bottom edge and wrap inside the size", async () => {
  const documents = await goldens();
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    await page.evaluate((value) => globalThis.layer.paint(value), documents.get("webvtt_default"));
    const [box] = await boxes(page);
    assert.ok(Math.abs(box.y + box.height - 360) <= 1);
    const long = structuredClone(documents.get("webvtt_percent_line"));
    long.cues[0].runs[0].text = "A long caption that must wrap inside the sixty per cent box of the picture. ".repeat(3);
    await page.evaluate((value) => globalThis.layer.paint(value), long);
    const [wrapped] = await boxes(page);
    assert.ok(wrapped.width <= 640 * 0.6 + 1, `${wrapped.width}`);
    assert.ok(wrapped.height > box.height);
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});

test("a roll-up scroll keeps the element of the row that stays", async () => {
  const documents = await goldens();
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    await page.evaluate((value) => globalThis.layer.paint(value), documents.get("cea608_roll_up_two_rows"));
    await page.evaluate(() => {
      const lines = document.querySelector("[data-caption-cue]").children;
      globalThis.keptRow = lines[1];
    });
    await page.evaluate((value) => globalThis.layer.paint(value), documents.get("cea608_roll_up_scrolled"));
    const kept = await page.evaluate(() => {
      const lines = document.querySelector("[data-caption-cue]").children;
      return { same: lines[0] === globalThis.keptRow, text: lines[0].textContent };
    });
    assert.equal(kept.same, true);
    assert.equal(kept.text, "YO");
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});

test("a text size preference overrides the size of every cue and leaves the colours", async () => {
  const documents = await goldens();
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    const author = documents.get("webvtt_styled_runs");
    await page.evaluate((value) => globalThis.layer.paint(value), author);
    const measure = () => page.evaluate(() => {
      const span = document.querySelector("[data-caption-cue] span");
      const style = getComputedStyle(span);
      return { size: Number.parseFloat(style.fontSize), color: style.color, background: style.backgroundColor };
    });
    const before = await measure();
    const preferred = structuredClone(author);
    preferred.preferences.font_size_scale = 2;
    await page.evaluate((value) => globalThis.layer.paint(value), preferred);
    const after = await measure();
    assert.ok(Math.abs(after.size - before.size * 2) <= 0.5, `${before.size} -> ${after.size}`);
    assert.equal(after.color, before.color);
    assert.equal(after.background, before.background);
    const coloured = structuredClone(author);
    coloured.preferences.background_color = "#102030";
    coloured.preferences.background_opacity = 1;
    await page.evaluate((value) => globalThis.layer.paint(value), coloured);
    const background = await measure();
    assert.equal(background.background, "rgb(16, 32, 48)");
    assert.equal(background.size, before.size);
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});

test("captions move above the controls while they show and return when they hide", async () => {
  const documents = await goldens();
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    await page.evaluate((value) => globalThis.layer.paint(value), documents.get("webvtt_default"));
    const [resting] = await boxes(page);
    assert.ok(Math.abs(resting.y + resting.height - 360) <= 1);
    await page.evaluate(() => globalThis.layer.setControlsTop(300));
    const [raised] = await boxes(page);
    assert.ok(raised.y + raised.height <= 300 + 1, `${raised.y + raised.height}`);
    await page.evaluate(() => globalThis.layer.setControlsTop(null));
    const [returned] = await boxes(page);
    assert.ok(Math.abs(returned.y - resting.y) <= 1);
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});

test("resizing the container lays the captions out again", async () => {
  const documents = await goldens();
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    await page.evaluate((value) => globalThis.layer.paint(value), documents.get("webvtt_default"));
    await page.evaluate(() => {
      globalThis.stage.style.height = "200px";
    });
    await page.waitForFunction(() => {
      const node = document.querySelector("[data-caption-cue]");
      return Math.abs(node.getBoundingClientRect().bottom - globalThis.stage.getBoundingClientRect().bottom) <= 1;
    });
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});

test("the layer asks for no frame and reads nothing while no text track is showing", async () => {
  const { page, errors } = await openStage({ width: 640, height: 360 });
  try {
    const counts = await page.evaluate(async () => {
      const { CaptionLayer } = await import("/caption_layer.mjs");
      const calls = { take: 0, read: 0, frames: 0 };
      const original = globalThis.requestAnimationFrame;
      globalThis.requestAnimationFrame = (callback) => {
        calls.frames += 1;
        return original(callback);
      };
      const host = document.createElement("div");
      document.body.append(host);
      const source = {
        take: () => {
          calls.take += 1;
          return { changed: true, version: 1, showing: 0, cueCount: 0 };
        },
        read: () => {
          calls.read += 1;
          return {
            version: 1, showing: 0, safe_area: { inset_percent: 0 }, avoid_controls: true,
            preferences: {}, cues: [], bitmap_cues: [],
          };
        },
      };
      const layer = new CaptionLayer(host, { source });
      await new Promise((resolveFrame) => original(() => original(resolveFrame)));
      const idle = { ...calls };
      layer.setShowing(true);
      await new Promise((resolveFrame) => original(() => original(resolveFrame)));
      const active = { ...calls };
      layer.setShowing(false);
      await new Promise((resolveFrame) => original(() => original(resolveFrame)));
      const stopped = { ...calls };
      await new Promise((resolveFrame) => original(() => original(resolveFrame)));
      return { idle, active, stopped, later: { ...calls } };
    });
    assert.deepEqual(counts.idle, { take: 0, read: 0, frames: 0 });
    assert.ok(counts.active.take >= 1 && counts.active.read === 1);
    assert.deepEqual(counts.later, counts.stopped);
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
});
