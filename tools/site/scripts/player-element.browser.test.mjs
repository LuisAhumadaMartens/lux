import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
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
const types = new Map([
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".svg", "image/svg+xml"],
  [".json", "application/json"],
]);
const routes = [
  ["/web/", "web/"],
  ["/fake.mjs", "tools/site/scripts/fake-media-player.mjs"],
  ["/tokens.css", "antumbra/generated/design-tokens.css"],
];

let browser;
let server;
let origin;

before(async () => {
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    for (const [prefix, target] of routes) {
      if (path === prefix || (prefix.endsWith("/") && path.startsWith(prefix))) {
        const file = resolve(repositoryRoot, target + (prefix.endsWith("/") ? path.slice(prefix.length) : ""));
        if (file.startsWith(resolve(repositoryRoot, "web")) || file.startsWith(resolve(repositoryRoot, "antumbra")) || file.startsWith(resolve(repositoryRoot, "tools/site/scripts"))) {
          try {
            response.writeHead(200, { "content-type": types.get(extname(file)) ?? "application/octet-stream" }).end(await readFile(file));
            return;
          } catch {
            break;
          }
        }
      }
    }
    if (path === "/poster.svg") {
      response.writeHead(200, { "content-type": "image/svg+xml" }).end("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"2\" height=\"2\"/>");
      return;
    }
    response.writeHead(200, { "content-type": "text/html" }).end(
      "<!doctype html><html lang=\"en\"><head><title>player</title><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body></body></html>");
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
});

async function open(options = {}, { settings = {}, attributes = "src=\"https://media.example/a.m3u8\" controls", state = {} } = {}) {
  const context = await browser.newContext(options);
  const page = await context.newPage();
  await page.goto(`${origin}/`);
  await page.evaluate(async ({ settings: initial, attributes: markup, state: patch }) => {
    const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
    const { FakeMediaPlayer } = await import("/fake.mjs");
    defineLuxPlayer();
    document.body.innerHTML = `<lux-player id="p" style="display:block;width:640px" ${markup}></lux-player>`;
    const player = new FakeMediaPlayer(initial);
    Object.assign(player, patch);
    const element = document.getElementById("p");
    element.player = player;
    globalThis.fixture = { element, player };
  }, { settings, attributes, state });
  return { context, page };
}

const defaults = {
  "ui.controls.auto_hide_ms": 3000,
  "ui.controls.seek_step_ms": 5000,
  "ui.controls.volume_step": 0.05,
  "ui.keyboard_shortcuts.enabled": true,
  "ui.spatial_navigation": "auto",
};
const playing = { duration: 100, currentTime: 20, buffered: [{ start: 0, end: 50 }], seekable: [{ start: 0, end: 100 }] };

async function withPlayer(options, config, body) {
  const { context, page } = await open(options, config);
  try {
    await body(page);
  } finally {
    await context.close();
  }
}

const fixture = (page, expression) => page.evaluate(`(() => { const { element, player } = globalThis.fixture; return (${expression}); })()`);

test("the element reflects its attributes and keeps playsinline on the video", async () => {
  await withPlayer({}, { settings: defaults, attributes: "src=\"https://media.example/a.m3u8\" controls autoplay muted poster=\"/poster.svg\"", state: { ...playing, currentTime: 0 } }, async (page) => {
    assert.equal(await fixture(page, "player.src"), "https://media.example/a.m3u8");
    assert.equal(await fixture(page, "player.autoplay"), true);
    assert.equal(await fixture(page, "player.muted"), true);
    assert.equal(await fixture(page, "element.videoElement.playsInline"), true);
    assert.equal(await fixture(page, "element.videoElement.hasAttribute('playsinline')"), true);
    assert.equal(await fixture(page, "element.videoElement.controls"), false);
    assert.equal(await fixture(page, "element.canvasElement.hidden"), true);
    assert.equal(await page.locator("lux-player img[part=poster]").isVisible(), true);
    await fixture(page, "(element.src = 'https://media.example/b.m3u8', element.removeAttribute('muted'), element.autoplay = false, 0)");
    assert.equal(await fixture(page, "player.src"), "https://media.example/b.m3u8");
    assert.equal(await fixture(page, "player.muted"), false);
    assert.equal(await fixture(page, "player.autoplay"), false);
    assert.equal(await fixture(page, "element.controls"), true);
  });
});

test("the source is applied when the player is attached after the attribute", async () => {
  const { context, page } = await open({}, { settings: defaults, attributes: "controls" });
  try {
    await fixture(page, "(element.player = null, element.setAttribute('src', 'https://media.example/late.mpd'), 0)");
    assert.equal(await fixture(page, "player.src"), "");
    await page.evaluate(async () => {
      const { FakeMediaPlayer } = await import("/fake.mjs");
      globalThis.fixture.second = new FakeMediaPlayer();
      globalThis.fixture.element.player = globalThis.fixture.second;
    });
    assert.equal(await page.evaluate(() => globalThis.fixture.second.src), "https://media.example/late.mpd");
    assert.equal(await page.evaluate(() => globalThis.fixture.element.player === globalThis.fixture.second), true);
  } finally {
    await context.close();
  }
});

test("player events are re-dispatched and reach the control labels", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.seen = [], ['play', 'pause', 'timeupdate'].forEach((type) => element.addEventListener(type, (event) => globalThis.seen.push([type, event.detail.type]))), 0)");
    await page.getByRole("button", { name: "Play" }).click();
    assert.equal(await page.getByRole("button", { name: "Pause" }).isVisible(), true);
    await fixture(page, "(player.emit('timeupdate'), 0)");
    await page.getByRole("button", { name: "Pause" }).click();
    assert.equal(await page.getByRole("button", { name: "Play" }).isVisible(), true);
    const seen = await page.evaluate(() => globalThis.seen);
    assert.deepEqual(seen, [["play", "play"], ["timeupdate", "timeupdate"], ["pause", "pause"]]);
    assert.deepEqual(await fixture(page, "player.calls.filter(([name]) => name !== 'src').map(([name]) => name)"), ["play", "pause"]);
  });
});

test("the seek bar shows progress, buffered ranges and cue markers and seeks on commit", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(element.cueMarkers = [10, 30, 500], player.emit('timeupdate'), 0)");
    const seek = page.getByRole("slider", { name: "Seek" });
    assert.equal(await seek.evaluate((node) => node.max), "100");
    assert.equal(await seek.evaluate((node) => node.value), "20");
    assert.equal(await seek.getAttribute("aria-valuetext"), "20 seconds of 100 seconds");
    assert.equal(await page.locator("lux-player [part=seekbar-buffered]").count(), 1);
    assert.equal(await page.locator("lux-player [part=seekbar-marker]").count(), 2);
    assert.equal(await page.locator("lux-player [part=seekbar-played]").evaluate((node) => node.style.width), "20%");
    assert.equal(await page.locator("lux-player [part=time]").textContent(), "0:20 / 1:40");
    await seek.focus();
    await seek.evaluate((node) => {
      node.value = "64";
      node.dispatchEvent(new Event("input", { bubbles: true }));
    });
    assert.equal(await fixture(page, "player.currentTime"), 20);
    await seek.evaluate((node) => node.dispatchEvent(new Event("change", { bubbles: true })));
    assert.equal(await fixture(page, "player.currentTime"), 64);
  });
});

test("a live stream shows the live label and uses the seekable range", async () => {
  await withPlayer({}, { settings: defaults, state: { duration: Number.POSITIVE_INFINITY, currentTime: 95, seekable: [{ start: 40, end: 100 }] } }, async (page) => {
    await fixture(page, "(player.emit('timeupdate'), 0)");
    assert.equal(await page.locator("lux-player [part=time]").textContent(), "LIVE");
    const seek = page.getByRole("slider", { name: "Seek" });
    assert.deepEqual(await seek.evaluate((node) => [node.min, node.max]), ["40", "100"]);
    assert.equal(await seek.getAttribute("aria-valuetext"), "Live, 5 seconds behind");
  });
});

test("keyboard shortcuts act on the focused player and follow the settings", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.controls.seek_step_ms": 10000, "ui.controls.volume_step": 0.1 }, state: { ...playing, volume: 0.5 } }, async (page) => {
    const root = page.locator("lux-player [part=root]");
    await root.focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.currentTime"), 30);
    await page.keyboard.press("ArrowLeft");
    await page.keyboard.press("ArrowLeft");
    assert.equal(await fixture(page, "player.currentTime"), 10);
    await page.keyboard.press("ArrowUp");
    assert.equal(await fixture(page, "player.volume"), 0.6);
    await page.keyboard.press("ArrowDown");
    await page.keyboard.press("ArrowDown");
    assert.equal(await fixture(page, "player.volume"), 0.4);
    await page.keyboard.press("m");
    assert.equal(await fixture(page, "player.muted"), true);
    await page.keyboard.press("m");
    assert.equal(await fixture(page, "player.muted"), false);
    await page.keyboard.press("Space");
    assert.equal(await fixture(page, "player.paused"), false);
    await page.keyboard.press("k");
    assert.equal(await fixture(page, "player.paused"), true);
    await page.keyboard.press("Enter");
    assert.equal(await fixture(page, "player.paused"), false);
  });
});

test("disabling keyboard shortcuts leaves native control keys working", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.keyboard_shortcuts.enabled": false }, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("ArrowRight");
    await page.keyboard.press("m");
    await page.keyboard.press("k");
    assert.equal(await fixture(page, "player.currentTime"), 20);
    assert.equal(await fixture(page, "player.muted"), false);
    assert.equal(await fixture(page, "player.paused"), true);
    await page.getByRole("button", { name: "Play" }).focus();
    await page.keyboard.press("Space");
    assert.equal(await fixture(page, "player.paused"), false);
    await page.getByRole("button", { name: "Pause" }).focus();
    await page.keyboard.press("Enter");
    assert.equal(await fixture(page, "player.paused"), true);
    await page.getByRole("slider", { name: "Seek" }).focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.currentTime"), 25);
  });
});

test("a button handles Space once", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.getByRole("button", { name: "Play" }).focus();
    await page.keyboard.press("Space");
    assert.deepEqual(await fixture(page, "player.calls.filter(([name]) => name !== 'src').map(([name]) => name)"), ["play"]);
  });
});

test("changing a token custom property restyles the player without a reload", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const button = page.getByRole("button", { name: "Play" });
    const read = () => button.evaluate((node) => getComputedStyle(node).backgroundColor);
    const before = await read();
    await page.evaluate(() => document.documentElement.style.setProperty("--lux-player-button-background", "rgb(255, 0, 0)"));
    assert.equal(await read(), "rgb(255, 0, 0)");
    assert.notEqual(before, "rgb(255, 0, 0)");
    await page.evaluate(() => document.documentElement.style.setProperty("--lux-target-minimum", "80px"));
    assert.equal(await button.evaluate((node) => node.getBoundingClientRect().height), 80);
    await page.evaluate(() => document.documentElement.style.setProperty("--lux-player-seekbar-played", "rgb(0, 255, 0)"));
    assert.equal(await page.locator("lux-player [part=seekbar-played]").evaluate((node) => getComputedStyle(node).backgroundColor), "rgb(0, 255, 0)");
    await page.evaluate(() => document.documentElement.style.removeProperty("--lux-player-button-background"));
    assert.equal(await read(), before);
  });
});

test("part selectors from the page style the player", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.addStyleTag({ content: "lux-player::part(play-button) { border-top-width: 7px; border-top-style: solid; }" });
    assert.equal(await page.getByRole("button", { name: "Play" }).evaluate((node) => getComputedStyle(node).borderTopWidth), "7px");
  });
});

test("slotted overlays render above the surface", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate(() => {
      const badge = document.createElement("div");
      badge.slot = "overlay";
      badge.id = "badge";
      badge.textContent = "Sponsored";
      globalThis.fixture.element.append(badge);
    });
    assert.equal(await page.locator("#badge").isVisible(), true);
  });
});

test("every control has an accessible name and the player is a labelled group", async () => {
  await withPlayer({}, { settings: defaults, state: { ...playing, tracks: [] } }, async (page) => {
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 0 }], player.emit('loadedmetadata'), 0)");
    const names = await page.evaluate(() => {
      const root = globalThis.fixture.element.shadowRoot;
      return [...root.querySelectorAll("button, input")].filter((node) => !node.hidden && node.getClientRects().length > 0)
        .map((node) => node.getAttribute("aria-label"));
    });
    assert.ok(names.length >= 6);
    assert.ok(names.every((name) => typeof name === "string" && name.length > 0), JSON.stringify(names));
    const snapshot = await page.locator("lux-player").ariaSnapshot();
    assert.match(snapshot, /group "Media player"/);
    assert.match(snapshot, /button "Play"/);
    assert.match(snapshot, /slider "Seek"/);
    assert.match(snapshot, /slider "Volume"/);
  });
});

test("the muted state and volume are exposed to assistive technology", async () => {
  await withPlayer({}, { settings: defaults, state: { ...playing, volume: 0.5 } }, async (page) => {
    const volume = page.getByRole("slider", { name: "Volume" });
    assert.equal(await volume.getAttribute("aria-valuetext"), "50%");
    await page.getByRole("button", { name: "Mute" }).click();
    assert.equal(await volume.getAttribute("aria-valuetext"), "Muted");
    assert.equal(await page.getByRole("button", { name: "Mute" }).getAttribute("aria-pressed"), "true");
  });
});

test("state changes are announced politely", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.getByRole("button", { name: "Play" }).click();
    assert.equal(await page.locator("lux-player [aria-live=polite]").textContent(), "Playing");
    await page.getByRole("button", { name: "Pause" }).click();
    assert.equal(await page.locator("lux-player [aria-live=polite]").textContent(), "Paused");
  });
});

test("the captions and speed menus are keyboard operable and restore focus", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 0 }, { id: 'de', kind: 1, label: 'Deutsch', language: 'de', mode: 0 }, { id: 'meta', kind: 4, label: 'Data', language: '', mode: 0 }], player.emit('loadedmetadata'), 0)");
    const captions = page.getByRole("button", { name: "Captions" });
    await captions.focus();
    await page.keyboard.press("Enter");
    const items = page.getByRole("menuitemradio");
    assert.deepEqual(await items.allTextContents(), ["Off", "English", "Deutsch"]);
    assert.equal(await page.getByRole("menuitemradio", { name: "Off" }).getAttribute("aria-checked"), "true");
    assert.equal(await captions.getAttribute("aria-expanded"), "true");
    await page.keyboard.press("ArrowDown");
    await page.keyboard.press("ArrowDown");
    await page.keyboard.press("Enter");
    assert.deepEqual(await fixture(page, "player.tracks.map((track) => track.mode)"), [0, 2, 0]);
    assert.equal(await page.getByRole("menu").count(), 0);
    assert.equal(await captions.evaluate((node) => node.getRootNode().activeElement === node), true);
    await page.keyboard.press("Enter");
    await page.keyboard.press("Escape");
    assert.equal(await page.getByRole("menu").count(), 0);
    assert.equal(await captions.evaluate((node) => node.getRootNode().activeElement === node), true);

    await page.getByRole("button", { name: "Speed" }).click();
    assert.deepEqual(await page.getByRole("menuitemradio").allTextContents(), ["0.5×", "0.75×", "1×", "1.25×", "1.5×", "2×"]);
    await page.getByRole("menuitemradio", { name: "1.5×" }).click();
    assert.equal(await fixture(page, "player.playbackRate"), 1.5);
    assert.equal(await page.getByRole("button", { name: "Speed" }).textContent(), "1.5×");
  });
});

test("the captions button appears only when text tracks exist", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.getByRole("button", { name: "Captions" }).count(), 0);
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 0 }], player.emit('loadedmetadata'), 0)");
    assert.equal(await page.getByRole("button", { name: "Captions" }).isVisible(), true);
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("c");
    assert.equal(await fixture(page, "player.tracks[0].mode"), 2);
    await page.keyboard.press("c");
    assert.equal(await fixture(page, "player.tracks[0].mode"), 0);
  });
});

test("the statistics overlay lists engine statistics and integrator extras", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.locator("lux-player [part=stats]").isVisible(), false);
    await page.getByRole("button", { name: "Statistics" }).click();
    assert.equal(await page.getByRole("button", { name: "Statistics" }).getAttribute("aria-pressed"), "true");
    await fixture(page, "(element.statsExtras = { 'Output path': 'mse', 'WASM variant': 'single' }, 0)");
    const text = await page.locator("lux-player [part=stats]").innerText();
    assert.match(text, /Dropped frames\s+3/);
    assert.match(text, /Bitrate \(kbit\/s\)\s+1200/);
    assert.match(text, /Rendition switches\s+2/);
    assert.match(text, /Output path\s+mse/);
    assert.match(text, /WASM variant\s+single/);
    await page.getByRole("button", { name: "Statistics" }).click();
    assert.equal(await page.locator("lux-player [part=stats]").isVisible(), false);
  });
});

test("errors and buffering are shown on the surface", async () => {
  await withPlayer({}, { settings: defaults, state: { ...playing, paused: false, readyState: 1 } }, async (page) => {
    await fixture(page, "(player.emit('waiting'), 0)");
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), true);
    await fixture(page, "(player.readyState = 4, player.emit('playing'), 0)");
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), false);
    await fixture(page, "(player.error = { code: 2 }, player.emit('error'), 0)");
    const alert = page.getByRole("alert");
    assert.match(await alert.innerText(), /Playback error\s+Network error 2\./);
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), false);
  });
});

test("the controls hide after the configured inactivity while playing and stay while paused", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.controls.auto_hide_ms": 1500 }, state: { duration: 100, paused: false } }, async (page) => {
    const controls = page.locator("lux-player [part=controls]");
    const hidden = () => page.evaluate(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    await page.clock.install();
    await fixture(page, "(element.showControls(), 0)");
    await page.clock.runFor(1400);
    assert.equal(await controls.isVisible(), true);
    await page.clock.runFor(200);
    await page.waitForFunction(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    assert.equal(await hidden(), true);
    await page.locator("lux-player [part=root]").dispatchEvent("pointermove");
    assert.equal(await hidden(), false);
    await fixture(page, "(player.pause(), 0)");
    await page.clock.runFor(5000);
    assert.equal(await hidden(), false);
  });
});

test("spatial navigation moves focus between controls with the arrow keys on a touch device", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: defaults, state: playing }, async (page) => {
    const active = () => page.evaluate(() => {
      const node = globalThis.fixture.element.shadowRoot.activeElement;
      return node === null ? null : node.getAttribute("data-control");
    });
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await active(), "play");
    await page.keyboard.press("ArrowRight");
    assert.equal(await active(), "mute");
    await page.keyboard.press("ArrowRight");
    assert.equal(await active(), "speed");
    await page.keyboard.press("ArrowRight");
    assert.equal(await active(), "stats");
    await page.keyboard.press("ArrowRight");
    assert.equal(await active(), "stats");
    await page.keyboard.press("ArrowUp");
    assert.equal(await active(), "seek");
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.currentTime"), 25);
    await page.keyboard.press("ArrowLeft");
    assert.equal(await fixture(page, "player.currentTime"), 20);
    await page.keyboard.press("ArrowDown");
    assert.notEqual(await active(), "seek");
    for (let attempt = 0; attempt < 8 && (await active()) !== "play"; attempt += 1) {
      await page.keyboard.press("ArrowLeft");
    }
    assert.equal(await active(), "play");
    await page.keyboard.press("Enter");
    assert.equal(await fixture(page, "player.paused"), false);
    assert.equal(await active(), "play");
    await page.keyboard.press("ArrowDown");
    assert.equal(await active(), "play");
  });
});

test("a volume slider reached by Tab changes the volume with the arrow keys in spatial mode", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on", "ui.controls.volume_step": 0.1 }, state: { ...playing, volume: 0.5 } }, async (page) => {
    await page.getByRole("slider", { name: "Volume" }).focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.volume"), 0.6);
    await page.keyboard.press("ArrowLeft");
    await page.keyboard.press("ArrowLeft");
    assert.equal(await fixture(page, "player.volume"), 0.4);
  });
});

test("spatial navigation setting overrides detection in both directions", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on" }, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.currentTime"), 20);
    assert.equal(await fixture(page, "element.shadowRoot.activeElement.getAttribute('data-control')"), "play");
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: { ...defaults, "ui.spatial_navigation": "off" }, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("ArrowRight");
    assert.equal(await fixture(page, "player.currentTime"), 25);
  });
});

test("controls are operable by touch and the surface toggles them", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: defaults, state: { ...playing, paused: false } }, async (page) => {
    const controls = page.locator("lux-player [part=controls]");
    await page.getByRole("button", { name: "Pause" }).tap();
    assert.equal(await fixture(page, "player.paused"), true);
    await page.getByRole("button", { name: "Play" }).tap();
    assert.equal(await fixture(page, "player.paused"), false);
    await page.evaluate(() => document.documentElement.setAttribute("data-lux-density", "phone"));
    const box = await page.getByRole("button", { name: "Pause" }).boundingBox();
    assert.ok(box.width >= 47.9 && box.height >= 47.9, JSON.stringify(box));
    await page.locator("lux-player [part=surface]").tap({ position: { x: 100, y: 60 } });
    await page.waitForFunction(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    assert.equal(await controls.isVisible(), false);
    await page.locator("lux-player [part=surface]").tap({ position: { x: 100, y: 60 } });
    assert.equal(await controls.isVisible(), true);
  });
});

test("the player locale follows the lang attribute and mirrors right-to-left languages", async () => {
  await withPlayer({}, { settings: defaults, attributes: "src=\"https://media.example/a.m3u8\" controls lang=\"ru\"", state: playing }, async (page) => {
    const label = await page.locator("lux-player [part~=play-button]").getAttribute("aria-label");
    const expected = await page.evaluate(async () => (await import("/web/generated/ui_strings.mjs")).uiStrings["control.play"].ru);
    assert.equal(label, expected);
    assert.notEqual(label, "Play");
    await fixture(page, "(element.setAttribute('lang', 'ar-XB'), 0)");
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('[part=root]').getAttribute('dir')"), "rtl");
    assert.match(await page.locator("lux-player [part~=play-button]").getAttribute("aria-label"), /^\[.*\]$/);
  });
});

test("detaching the player stops event handling and leaves the player running", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.seen = 0, element.addEventListener('pause', () => { globalThis.seen += 1; }), element.detachPlayer(), player.emit('pause'), 0)");
    assert.equal(await page.evaluate(() => globalThis.seen), 0);
    assert.equal(await fixture(page, "element.player"), null);
    assert.equal(await page.getByRole("button", { name: "Play" }).isDisabled(), true);
  });
});
