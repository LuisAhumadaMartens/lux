import assert from "node:assert/strict";
import { readFile, readdir } from "node:fs/promises";
import { createServer } from "node:http";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { extname, join, resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

import { buildDemo, repositoryRoot, themeCatalogue } from "../demo/build.mjs";
import { contextOptions } from "../demo/profiles.mjs";
import { runSmoke } from "../demo/smoke.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}
const withWasm = process.env.LUX_TEST_WASM_BINDINGS === "1";
const withGuideThemes = withWasm && process.env.LUX_TEST_GUIDE_THEMES === "1";
const themes = themeCatalogue();
const presetCount = JSON.parse(await readFile(new URL("../demo/presets.json", import.meta.url), "utf8")).length;

const types = new Map([
  [".html", "text/html"],
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".json", "application/json"],
  [".svg", "image/svg+xml"],
  [".wasm", "application/wasm"],
]);
const fakePlayer = fileURLToPath(new URL("./fake-media-player.mjs", import.meta.url));
const clipFile = fileURLToPath(new URL("../../../test/umbra/demux/fixtures/webm_vp9_opus.webm", import.meta.url));
const captionBody = "WEBVTT\n\n00:00:00.000 --> 00:00:30.000\nSideloaded from the demo page\n";

const fakeMain = `
import { startDemo } from "./demo.mjs";
import { FakeMediaPlayer } from "/fake.mjs";

const stalled = globalThis.location.search.includes("stall");

class DemoPlayer extends FakeMediaPlayer {
  play() {
    if (!stalled) {
      this.currentTime = 1;
    }
    return super.play();
  }

  setSetting(key, value) {
    this.settings[key] = value;
    this.calls.push(["setSetting", key, value]);
  }

  fail(code) {
    this.dispatchEvent(new CustomEvent("error", { detail: { type: "error", error: { code } } }));
  }
}

const presets = await (await fetch("./presets.json")).json();
const themes = await (await fetch("./themes.json")).json();
const player = new DemoPlayer({
  "ui.controls.auto_hide_ms": 3000,
  "ui.controls.seek_step_ms": 5000,
  "ui.controls.volume_step": 0.05,
  "ui.keyboard_shortcuts.enabled": true,
  "ui.spatial_navigation": "auto",
});
globalThis.fixture = { player };
globalThis.demo = await startDemo({
  document,
  location: globalThis.location,
  history: globalThis.history,
  storage: globalThis.localStorage,
  presets,
  themes,
  loadEngine: async () => ({ player, label: "single-threaded" }),
  probeOutputPath: async () => ({ path: "mse", reason: "mse_supports_rendition" }),
});
`;

let browser;
let server;
let origin;
let output;
let mode = "fake";

before(async () => {
  output = mkdtempSync(join(tmpdir(), "lux-demo-browser-"));
  const root = join(output, "demo");
  buildDemo({
    output: root,
    engine: withWasm ? resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web") : null,
  });
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    if (path === "/media/clip.webm") {
      const body = await readFile(clipFile);
      const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
      if (range) {
        const first = Number(range[1]);
        const last = Math.min(range[2] === "" ? body.length - 1 : Number(range[2]), body.length - 1);
        response.writeHead(206, {
          "content-type": "video/webm",
          "accept-ranges": "bytes",
          "content-range": `bytes ${first}-${last}/${body.length}`,
        }).end(body.subarray(first, last + 1));
      } else {
        response.writeHead(200, { "content-type": "video/webm", "accept-ranges": "bytes" }).end(body);
      }
      return;
    }
    if (path === "/media/captions.vtt") {
      response.writeHead(200, { "content-type": "text/vtt" }).end(captionBody);
      return;
    }
    if (path === "/fake.mjs") {
      response.writeHead(200, { "content-type": "text/javascript" }).end(await readFile(fakePlayer));
      return;
    }
    if (path === "/demo/main.mjs" && mode === "fake") {
      response.writeHead(200, { "content-type": "text/javascript" }).end(fakeMain);
      return;
    }
    if (path === "/demo/startup-error/") {
      response.writeHead(200, { "content-type": "text/html" }).end(`
        <script src="/demo/missing-engine.mjs?probe=private" type="module"></script>
        <script src="/demo/disconnected-engine.mjs" type="module"></script>
        <script>throw new Error("Demo startup failed")</script>
      `);
      return;
    }
    if (path === "/demo/disconnected-engine.mjs") {
      request.socket.destroy();
      return;
    }
    const relative = path === "/demo/" ? "/demo/index.html" : path;
    if (relative.startsWith("/demo/") && !relative.includes("..")) {
      try {
        const body = await readFile(join(output, relative));
        response.writeHead(200, { "content-type": types.get(extname(relative)) ?? "application/octet-stream" }).end(body);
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
  browser = await playwright[browserName].launch({ headless: true });
});

after(async () => {
  await browser?.close();
  if (server?.listening) {
    server.closeAllConnections();
    await new Promise((resolveClose) => server.close(resolveClose));
  }
  if (output) {
    rmSync(output, { recursive: true, force: true });
  }
});

async function open(suffix = "", { options = {}, engine = "fake" } = {}) {
  mode = engine;
  const context = await browser.newContext(options);
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", (error) => errors.push(error.message));
  await page.goto(`${origin}/demo/${suffix}`);
  await page.waitForSelector("html[data-demo=ready]");
  return { context, page, errors };
}

async function withDemo(suffix, config, body) {
  const session = await open(suffix, config);
  try {
    await body(session);
    assert.deepEqual(session.errors, []);
  } finally {
    await session.context.close();
  }
}

const calls = (page) => page.evaluate(() => globalThis.fixture.player.calls);
const location = (page) => page.evaluate(() => globalThis.location.href);

const phones = [["an iPhone", "iphone"], ["an Android phone", "android"]];

test("the page lists every preset with its source and terms", async () => {
  await withDemo("", {}, async ({ page }) => {
    const presets = JSON.parse(await readFile(join(output, "demo/presets.json"), "utf8"));
    const buttons = page.locator("#preset-list button[data-preset]");
    assert.equal(await buttons.count(), presets.length);
    for (const preset of presets) {
      const item = page.locator(`#preset-list li:has(button[data-preset="${preset.id}"])`);
      assert.equal(await item.locator("button").innerText(), preset.title);
      assert.equal(await item.locator("details p").textContent(), preset.terms);
      assert.equal(await item.locator("details a").getAttribute("href"), preset.source);
    }
    assert.equal(await page.locator("html").getAttribute("data-engine"), "ready");
    assert.match(await page.locator("#engine-status").innerText(), /ready \(single-threaded\)/);
  });
});

test("choosing a preset loads and plays it and writes a permalink", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator('button[data-preset="big-buck-bunny-dash"]').click();
    const recorded = await calls(page);
    assert.deepEqual(recorded[0], ["src", "https://dash.akamaized.net/akamai/bbb_30fps/bbb_30fps.mpd"]);
    assert.deepEqual(recorded.at(-1), ["play"]);
    assert.equal(await page.locator("#source-input").inputValue(), "https://dash.akamaized.net/akamai/bbb_30fps/bbb_30fps.mpd");
    assert.equal(await page.locator("#source-kind").innerText(), "dash");
    assert.equal(await page.locator('button[data-preset="big-buck-bunny-dash"]').getAttribute("aria-pressed"), "true");
    assert.equal(await page.locator('button[data-preset="flower-progressive"]').getAttribute("aria-pressed"), "false");
    assert.equal(new URL(await location(page)).search, "?preset=big-buck-bunny-dash");
    assert.equal(await page.locator("#permalink").inputValue(), await location(page));
  });
});

test("submitting an address plays it, and bad addresses explain themselves", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator("#source-input").fill("https://media.example/live/master.m3u8?a=1&b=2");
    await page.locator("#source-input").press("Enter");
    const recorded = await calls(page);
    assert.deepEqual(recorded[0], ["src", "https://media.example/live/master.m3u8?a=1&b=2"]);
    assert.equal(await page.locator("#source-kind").innerText(), "hls");
    assert.deepEqual(readSelectionFrom(await location(page)), { preset: null, src: "https://media.example/live/master.m3u8?a=1&b=2" });

    await page.locator("#source-input").fill("ftp://media.example/a.mp4");
    await page.locator("button[type=submit]").click();
    assert.match(await page.locator("#message").innerText(), /Only http and https/);
    assert.equal(await page.locator("#source-input").getAttribute("aria-invalid"), "true");
    assert.equal((await calls(page)).filter(([name]) => name === "src").length, 1);

    await page.locator("#source-input").fill("");
    await page.locator("button[type=submit]").click();
    assert.match(await page.locator("#message").innerText(), /Enter the address/);
  });
});

function readSelectionFrom(href) {
  const parameters = new URL(href).searchParams;
  return { preset: parameters.get("preset"), src: parameters.get("src") };
}

const subtitleCalls = (page) => calls(page).then((recorded) => recorded.filter(([name]) => name === "addTextTrackFromUrl"));
const trackState = (page) => page.evaluate(() => globalThis.fixture.player.tracks.map((track) => ({ mode: track.mode, disposed: track.disposed })));

test("a subtitle address is sideloaded as a showing track after the stream and kept in the permalink", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator("#source-input").fill("https://media.example/a.mp4");
    await page.locator("#subtitle-input").fill(" https://media.example/subs/English%20SDH.vtt ");
    await page.locator("button[type=submit]").click();
    const recorded = await calls(page);
    assert.deepEqual(recorded.map(([name]) => name), ["src", "addTextTrackFromUrl", "play"]);
    assert.deepEqual(recorded[1], ["addTextTrackFromUrl", "https://media.example/subs/English%20SDH.vtt", 0, "English SDH.vtt", ""]);
    assert.deepEqual(await trackState(page), [{ mode: 2, disposed: true }]);
    const url = new URL(await location(page));
    assert.equal(url.searchParams.get("src"), "https://media.example/a.mp4");
    assert.equal(url.searchParams.get("sub"), "https://media.example/subs/English%20SDH.vtt");
    assert.equal(await page.locator("#permalink").inputValue(), url.href);
  });
});

test("playing without a subtitle address adds no track and drops the old subtitle from the permalink", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator("#source-input").fill("https://media.example/a.mp4");
    await page.locator("#subtitle-input").fill("https://media.example/en.srt");
    await page.locator("button[type=submit]").click();
    assert.equal((await subtitleCalls(page)).length, 1);
    await page.locator("#subtitle-input").fill("");
    await page.locator("button[type=submit]").click();
    assert.equal((await subtitleCalls(page)).length, 1);
    assert.equal(new URL(await location(page)).searchParams.has("sub"), false);
  });
});

test("choosing a preset clears the subtitle address", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator("#source-input").fill("https://media.example/a.mp4");
    await page.locator("#subtitle-input").fill("https://media.example/en.srt");
    await page.locator("button[type=submit]").click();
    await page.locator('button[data-preset="flower-progressive"]').click();
    assert.equal(await page.locator("#subtitle-input").inputValue(), "");
    assert.equal((await subtitleCalls(page)).length, 1);
    assert.equal(new URL(await location(page)).search, "?preset=flower-progressive");
  });
});

test("a bad subtitle address is explained and nothing is loaded", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator("#source-input").fill("https://media.example/a.mp4");
    await page.locator("#subtitle-input").fill("ftp://media.example/en.srt");
    await page.locator("button[type=submit]").click();
    assert.match(await page.locator("#message").innerText(), /Only http and https subtitle addresses/);
    assert.equal(await page.locator("#subtitle-input").getAttribute("aria-invalid"), "true");
    assert.equal(await page.locator("#source-input").getAttribute("aria-invalid"), null);
    assert.deepEqual(await calls(page), []);
  });
});

test("a permalink with a subtitle address reproduces the subtitle without playing", async () => {
  await withDemo("?src=https%3A%2F%2Fmedia.example%2Fa.mp4&sub=https%3A%2F%2Fmedia.example%2Fen.vtt", {}, async ({ page }) => {
    assert.deepEqual((await calls(page)).map(([name]) => name), ["src", "addTextTrackFromUrl"]);
    assert.equal(await page.locator("#subtitle-input").inputValue(), "https://media.example/en.vtt");
    assert.equal(new URL(await page.locator("#permalink").inputValue()).searchParams.get("sub"), "https://media.example/en.vtt");
  });
  await withDemo("?src=https%3A%2F%2Fmedia.example%2Fa.mp4&sub=javascript%3Aalert(1)", {}, async ({ page }) => {
    assert.deepEqual((await calls(page)).map(([name]) => name), ["src"]);
    assert.equal(await page.locator("#subtitle-input").inputValue(), "javascript:alert(1)");
    assert.match(await page.locator("#message").innerText(), /Only http and https subtitle addresses/);
  });
});

test("a failure to add the subtitle track is shown and does not stop the stream", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.evaluate(() => {
      globalThis.fixture.player.addTextTrackFromUrl = () => { throw new Error("no subtitle loader"); };
    });
    await page.locator("#source-input").fill("https://media.example/a.mp4");
    await page.locator("#subtitle-input").fill("https://media.example/en.vtt");
    await page.locator("button[type=submit]").click();
    assert.match(await page.locator("#message").innerText(), /subtitles could not be added: no subtitle loader/);
    assert.deepEqual((await calls(page)).map(([name]) => name), ["src", "play"]);
  });
});

test("a permalink reproduces the stream and the settings", async () => {
  await withDemo("?src=https%3A%2F%2Fmedia.example%2Fa.mpd#set.abr.enabled=false&set.buffer.forward_goal_ms=45000", {}, async ({ page }) => {
    assert.deepEqual((await calls(page)).filter(([name]) => name === "src"), [["src", "https://media.example/a.mpd"]]);
    assert.equal(await page.locator("#source-input").inputValue(), "https://media.example/a.mpd");
    const applied = (await calls(page)).filter(([name]) => name === "setSetting");
    assert.deepEqual(applied.map(([, key, value]) => [key, value]).sort(), [["abr.enabled", false], ["buffer.forward_goal_ms", 45000]]);
    assert.equal(await page.locator('.lux-setting[data-key="abr.enabled"] input[type=checkbox]').isChecked(), false);
    assert.equal(await page.locator('.lux-setting[data-key="buffer.forward_goal_ms"] input[type=number]').inputValue(), "45000");
    const permalink = await page.locator("#permalink").inputValue();
    assert.equal(new URL(permalink).searchParams.get("src"), "https://media.example/a.mpd");
    assert.deepEqual([...new URLSearchParams(new URL(permalink).hash.slice(1))].sort(), [["set.abr.enabled", "false"], ["set.buffer.forward_goal_ms", "45000"]]);
  });
});

const themeSettings = async (page) => (await calls(page))
  .filter(([name, key]) => name === "setSetting" && key.startsWith("ui.theme."))
  .map(([, key, value]) => [key, value]);

test("the theme switcher sets the theme and keeps it in the permalink", async () => {
  await withDemo("", {}, async ({ page }) => {
    const select = page.getByLabel("Theme", { exact: true });
    assert.deepEqual(await select.locator("option").allInnerTexts(), themes.map(({ name }) => name));
    assert.equal(await select.inputValue(), themes[0].id);
    await select.selectOption(themes[1].id);
    await page.waitForFunction((id) => globalThis.location.hash.includes(id), themes[1].id);
    await select.selectOption(themes[0].id);
    await page.waitForFunction(() => !globalThis.location.hash.includes("ui.theme.id"));
    assert.deepEqual(await themeSettings(page), [["ui.theme.id", themes[1].id], ["ui.theme.id", ""]]);
  });
});

test("a permalink with a theme selects it in the switcher", async () => {
  await withDemo(`#set.ui.theme.id=${themes[2].id}`, {}, async ({ page }) => {
    assert.equal(await page.getByLabel("Theme", { exact: true }).inputValue(), themes[2].id);
    assert.deepEqual(await themeSettings(page), [["ui.theme.id", themes[2].id]]);
  });
});

test("changing the theme keeps a preset's output path from outliving the preset", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator('button[data-preset="av-markers"]').click();
    await page.getByLabel("Theme", { exact: true }).selectOption(themes[1].id);
    await page.waitForFunction((id) => globalThis.location.hash.includes(id), themes[1].id);
    await page.locator('button[data-preset="flower-progressive"]').click();
    const paths = (await calls(page)).filter(([name, key]) => name === "setSetting" && key === "engine.output_path");
    assert.deepEqual(paths.map(([, , value]) => value), ["mse", "auto"]);
  });
});

const themeRows = {
  "cat.lux.theme.classic": { bottom: 2 },
  "cat.lux.theme.inline": { bottom: 1 },
  "cat.lux.theme.edge": { bottom: 1, edge: 1 },
};

const drawnRows = (page) => page.evaluate(() => Object.fromEntries(
  [...document.querySelector("lux-player").shadowRoot.querySelectorAll(".region")]
    .map((region) => [region.dataset.region, region.querySelectorAll(":scope > .row").length])));

test("every official theme renders through the switcher while playback carries on", { skip: !withWasm }, async () => {
  assert.deepEqual(Object.keys(themeRows), themes.map(({ id }) => id));
  await withDemo("", { engine: "real", options: { viewport: { width: 1280, height: 800 } } }, async ({ page }) => {
    await page.locator("#source-input").fill(`${origin}/media/clip.webm`);
    await page.locator("button[type=submit]").click();
    await page.waitForFunction(() => document.querySelector("lux-player").player.currentTime > 0);
    await page.evaluate(() => {
      const element = document.querySelector("lux-player");
      globalThis.disturbances = [];
      element.player.loop = true;
      for (const type of ["emptied", "loadstart", "pause", "error"]) {
        element.player.addEventListener(type, () => globalThis.disturbances.push(type));
      }
      element.addEventListener("uierror", (event) => globalThis.disturbances.push(String(event.detail.error)));
      globalThis.keptControl = element.shadowRoot.querySelector('[data-control="play_pause"]');
    });
    const select = page.getByLabel("Theme", { exact: true });
    for (const id of [...themes.slice(1).map((theme) => theme.id), themes[0].id]) {
      await select.selectOption(id);
      await page.waitForFunction(({ expected }) => {
        const regions = [...document.querySelector("lux-player").shadowRoot.querySelectorAll(".region")];
        return JSON.stringify(Object.fromEntries(regions.map((region) => [
          region.dataset.region, region.querySelectorAll(":scope > .row").length,
        ]))) === expected;
      }, { expected: JSON.stringify(themeRows[id]) });
      assert.deepEqual(await drawnRows(page), themeRows[id], id);
      await page.waitForFunction(() => [...document.querySelector("lux-player").shadowRoot.querySelectorAll(".row > .time")]
        .some((node) => /\d:\d\d/.test(node.textContent) && node.getBoundingClientRect().width > 0));
      const before = await page.evaluate(() => document.querySelector("lux-player").player.currentTime);
      await page.waitForFunction((time) => document.querySelector("lux-player").player.currentTime !== time, before);
    }
    assert.deepEqual(await page.evaluate(() => globalThis.disturbances), []);
    assert.equal(await page.evaluate(() => globalThis.keptControl === document.querySelector("lux-player")
      .shadowRoot.querySelector('[data-control="play_pause"]')), true);
  });
});

test("a preset permalink loads the preset without playing it", async () => {
  await withDemo("?preset=flower-progressive", {}, async ({ page }) => {
    const recorded = await calls(page);
    assert.deepEqual(recorded, [["src", "https://interactive-examples.mdn.mozilla.net/media/cc0-videos/flower.mp4"]]);
    assert.equal(await page.locator('button[data-preset="flower-progressive"]').getAttribute("aria-pressed"), "true");
  });
});

test("an A/V marker permalink loads media from the demo's origin", async () => {
  await withDemo("?preset=av-markers", {}, async ({ page }) => {
    assert.deepEqual(await calls(page), [
      ["setSetting", "engine.output_path", "mse"],
      ["src", `${origin}/demo/media/av-markers/index.m3u8`],
    ]);
    await page.locator('button[data-preset="av-markers-switch"]').click();
    assert.deepEqual((await calls(page)).slice(-2), [
      ["src", `${origin}/demo/media/av-markers/switch.m3u8`],
      ["play"],
    ]);
  });
});

test("an unknown preset and an invalid source in a permalink are reported", async () => {
  await withDemo("?preset=nothing", {}, async ({ page }) => {
    assert.match(await page.locator("#message").innerText(), /no preset called nothing/);
    assert.deepEqual(await calls(page), []);
  });
  await withDemo("?src=javascript%3Aalert(1)", {}, async ({ page }) => {
    assert.match(await page.locator("#message").innerText(), /Only http and https/);
    assert.equal(await page.locator("#source-input").inputValue(), "javascript:alert(1)");
    assert.deepEqual(await calls(page), []);
  });
});

test("changing a setting updates the permalink and keeps the stream", async () => {
  await withDemo("?preset=flower-progressive", {}, async ({ page }) => {
    await page.locator("details:has(#settings) summary").click();
    await page.locator('.lux-setting[data-key="abr.enabled"] input[type=checkbox]').uncheck();
    await page.waitForFunction(() => globalThis.location.hash.includes("set.abr.enabled=false"));
    const url = new URL(await location(page));
    assert.equal(url.searchParams.get("preset"), "flower-progressive");
    assert.equal(url.hash, "#set.abr.enabled=false");
    assert.equal(await page.locator("#permalink").inputValue(), url.href);
  });
});

test("the statistics overlay shows the output path, the WASM variant and isolation", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.evaluate(() => { document.getElementById("player").statsVisible = true; });
    await page.waitForFunction(() => document.getElementById("player").shadowRoot.querySelector("dd") !== null);
    const rows = await page.evaluate(() => {
      const stats = document.getElementById("player").shadowRoot.querySelectorAll("dt, dd");
      const result = {};
      for (let index = 0; index < stats.length; index += 2) {
        result[stats[index].textContent] = stats[index + 1].textContent;
      }
      return result;
    });
    assert.equal(rows["Output path"], "mse (mse_supports_rendition)");
    assert.equal(rows["WASM variant"], "single-threaded");
    assert.equal(rows.Isolation, "not isolated");
    const methods = await page.evaluate(() => [
      String(document.fullscreenEnabled), typeof Element.prototype.requestFullscreen,
      typeof Element.prototype.webkitRequestFullscreen, typeof HTMLVideoElement.prototype.webkitEnterFullscreen,
    ]);
    assert.deepEqual([rows["document.fullscreenEnabled"], rows["Element.requestFullscreen"],
      rows["Element.webkitRequestFullscreen"], rows["video.webkitEnterFullscreen"]], methods);
  });
});

test("fullscreen diagnostics can be reached on a narrow player", async () => {
  const options = { ...contextOptions("iphone"), viewport: { width: 320, height: 640 } };
  await withDemo("", { options }, async ({ page }) => {
    await page.evaluate(() => { document.getElementById("player").statsVisible = true; });
    const panel = page.locator("#player dl");
    const label = panel.locator("dt", { hasText: "video.webkitEnterFullscreen" });
    await label.scrollIntoViewIfNeeded();
    const reachable = await label.evaluate((row) => {
      const panel = row.parentElement;
      const bounds = row.getBoundingClientRect();
      const hit = row.getRootNode().elementFromPoint(bounds.x + bounds.width / 2, bounds.y + bounds.height / 2);
      return panel.scrollTop > 0 && hit === row;
    });
    assert.equal(reachable, true);
  });
});

test("the WebCodecs preset forces its output path for its own load and the next stream restores the setting", async () => {
  await withDemo("", {}, async ({ page }) => {
    await page.locator('button[data-preset="webcodecs-vp8-vorbis"]').click();
    const forced = await calls(page);
    assert.deepEqual(forced.slice(0, 2), [
      ["setSetting", "engine.output_path", "webcodecs"],
      ["src", "https://lux.cat/demo/media/vp8-vorbis.webm"],
    ]);
    await page.locator('button[data-preset="flower-progressive"]').click();
    const restored = (await calls(page)).slice(forced.length);
    assert.deepEqual(restored.slice(0, 2), [
      ["setSetting", "engine.output_path", "auto"],
      ["src", "https://interactive-examples.mdn.mozilla.net/media/cc0-videos/flower.mp4"],
    ]);
    assert.equal((await calls(page)).filter(([name]) => name === "setSetting").length, 2);
  });
});

test("the statistics overlay names the output path in use and follows the canvas", async () => {
  await withDemo("", {}, async ({ page }) => {
    const row = () => page.evaluate(() => {
      const stats = document.getElementById("player").shadowRoot.querySelectorAll("dt, dd");
      for (let index = 0; index < stats.length; index += 2) {
        if (stats[index].textContent === "Output path in use") {
          return stats[index + 1].textContent;
        }
      }
      return null;
    });
    await page.evaluate(() => { document.getElementById("player").statsVisible = true; });
    await page.waitForFunction(() => document.getElementById("player").shadowRoot.querySelector("dd") !== null);
    assert.equal(await row(), "none");
    await page.locator('button[data-preset="flower-progressive"]').click();
    await page.evaluate(() => globalThis.fixture.player.dispatchEvent(new CustomEvent("loadeddata")));
    await page.waitForFunction(() => globalThis.fixture.player.calls.length > 0);
    assert.equal(await row(), "Media Source Extensions");
    await page.evaluate(() => {
      document.getElementById("player").canvasElement.hidden = false;
      globalThis.fixture.player.dispatchEvent(new CustomEvent("loadeddata"));
    });
    assert.equal(await row(), "WebCodecs");
  });
});

test("a network failure explains the cross-origin requirement", async () => {
  await withDemo("?preset=flower-progressive", {}, async ({ page }) => {
    assert.equal(await page.locator("#message").isHidden(), true);
    await page.evaluate(() => globalThis.fixture.player.fail(3));
    assert.equal(await page.locator("#message").isHidden(), true);
    await page.evaluate(() => globalThis.fixture.player.fail(2));
    const text = await page.locator("#message").innerText();
    assert.match(text, /Access-Control-Allow-Origin/);
    assert.match(text, /presets/);
    assert.equal(await page.locator("#message").getAttribute("data-tone"), "error");
  });
});

test("arrow keys move between presets", async () => {
  await withDemo("", {}, async ({ page }) => {
    const ids = await page.$$eval("#preset-list button[data-preset]", (nodes) => nodes.map((node) => node.dataset.preset));
    await page.locator(`button[data-preset="${ids[0]}"]`).focus();
    await page.keyboard.press("ArrowDown");
    assert.equal(await page.evaluate(() => document.activeElement.dataset.preset), ids[1]);
    await page.keyboard.press("ArrowUp");
    await page.keyboard.press("ArrowUp");
    assert.equal(await page.evaluate(() => document.activeElement.dataset.preset), ids.at(-1));
  });
});

test("the copy button falls back to selecting the permalink without clipboard access", async () => {
  await withDemo("?preset=flower-progressive", {}, async ({ page }) => {
    await page.evaluate(() => {
      Object.defineProperty(globalThis.navigator, "clipboard", { value: { writeText: () => Promise.reject(new Error("denied")) }, configurable: true });
    });
    await page.locator("#copy-link").click();
    assert.equal(await page.evaluate(() => document.activeElement.id), "permalink");
  });
});

test("without an engine the page says so and still builds permalinks", { skip: withWasm }, async () => {
  await withDemo("?preset=flower-progressive", { engine: "real" }, async ({ page }) => {
    assert.equal(await page.locator("html").getAttribute("data-engine"), "unavailable");
    assert.match(await page.locator("#engine-status").innerText(), /not part of this build/);
    assert.equal(await page.locator("#message").isHidden(), true);
    assert.equal(await page.locator('button[data-preset="flower-progressive"]').getAttribute("aria-pressed"), "true");
    await page.locator('button[data-preset="apple-bipbop-ts"]').click();
    assert.match(await page.locator("#message").innerText(), /not part of this build/);
    assert.equal(new URL(await location(page)).search, "?preset=apple-bipbop-ts");
    assert.equal(await page.locator("#source-kind").innerText(), "none yet");
  });
});

test("with the built engine the page plays through the real bindings", { skip: !withWasm }, async () => {
  await withDemo("", { engine: "real" }, async ({ page }) => {
    assert.equal(await page.locator("html").getAttribute("data-engine"), "ready");
    assert.match(await page.locator("#engine-status").innerText(), /single-threaded/);
  });
});

const guideExamples = join(repositoryRoot, "test/fixtures/theme_animation");
const guideCases = {
  "captions-toggle": { trigger: "TOGGLE_CAPTIONS", selector: '[data-part="underline"]', property: "stroke" },
  "controls-show": { trigger: "SHOW_CONTROLS", selector: '[data-region="bottom"]', property: "opacity" },
  loading: { trigger: "load", selector: '[data-part="arc"]', property: "strokeDasharray" },
  "play-pause": { trigger: "TOGGLE_PLAY", selector: '[data-control="play_pause"] svg path', property: "d" },
  stagger: { trigger: "SHOW_CONTROLS", selector: '[data-control="play_pause"] .icon', property: "transform" },
  volume: { trigger: "TOGGLE_MUTE", selector: '[data-control="mute"] [data-part="near"]', property: "d" },
};

async function guideTheme(example) {
  const classic = join(repositoryRoot, "themes/classic");
  const paths = ["theme.json", "LICENCE", "preview.svg"];
  for (const directory of ["icons", "tokens"]) {
    for (const name of await readdir(join(classic, directory))) {
      paths.push(`${directory}/${name}`);
    }
  }
  const files = {};
  for (const path of paths) {
    const content = await readFile(join(classic, path), "utf8");
    files[path] = path.endsWith(".json") ? JSON.parse(content) : content;
  }
  for (const icon of await readdir(join(guideExamples, "icons"))) {
    const path = `icons/${icon}`;
    files[path] = await readFile(join(guideExamples, path), "utf8");
  }
  const fragment = JSON.parse(await readFile(join(guideExamples, `${example}.json`), "utf8"));
  const id = "cat.lux.test.guide";
  Object.assign(files["theme.json"], { ...fragment, id });
  const timing = Object.values(fragment.animations)[0];
  return { id, bundle: JSON.stringify({ bundle: 1, files }), timing };
}

test("every animation guide example plays in the demo", {
  skip: !withGuideThemes,
  timeout: 180000,
}, async (t) => {
  const names = (await readdir(guideExamples)).filter((name) => name.endsWith(".json"))
    .map((name) => name.slice(0, -5)).sort();
  assert.deepEqual(names, Object.keys(guideCases).sort());

  const scenarios = names.map((name) => ({ name, reduced: false }));
  scenarios.push({ name: "controls-show", reduced: true }, { name: "loading", reduced: true });
  for (const { name, reduced } of scenarios) {
    await t.test(reduced ? `${name} with reduced motion` : name, async () => {
      const options = { viewport: { width: 1280, height: 900 }, reducedMotion: reduced ? "reduce" : "no-preference" };
      await withDemo("", { engine: "real", options }, async ({ page }) => {
        const { id, bundle, timing } = await guideTheme(name);
        const report = await page.evaluate(({ id, bundle }) => {
          const element = document.getElementById("player");
          element.player.setSetting("ui.theme.id", id);
          return element.player.registerTheme(new TextEncoder().encode(bundle));
        }, { id, bundle });
        assert.equal(report.registered && report.applied && report.id === id, true, JSON.stringify(report));
        const { trigger } = guideCases[name];
        const drawing = reduced && name === "loading"
          ? { selector: '[part="spinner"] svg', property: "opacity" }
          : guideCases[name];
        const source = `${origin}/media/clip.webm`;
        const effect = { ...drawing, trigger, duration: (reduced ? timing.reduced : timing).duration_ms, source };
        if (trigger === "load") {
          let release;
          const blocked = new Promise((resolve) => { release = resolve; });
          await page.route(source, async (route) => {
            await blocked;
            await route.continue();
          });
          try {
            await checkGuideAnimation(page, effect);
          } finally {
            release();
          }
          await page.waitForFunction(() => document.getElementById("player").shadowRoot
            .querySelector('[part="spinner"]').hidden);
          return;
        }
        if (trigger === "TOGGLE_PLAY" || trigger === "TOGGLE_CAPTIONS") {
          await page.locator("#source-input").fill(source);
          await page.locator("button[type=submit]").click();
          await page.waitForFunction(() => document.getElementById("player").player.currentTime > 0);
        }
        await checkGuideAnimation(page, effect);
      });
    });
  }
});

async function checkGuideAnimation(page, { trigger, selector, property, duration, source }) {
  const samples = await page.evaluate(async ({ trigger, selector, property, duration, source }) => {
    const element = document.getElementById("player");
    const { shadowRoot: root, ui } = element;
    const frame = () => new Promise((resolve) => requestAnimationFrame(resolve));
    if (trigger === "SHOW_CONTROLS") {
      ui.dispatch("HIDE_CONTROLS");
      await frame();
      await frame();
    }
    if (trigger === "TOGGLE_CAPTIONS") {
      element.registerControl({
        name: "guide_captions", labelKey: "menu.captions", iconToken: "icon.captions", slot: "leading",
      });
      element.player.addTextTrack(1, "English", "en");
      await frame();
      await frame();
    }
    const running = () => root.getAnimations().filter(
      (animation) => animation.effect.getTiming().duration === duration && animation.playState === "running");
    for (const animation of running().filter((found) => found.effect.getTiming().iterations !== Infinity)) {
      animation.finish();
    }
    await frame();
    if (trigger === "load") {
      element.src = source;
    } else {
      ui.dispatch(trigger);
    }
    let animations = running();
    for (let count = 0; animations.length === 0 && count < 300; count += 1) {
      await frame();
      animations = running();
    }
    if (animations.length === 0) {
      throw new Error(`No animation started for ${trigger}`);
    }
    const read = async (fraction) => {
      for (const animation of animations) {
        animation.pause();
        animation.currentTime = duration * fraction;
      }
      await frame();
      await frame();
      const node = root.querySelector(selector);
      const style = node && getComputedStyle(node)[property];
      return property === "d" && (style === undefined || style === "none") ? node?.getAttribute("d") : style;
    };
    return { start: await read(0), middle: await read(0.5), end: await read(0.9),
      delays: animations.map((animation) => animation.effect.getTiming().delay) };
  }, { trigger, selector, property, duration, source });
  assert.ok(samples.start && samples.middle && samples.end, JSON.stringify(samples));
  assert.notEqual(samples.middle, samples.start);
  assert.notEqual(samples.middle, samples.end);
  if (property === "transform") {
    assert.ok(samples.delays.includes(0) && samples.delays.includes(24), JSON.stringify(samples.delays));
  }
}

test("the real engine shows a subtitle file entered next to the stream", { skip: !withWasm }, async () => {
  mode = "real";
  const context = await browser.newContext();
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", (error) => errors.push(error.message));
  try {
    await page.goto(`${origin}/demo/`);
    await page.waitForSelector("html[data-engine=ready]");
    await page.locator("#source-input").fill(`${origin}/media/clip.webm`);
    await page.locator("#subtitle-input").fill(`${origin}/media/captions.vtt`);
    await page.locator("button[type=submit]").click();
    await page.waitForFunction(() => {
      const root = document.getElementById("player").shadowRoot;
      return (root.querySelector(".captions")?.textContent ?? "").includes("Sideloaded from the demo page");
    }, null, { timeout: 20000 });
    const labels = await page.evaluate(() => document.getElementById("player").player.getTextTracks().map((track) => track.label));
    assert.deepEqual(labels, ["captions.vtt"]);
    const url = new URL(page.url());
    assert.equal(url.searchParams.get("sub"), `${origin}/media/captions.vtt`);
    assert.deepEqual(errors, []);
  } finally {
    await context.close();
  }
});

test("with the built engine Big Buck Bunny over DASH plays for a minute without a page error", { skip: !withWasm, timeout: 240000 }, async () => {
  await withDemo("", { engine: "real" }, async ({ page }) => {
    assert.equal(await page.locator("html").getAttribute("data-engine"), "ready");
    await page.evaluate(() => {
      globalThis.engineFaults = [];
      document.getElementById("player").addEventListener("error", (event) => {
        globalThis.engineFaults.push(event.detail?.error?.message ?? "error");
      });
    });
    await page.locator('button[data-preset="big-buck-bunny-dash"]').click();
    await page.waitForFunction(() => document.getElementById("player").currentTime >= 60, undefined, {
      timeout: 200000,
      polling: 1000,
    });
    assert.deepEqual(await page.evaluate(() => globalThis.engineFaults), []);
    assert.equal(await page.locator("lux-player [part=error]").isVisible(), false);
  });
});

function recordTransfers(page, host) {
  const pending = [];
  page.on("requestfinished", (request) => {
    if (new URL(request.url()).host !== host) {
      return;
    }
    pending.push((async () => {
      const response = await request.response();
      const headers = response ? await response.allHeaders() : {};
      const sizes = await request.sizes().catch(() => null);
      return { timing: request.timing(), bytes: sizes?.responseBodySize ?? 0, timingAllowed: "timing-allow-origin" in headers };
    })().catch(() => null));
  });
  return { settle: async () => (await Promise.all(pending)).filter((entry) => entry !== null) };
}

function median(values) {
  const sorted = values.filter(Number.isFinite).sort((left, right) => left - right);
  return sorted.length === 0 ? NaN : sorted[Math.floor(sorted.length / 2)];
}

function describeTransfers(transfers) {
  const media = transfers.filter(({ bytes, timing }) => bytes >= 16384 && timing.responseStart >= 0 && timing.responseEnd > 0);
  const firstByte = media.map(({ timing }) => timing.responseStart);
  const body = media.map(({ timing }) => timing.responseEnd - timing.responseStart);
  const rate = media.map(({ bytes, timing }) => (bytes * 8) / Math.max(timing.responseEnd - timing.responseStart, 1) / 1000);
  const allowed = media.filter(({ timingAllowed }) => timingAllowed).length;
  return `${media.length} media responses, ${allowed} with Timing-Allow-Origin, median ${Math.round(median(media.map(({ bytes }) => bytes)) / 1024)} KiB, ` +
    `median time to first byte ${Math.round(median(firstByte))} ms, median body ${Math.round(median(body))} ms, median body rate ${median(rate).toFixed(1)} Mbit/s`;
}

for (const preset of ["big-buck-bunny-dash", "tears-of-steel-dash"]) {
  test(`with the built engine ${preset} in a 1280 by 720 element climbs and never presents a lower height`, { skip: !withWasm, timeout: 240000 }, async (t) => {
    await withDemo("", { engine: "real", options: { viewport: { width: 1280, height: 900 } } }, async ({ page }) => {
      assert.equal(await page.locator("html").getAttribute("data-engine"), "ready");
      const presets = JSON.parse(await readFile(join(output, "demo/presets.json"), "utf8"));
      const transfers = recordTransfers(page, new URL(presets.find((entry) => entry.id === preset).url).host);
      await page.evaluate(() => {
        const element = document.getElementById("player");
        element.style.width = "1280px";
        element.style.height = "720px";
        globalThis.heights = [];
        globalThis.heightTimer = setInterval(() => {
          const video = element.videoElement;
          globalThis.heights.push({ time: video.currentTime, height: video.videoHeight });
        }, 1000);
      });
      await page.locator(`button[data-preset="${preset}"]`).click();
      await page.waitForFunction(() => globalThis.heights.at(-1)?.time >= 60, undefined, {
        timeout: 200000,
        polling: 1000,
      });
      const heights = await page.evaluate(() => {
        clearInterval(globalThis.heightTimer);
        return globalThis.heights;
      });
      const link = describeTransfers(await transfers.settle());
      t.diagnostic(link);
      let highest = 0;
      let settledSamples = 0;
      for (const { time, height } of heights) {
        if (time >= 15) {
          settledSamples += 1;
          assert.ok(height >= highest, `the height fell from ${highest} to ${height} at ${time} s (${link}): ${JSON.stringify(heights)}`);
        }
        highest = Math.max(highest, height);
      }
      assert.ok(settledSamples >= 30, `only ${settledSamples} samples after 15 s`);
      assert.ok(
        heights.some((sample) => sample.time <= 30 && sample.height >= 720),
        `no sample reached 720 within 30 s (${link}): ${JSON.stringify(heights)}`,
      );
    });
  });
}

for (const [name, profile] of phones) {
  test(`the page works on ${name}`, async () => {
    await withDemo("", { options: contextOptions(profile) }, async ({ page }) => {
      assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= document.documentElement.clientWidth), true);
      const playerWidth = await page.locator("lux-player").evaluate((node) => node.getBoundingClientRect().width);
      assert.ok(playerWidth > 300);
      await page.locator('button[data-preset="apple-bipbop-fmp4"]').tap();
      const recorded = await calls(page);
      assert.deepEqual(recorded[0], ["src", "https://devstreaming-cdn.apple.com/videos/streaming/examples/img_bipbop_adv_example_fmp4/master.m3u8"]);
      assert.deepEqual(recorded.at(-1), ["play"]);
      for (const control of await page.$$("button, input")) {
        if (await control.isVisible()) {
          const box = await control.boundingBox();
          assert.ok(box.height >= 24 || (await control.getAttribute("type")) === "checkbox", "controls are large enough to tap");
        }
      }
    });
  });
}

test("the post-deploy smoke test plays a preset through the ready engine on every profile", async () => {
  mode = "fake";
  for (const profile of ["desktop", "iphone", "android"]) {
    const result = await runSmoke({ url: `${origin}/demo/`, playwright, profile, browserName, timeoutMs: 10000 });
    assert.deepEqual(result, { profile, engine: "ready", presets: presetCount, played: true });
  }
});

test("the smoke test fails when the engine is ready but playback never advances", async () => {
  mode = "fake";
  await assert.rejects(
    runSmoke({ url: `${origin}/demo/?stall=1`, playwright, browserName, timeoutMs: 1500 }),
    /Timeout|timeout/,
  );
});

test("the smoke test reports startup errors when the page never becomes ready", async () => {
  await assert.rejects(
    runSmoke({ url: `${origin}/demo/startup-error/`, playwright, browserName, timeoutMs: 1500 }),
    (error) => {
      assert.match(error.cause.message, /Timeout|timeout/);
      assert.match(error.message, /Page error: Demo startup failed/);
      assert.match(error.message, /Request error: HTTP 404 .*\/demo\/missing-engine\.mjs/);
      assert.match(error.message, /Request error: .*\/demo\/disconnected-engine\.mjs/);
      assert.doesNotMatch(error.message, /probe=private/);
      return true;
    },
  );
});

test("the smoke test reports a missing engine without playing", { skip: withWasm }, async () => {
  mode = "real";
  const result = await runSmoke({ url: `${origin}/demo/`, playwright, browserName, timeoutMs: 10000 });
  assert.deepEqual(result, { profile: "desktop", engine: "unavailable", presets: presetCount, played: false });
});

test("the smoke test can require the engine", { skip: withWasm }, async () => {
  mode = "real";
  await assert.rejects(
    runSmoke({ url: `${origin}/demo/`, playwright, browserName, timeoutMs: 10000, requireEngine: true }),
    /engine is unavailable/,
  );
});

test("the smoke test fails when the page is missing", async () => {
  mode = "real";
  await assert.rejects(
    runSmoke({ url: `${origin}/demo/missing/`, playwright, browserName, timeoutMs: 1500 }),
    /The demo document returned HTTP 404/,
  );
});
