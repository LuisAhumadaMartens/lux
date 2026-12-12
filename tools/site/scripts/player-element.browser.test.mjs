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
  ["/fake-ui.mjs", "tools/site/scripts/fake-ui.mjs"],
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
      "<!doctype html><html lang=\"en\"><head><title>player</title><meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\"><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body></body></html>");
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

async function open(options = {}, { settings = {}, attributes = "src=\"https://media.example/a.m3u8\" controls", state = {}, sections = {}, init = null } = {}) {
  const context = await browser.newContext(options);
  if (init !== null) {
    await context.addInitScript(init);
  }
  const page = await context.newPage();
  await page.goto(`${origin}/`);
  await page.evaluate(async ({ settings: initial, attributes: markup, state: patch, sections: overrides }) => {
    const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
    const { FakeMediaPlayer } = await import("/fake.mjs");
    const { FakeLuxUi, defaultSections } = await import("/fake-ui.mjs");
    defineLuxPlayer();
    document.body.innerHTML = `<lux-player id="p" style="display:block;width:640px" ${markup}></lux-player>`;
    const player = new FakeMediaPlayer(initial);
    Object.assign(player, patch);
    const element = document.getElementById("p");
    globalThis.fixture = { element, player, ui: null, overrides };
    element.uiFactory = (target, uiOptions) => {
      globalThis.fixture.ui = new FakeLuxUi(target, uiOptions, defaultSections(overrides));
      return globalThis.fixture.ui;
    };
    element.player = player;
  }, { settings, attributes, state, sections });
  return { context, page };
}

const playing = { duration: 100, currentTime: 20, buffered: [{ start: 0, end: 50 }], seekable: [{ start: 0, end: 100 }] };
const defaults = {
  "ui.keyboard_shortcuts.enabled": true,
  "ui.spatial_navigation": "auto",
};

async function withPlayer(options, config, body) {
  const { context, page } = await open(options, config);
  try {
    await body(page);
  } finally {
    await context.close();
  }
}

const fixture = (page, expression) => page.evaluate(`(() => { const { element, player, ui } = globalThis.fixture; return (${expression}); })()`);
const rawIntents = (page) => fixture(page, "ui.calls.filter((call) => call[0] === 'dispatch').map((call) => [call[1], call[2]])");
const intents = async (page) => (await rawIntents(page)).filter(([kind]) => !kind.startsWith("POINTER_"));
const keys = (page) => fixture(page, "ui.calls.filter((call) => call[0] === 'key').map((call) => call[1])");
const clearCalls = (page) => fixture(page, "(ui.calls.length = 0, 0)");
const update = (page, patch) => page.evaluate(async (value) => {
  const { controlsSection } = await import("/fake-ui.mjs");
  const resolved = { ...value };
  if (value.controlsOverrides !== undefined) {
    resolved.controls = controlsSection(value.controlsOverrides);
    delete resolved.controlsOverrides;
  }
  globalThis.fixture.ui.update(resolved);
}, patch);
const text = (page, selector) => page.locator(`lux-player ${selector}`).textContent();

test("the element reflects its attributes and keeps playsinline on the video", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls autoplay muted poster=\"/poster.svg\"",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "idle" },
  }, async (page) => {
    assert.equal(await fixture(page, "player.src"), "https://media.example/a.m3u8");
    assert.equal(await fixture(page, "player.autoplay"), true);
    assert.equal(await fixture(page, "player.muted"), true);
    assert.equal(await fixture(page, "element.videoElement.playsInline"), true);
    assert.equal(await fixture(page, "element.videoElement.hasAttribute('playsinline')"), true);
    assert.equal(await fixture(page, "element.videoElement.controls"), false);
    assert.equal(await fixture(page, "element.canvasElement.hidden"), true);
    assert.equal(await page.locator("lux-player img[part=poster]").isVisible(), true);
    await update(page, { modes: { phase: "playing" } });
    assert.equal(await page.locator("lux-player img[part=poster]").isVisible(), false);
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

test("a UI is created with the layout and direction of the surface and disposed on detach", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.deepEqual(await fixture(page, "ui.options"), { layout: "desktop", rtl: false });
    assert.equal(await fixture(page, "element.ui === ui"), true);
    await fixture(page, "(element.setAttribute('lang', 'ar-XB'), 0)");
    assert.equal(await fixture(page, "globalThis.fixture.ui.options.rtl"), true);
    assert.equal(await fixture(page, "element.ui === globalThis.fixture.ui"), true);
    await fixture(page, "(globalThis.fixture.previous = ui, element.detachPlayer(), 0)");
    assert.equal(await page.evaluate(() => globalThis.fixture.previous.disposed), true);
    assert.equal(await fixture(page, "element.ui"), null);
    assert.equal(await page.getByRole("button", { name: "Play" }).count(), 0);
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: defaults, state: playing }, async (page) => {
    assert.equal((await fixture(page, "ui.options")).layout, "mobile");
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: { ...defaults, "ui.spatial_navigation": "off" }, state: playing }, async (page) => {
    assert.equal((await fixture(page, "ui.options")).layout, "mobile");
  });
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on" }, state: playing }, async (page) => {
    assert.equal((await fixture(page, "ui.options")).layout, "tv");
  });
});

test("a player without a UI module leaves the element working and reports the failure", async () => {
  const context = await browser.newContext();
  const page = await context.newPage();
  try {
    await page.goto(`${origin}/`);
    const result = await page.evaluate(async () => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { FakeMediaPlayer } = await import("/fake.mjs");
      defineLuxPlayer();
      document.body.innerHTML = "<lux-player id=\"p\" controls src=\"https://media.example/a.m3u8\"></lux-player>";
      const element = document.getElementById("p");
      const failures = [];
      element.addEventListener("uierror", (event) => failures.push(event.detail.error.name));
      const player = new FakeMediaPlayer();
      element.player = player;
      return { failures, src: player.src, ui: element.ui, buttons: element.shadowRoot.querySelectorAll(".leading > *, .trailing > *").length };
    });
    assert.equal(result.failures.length, 1);
    assert.equal(result.src, "https://media.example/a.m3u8");
    assert.equal(result.ui, null);
    assert.equal(result.buttons, 0);
  } finally {
    await context.close();
  }
});

test("player events are re-dispatched and a control click sends its intent", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.seen = [], ['play', 'pause', 'timeupdate'].forEach((type) => element.addEventListener(type, (event) => globalThis.seen.push([type, event.detail.type]))), 0)");
    await page.getByRole("button", { name: "Play" }).click();
    await fixture(page, "(player.emit('play'), player.emit('timeupdate'), player.emit('pause'), 0)");
    assert.deepEqual(await page.evaluate(() => globalThis.seen), [["play", "play"], ["timeupdate", "timeupdate"], ["pause", "pause"]]);
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }]]);
    assert.deepEqual(await fixture(page, "player.calls.filter(([name]) => name !== 'src').map(([name]) => name)"), []);
  });
});

test("controls come from the controls section and follow its state", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const names = () => page.evaluate(() => [...globalThis.fixture.element.shadowRoot.querySelectorAll(".leading > *, .trailing > *")]
      .filter((node) => !node.hidden).map((node) => node.getAttribute("data-control")));
    assert.deepEqual(await names(), ["play_pause", "mute", "volume", "settings", "fullscreen"]);
    assert.equal(await page.locator("lux-player [part~=settings-button]").getAttribute("aria-haspopup"), "menu");
    assert.equal(await page.locator("lux-player [part~=settings-button]").getAttribute("aria-expanded"), "false");
    assert.equal(await page.getByRole("button", { name: "Mute" }).getAttribute("aria-pressed"), "false");
    await update(page, { controlsOverrides: { playing: true, muted: true, volume: 0 } });
    await page.getByRole("button", { name: "Pause" }).waitFor();
    assert.equal(await page.getByRole("button", { name: "Mute" }).getAttribute("aria-pressed"), "true");
    assert.equal(await page.getByRole("slider", { name: "Volume" }).getAttribute("aria-valuetext"), "0%");
    assert.equal(await page.getByRole("slider", { name: "Volume" }).inputValue(), "0");
    await page.getByRole("button", { name: "Full screen" }).click();
    await page.getByRole("button", { name: "Mute" }).click();
    await page.locator("lux-player [part~=settings-button]").click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 6 }], ["ACTIVATE", { argument: 3 }], ["ACTIVATE", { argument: 5 }]]);
    await page.getByRole("slider", { name: "Volume" }).evaluate((node) => {
      node.value = "0.4";
      node.dispatchEvent(new Event("input", { bubbles: true }));
    });
    assert.deepEqual((await intents(page)).at(-1), ["SET_VOLUME", { value: 0.4 }]);
  });
});

test("a custom control is shown with its label and activates through ACTIVATE_CUSTOM", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate(async () => {
      const { controlsSection } = await import("/fake-ui.mjs");
      const section = controlsSection();
      section.items.push({
        control_id: 64, name: "share", kind: "custom", role: "button", slot: "trailing", visible: true, enabled: true,
        focusable: true, pressed: null, expanded: null, label_key: "control.share", icon_token: "icon.custom",
      });
      globalThis.fixture.ui.update({ controls: section });
    });
    const share = page.locator("lux-player [data-control=share]");
    assert.equal(await share.getAttribute("aria-label"), "control.share");
    assert.equal(await share.textContent(), "control.share");
    assert.equal(await share.isVisible(), true);
    await share.click();
    assert.deepEqual(await intents(page), [["ACTIVATE_CUSTOM", { argument: 64 }]]);
  });
});

test("the seek bar draws the sections and sends clicks and drags as intents", async () => {
  const sections = { position: 20_000_000, fraction: 0.2, elapsed: 20, total: 100, buffered: [[0, 50_000_000]] };
  await withPlayer({}, { settings: defaults, state: playing, sections }, async (page) => {
    await fixture(page, "(element.cueMarkers = [10, 30, 500], 0)");
    const seek = page.getByRole("slider", { name: "Seek" });
    assert.equal(await seek.evaluate((node) => node.max), "1");
    assert.equal(await seek.evaluate((node) => Number(node.value).toFixed(2)), "0.20");
    assert.equal(await seek.getAttribute("aria-valuetext"), "20 seconds of 100 seconds");
    assert.equal(await page.locator("lux-player [part=seekbar-buffered]").count(), 1);
    assert.equal(await page.locator("lux-player [part=seekbar-marker]").count(), 2);
    assert.equal(await page.locator("lux-player [part=seekbar-played]").evaluate((node) => node.style.width), "20%");
    assert.equal(await text(page, "[part=time]"), "0:20 / 1:40");

    const box = await page.locator("lux-player [part=seekbar]").boundingBox();
    const at = (fraction) => box.x + box.width * fraction;
    const y = box.y + box.height / 2;
    await page.mouse.click(at(0.64), y);
    let sent = await intents(page);
    assert.equal(sent.length, 1);
    assert.equal(sent[0][0], "SEEK_TO_FRACTION");
    assert.ok(Math.abs(sent[0][1].value - 0.64) < 0.02, JSON.stringify(sent));

    await clearCalls(page);
    await page.mouse.move(at(0.25), y);
    await page.mouse.down();
    await page.mouse.move(at(0.4), y);
    await page.mouse.move(at(0.5), y);
    await page.mouse.up();
    sent = await intents(page);
    assert.deepEqual(sent.map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_MOVE", "SCRUB_END"]);
    assert.ok(Math.abs(sent[0][1].value - 0.25) < 0.02);
    assert.ok(Math.abs(sent[2][1].value - 0.5) < 0.02);

    await update(page, { seek_bar: { scrub: { fraction: 0.5, position_us: 50_000_000 } } });
    assert.equal(await page.locator("lux-player [part=seekbar-played]").evaluate((node) => node.style.width), "50%");
    assert.equal(await text(page, "[part=time]"), "0:50 / 1:40");
  });
});

test("a pointer that is cancelled during a drag cancels the scrub", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const box = await page.locator("lux-player [part=seekbar]").boundingBox();
    const y = box.y + box.height / 2;
    await page.mouse.move(box.x + 10, y);
    await page.mouse.down();
    await page.mouse.move(box.x + 60, y);
    await page.locator("lux-player [part=seekbar]").dispatchEvent("pointercancel", { pointerId: 1 });
    assert.deepEqual((await intents(page)).map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_CANCEL"]);
  });
});

test("a live stream shows the live label and the value text from the machine", async () => {
  const sections = {
    live: true, position: 95_000_000, duration: 100_000_000,
    seekText: { key: "value.live", args: { behind_s: 5 } },
  };
  await withPlayer({}, { settings: defaults, state: { duration: Number.POSITIVE_INFINITY }, sections }, async (page) => {
    assert.equal(await text(page, "[part=time]"), "LIVE");
    assert.equal(await page.getByRole("slider", { name: "Seek" }).getAttribute("aria-valuetext"), "Live, 5 seconds behind");
  });
});

test("the seek bar moves every animation frame while playing without reading a section, and holds still when paused", async () => {
  await withPlayer({}, { settings: defaults, state: playing, sections: { rate: 1, phase: "playing", position: 0 } }, async (page) => {
    await fixture(page, "(ui.clock = null, 0)");
    await update(page, { seek_bar: { playhead: { position_us: 0, rate: 1, anchor_us: await page.evaluate(() => performance.now() * 1000) } } });
    const frames = () => page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    const width = () => page.locator("lux-player [part=seekbar-played]").evaluate((node) => Number.parseFloat(node.style.width));
    const reads = await fixture(page, "ui.sectionReads");
    const first = await width();
    await frames();
    const second = await width();
    await frames();
    const third = await width();
    assert.ok(second > first, `${first} ${second}`);
    assert.ok(third > second, `${second} ${third}`);
    assert.equal(await fixture(page, "ui.sectionReads"), reads);
    await update(page, { seek_bar: { playhead: { position_us: 5_000_000, rate: 0, anchor_us: 0 } } });
    await frames();
    const held = await width();
    await frames();
    await frames();
    assert.equal(await width(), held);
    assert.equal(held, 5);
  });
});

test("keys go through the shared map when shortcuts are on and unhandled keys keep their default", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(ui.handledKeys.delete('m'), globalThis.prevented = [], document.addEventListener('keydown', (event) => globalThis.prevented.push([event.key, event.defaultPrevented])), 0)");
    await page.locator("lux-player [part=root]").focus();
    for (const key of ["ArrowRight", "ArrowDown", "Space", "k", "m", "q"]) {
      await page.keyboard.press(key);
    }
    assert.deepEqual(await keys(page), ["ArrowRight", "ArrowDown", "Space", "k", "m", "q"]);
    assert.deepEqual(await page.evaluate(() => globalThis.prevented), [
      ["ArrowRight", true], ["ArrowDown", true], [" ", true], ["k", true], ["m", false], ["q", false],
    ]);
    assert.deepEqual(await intents(page), []);
  });
});

test("modifier keys are not passed to the machine", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("Control+l");
    await page.keyboard.press("Meta+k");
    await page.keyboard.press("Alt+ArrowLeft");
    assert.deepEqual(await keys(page), []);
  });
});

test("Space and Enter on a focused control press it once and do not reach the shortcut map", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.getByRole("button", { name: "Play" }).focus();
    await clearCalls(page);
    await page.keyboard.press("Space");
    await page.keyboard.press("Enter");
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }], ["ACTIVATE", { argument: 1 }]]);
    assert.deepEqual(await keys(page), []);
  });
});

test("disabling keyboard shortcuts leaves native control keys working", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.keyboard_shortcuts.enabled": false }, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("ArrowRight");
    await page.keyboard.press("m");
    await page.keyboard.press("k");
    assert.deepEqual(await keys(page), []);
    assert.deepEqual(await intents(page), []);
    await page.getByRole("button", { name: "Play" }).focus();
    await clearCalls(page);
    await page.keyboard.press("Space");
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }]]);
    await page.getByRole("slider", { name: "Seek" }).focus();
    await clearCalls(page);
    await page.keyboard.press("ArrowRight");
    await page.keyboard.press("ArrowLeft");
    await page.keyboard.press("Home");
    await page.keyboard.press("End");
    assert.deepEqual(await intents(page), [
      ["SEEK_STEPS", { argument: 1 }], ["SEEK_STEPS", { argument: -1 }],
      ["SEEK_TO_FRACTION", { value: 0 }], ["SEEK_TO_FRACTION", { value: 1 }],
    ]);
    await page.getByRole("slider", { name: "Volume" }).focus();
    await clearCalls(page);
    await page.keyboard.press("ArrowLeft");
    await page.keyboard.press("ArrowUp");
    assert.deepEqual(await intents(page), [["VOLUME_STEPS", { argument: -1 }], ["VOLUME_STEPS", { argument: 1 }]]);
  });
});

test("on the tv layout the arrow keys navigate and Enter activates even with shortcuts off", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on", "ui.keyboard_shortcuts.enabled": false }, state: playing }, async (page) => {
    await page.locator("lux-player [part=root]").focus();
    for (const key of ["ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight", "Enter"]) {
      await page.keyboard.press(key);
    }
    assert.deepEqual(await intents(page), [
      ["NAVIGATE", { argument: 0 }], ["NAVIGATE", { argument: 1 }], ["NAVIGATE", { argument: 2 }], ["NAVIGATE", { argument: 3 }],
      ["ACTIVATE_FOCUSED", {}],
    ]);
  });
});

test("DOM focus follows the focus section and a keyboard focus change is reported to the machine", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const active = () => page.evaluate(() => globalThis.fixture.element.shadowRoot.activeElement?.getAttribute("data-control") ?? null);
    await update(page, { focus: { target: "mute" } });
    assert.equal(await active(), "mute");
    await update(page, { focus: { target: "seek_bar" } });
    assert.equal(await active(), "seek_bar");
    assert.deepEqual(await intents(page), []);
    await update(page, { focus: { target: null } });
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("Tab");
    assert.equal(await active(), "seek_bar");
    assert.deepEqual(await intents(page), [["FOCUS_CONTROL", { argument: 2 }]]);
    await page.keyboard.press("Tab");
    assert.equal(await active(), "play_pause");
    assert.deepEqual((await intents(page)).at(-1), ["FOCUS_CONTROL", { argument: 1 }]);
  });
});

test("a mouse click focuses a control without telling the machine", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.getByRole("button", { name: "Mute" }).click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 3 }]]);
  });
});

test("Tab goes to the machine only while the chrome is hidden", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await update(page, { modes: { chrome_visible: false } });
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("Tab");
    assert.deepEqual(await keys(page), ["Tab"]);
    await update(page, { modes: { chrome_visible: true } });
    await clearCalls(page);
    await page.keyboard.press("Tab");
    assert.deepEqual(await keys(page), []);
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
    assert.ok(names.length >= 8);
    assert.ok(names.every((name) => typeof name === "string" && name.length > 0), JSON.stringify(names));
    const snapshot = await page.locator("lux-player").ariaSnapshot();
    assert.match(snapshot, /group "Media player"/);
    assert.match(snapshot, /button "Play"/);
    assert.match(snapshot, /slider "Seek"/);
    assert.match(snapshot, /slider "Volume"/);
  });
});

test("announcements are spoken once, politely or assertively", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await update(page, { announcements: { queue: [{ sequence: 1, key: "announce.play", args: {}, politeness: "polite" }] } });
    assert.equal(await page.locator("lux-player [aria-live=polite]").textContent(), "Playing");
    await fixture(page, "(element.shadowRoot.querySelector('[aria-live=polite]').textContent = 'spoken', 0)");
    await update(page, { announcements: { queue: [{ sequence: 1, key: "announce.play", args: {}, politeness: "polite" }] } });
    assert.equal(await page.locator("lux-player [aria-live=polite]").textContent(), "spoken");
    await update(page, { announcements: { queue: [{ sequence: 2, key: "announce.error", args: { code: 4001 }, politeness: "assertive" }] } });
    assert.equal(await page.locator("lux-player [aria-live=assertive]").textContent(), "Playback error 4001");
    assert.equal(await page.locator("lux-player [aria-live=polite]").textContent(), "spoken");
  });
});

test("the settings menu renders the menu section with nested levels and sends picks", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const root = {
      id: "", label_key: "", kind: "choice", selected: false, children: [
        {
          id: "audio", label_key: "menu.audio", kind: "submenu", selected: false, children: [
            { id: "audio:1", label_key: "menu.literal", label_args: { text: "English" }, kind: "choice", selected: true, children: [] },
            { id: "audio:2", label_key: "menu.literal", label_args: { text: "Deutsch" }, kind: "choice", selected: false, children: [] },
          ],
        },
        {
          id: "quality", label_key: "menu.quality", kind: "submenu", selected: false, children: [
            { id: "quality:auto", label_key: "menu.quality.auto", kind: "choice", selected: true, children: [] },
          ],
        },
        { id: "captions", label_key: "menu.literal", label_args: { text: "Captions" }, kind: "toggle", selected: true, children: [] },
      ],
    };
    assert.equal(await page.getByRole("menu").count(), 0);
    await update(page, { menu: { open: true, path: [], highlighted: 1, root }, controlsOverrides: { menuOpen: true } });
    assert.equal(await page.getByRole("menu").count(), 1);
    assert.equal(await page.getByRole("menu").getAttribute("aria-label"), "Settings");
    assert.deepEqual(await page.getByRole("menuitem").allTextContents(), ["Audio", "Quality"]);
    assert.equal(await page.getByRole("menuitemcheckbox", { name: "Captions" }).getAttribute("aria-checked"), "true");
    assert.equal(await page.getByRole("menuitem", { name: "Audio" }).getAttribute("aria-haspopup"), "menu");
    assert.equal(await page.locator("lux-player [part~=settings-button]").getAttribute("aria-expanded"), "true");
    assert.equal(await fixture(page, "element.shadowRoot.activeElement.textContent"), "Quality");
    await page.getByRole("menuitem", { name: "Audio" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 0 }]);

    await update(page, { menu: { open: true, path: [0], highlighted: 0, root } });
    assert.deepEqual(await page.getByRole("menuitemradio").allTextContents(), ["English", "Deutsch"]);
    assert.equal(await page.getByRole("menuitemradio", { name: "English" }).getAttribute("aria-checked"), "true");
    assert.equal(await page.getByRole("menuitemradio", { name: "Deutsch" }).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menu").getAttribute("aria-label"), "Audio");
    assert.equal(await fixture(page, "element.shadowRoot.activeElement.textContent"), "English");
    await page.getByRole("menuitemradio", { name: "Deutsch" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);
    await page.getByRole("button", { name: /Audio/ }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_BACK", {}]);

    await update(page, { focus: { target: "settings" }, menu: { open: false, path: [], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu").count(), 0);
    assert.equal(await fixture(page, "element.shadowRoot.activeElement.getAttribute('data-control')"), "settings");
  });
});

test("a menu label with an unknown key falls back to the key", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const root = {
      id: "", label_key: "", kind: "choice", selected: false, children: [
        { id: "x", label_key: "menu.unknown_entry", kind: "choice", selected: false, children: [] },
      ],
    };
    await update(page, { menu: { open: true, path: [], highlighted: 0, root } });
    assert.deepEqual(await page.getByRole("menuitemradio").allTextContents(), ["menu.unknown_entry"]);
  });
});

test("a click on the surface closes an open menu instead of toggling playback", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const root = {
      id: "", label_key: "", kind: "choice", selected: false, children: [
        { id: "quality", label_key: "menu.quality", kind: "submenu", selected: false, children: [] },
      ],
    };
    await update(page, { menu: { open: true, path: [], highlighted: 0, root } });
    await page.locator("lux-player [part=surface]").click({ position: { x: 20, y: 20 } });
    assert.deepEqual(await intents(page), [["BACK", {}]]);
  });
});

test("captions and speed choices come from the shared settings menu", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const root = {
      id: "", label_key: "", kind: "choice", selected: false, children: [
        {
          id: "captions", label_key: "menu.captions", kind: "submenu", selected: false, children: [
            { id: "captions:off", label_key: "menu.captions.off", kind: "choice", selected: true, children: [] },
            { id: "captions:track:en", label_key: "menu.literal", label_args: { text: "English" }, kind: "choice", selected: false, children: [] },
          ],
        },
        {
          id: "speed", label_key: "menu.speed", kind: "submenu", selected: false, children: [
            { id: "speed:1", label_key: "menu.speed.normal", kind: "choice", selected: true, children: [] },
            { id: "speed:1.5", label_key: "menu.literal", label_args: { text: "1.5×" }, kind: "choice", selected: false, children: [] },
          ],
        },
      ],
    };
    assert.equal(await page.locator("[part~=captions-button], [part~=speed-button], [part~=chrome-menu]").count(), 0);

    await update(page, { menu: { open: true, path: [], highlighted: 0, root } });
    assert.deepEqual(await page.getByRole("menuitem").allTextContents(), ["Captions", "Speed"]);
    await page.getByRole("menuitem", { name: "Captions" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 0 }]);

    await update(page, { menu: { open: true, path: [0], highlighted: 0, root } });
    assert.equal(await page.getByRole("menuitemradio", { name: "Off" }).getAttribute("aria-checked"), "true");
    await fixture(page, "(element.labels = { captions: 'Subtitles', captionsOff: 'None', speed: 'Playback speed' }, 0)");
    assert.equal(await page.getByRole("menu", { name: "Subtitles" }).count(), 1);
    assert.equal(await page.getByRole("menuitemradio", { name: "None" }).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "English" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);

    await update(page, { menu: { open: true, path: [1], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu", { name: "Playback speed" }).count(), 1);
    assert.equal(await page.getByRole("menuitemradio", { name: "Normal" }).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "1.5×" }).press("Space");
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);
    assert.equal(await fixture(page, "player.playbackRate"), 1);

    await fixture(page, "(element.labels = {}, 0)");
    await update(page, { menu: { open: true, path: [0], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu", { name: "Captions" }).count(), 1);
    await fixture(page, "(element.lang = 'ru', 0)");
    assert.equal(await page.getByRole("menu", { name: "Субтитры" }).count(), 1);
    await fixture(page, "(element.labels = { captions: 'Captions' }, 0)");
    assert.equal(await page.getByRole("menu", { name: "Captions" }).count(), 1);
  });
});

test("the caption shortcut goes to the shared UI without changing track mode locally", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 0 }], player.emit('loadedmetadata'), 0)");
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("c");
    await page.keyboard.press("Shift+C");
    assert.deepEqual(await keys(page), ["c", "Shift", "c"]);
    assert.equal(await fixture(page, "player.tracks[0].mode"), 0);
  });
});

const captionDocument = {
  version: 1, showing: 1, safe_area: { inset_percent: 0 }, avoid_controls: true,
  preferences: {
    enabled: null, font_family: null, font_size_scale: null, text_color: null, text_opacity: null,
    background_color: null, background_opacity: null, window_color: null, window_opacity: null,
    edge_style: null, position_offset_percent: null,
  },
  cues: [{
    id: "1", start_us: 0, end_us: 5000000, region: null, writing_mode: "horizontal", direction: "ltr",
    text_align: "centre", placement: "flow",
    box: {
      horizontal: { from: "start", anchor: "centre", unit: "percent", offset: 50, extent: 100 },
      vertical: { from: "end", anchor: "end", unit: "lines", offset: 0, extent: null },
    },
    fade_in_us: 0, fade_out_us: 0, ruby: null,
    runs: [{
      text: "Hello", voice: "", language: "", classes: [], bold: false, italic: false, underline: false,
      font_family: null, font_size: 0, colour: null,
    }],
  }],
  bitmap_cues: [],
};

test("the captions layer paints cues only while a text track is showing and keeps them clear of the controls", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate((document) => {
      const calls = { take: 0, read: 0 };
      globalThis.captionCalls = calls;
      globalThis.fixture.element.captionsFactory = () => ({
        take: () => {
          calls.take += 1;
          return { changed: true, version: 1, showing: 1, cueCount: 1 };
        },
        read: () => {
          calls.read += 1;
          return document;
        },
      });
    }, captionDocument);
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 0 }], player.emit('loadedmetadata'), 0)");
    const cue = page.locator("lux-player [data-caption-cue]");
    assert.equal(await cue.count(), 0);
    assert.deepEqual(await page.evaluate(() => globalThis.captionCalls), { take: 0, read: 0 });
    await fixture(page, "(player.tracks[0].mode = 2)");
    await update(page, { menu: {} });
    await cue.waitFor({ state: "attached" });
    assert.equal(await cue.textContent(), "Hello");
    const geometry = () => page.evaluate(() => {
      const root = globalThis.fixture.element.shadowRoot;
      return {
        cue: root.querySelector("[data-caption-cue]").getBoundingClientRect().bottom,
        controls: root.querySelector("[part=controls]").getBoundingClientRect().top,
        layer: root.querySelector("[part=captions]").getBoundingClientRect().bottom,
      };
    });
    await update(page, { modes: { chrome_visible: true } });
    await page.waitForFunction(() => {
      const root = globalThis.fixture.element.shadowRoot;
      return root.querySelector("[data-caption-cue]").getBoundingClientRect().bottom <=
        root.querySelector("[part=controls]").getBoundingClientRect().top + 1;
    });
    const raised = await geometry();
    assert.ok(raised.cue <= raised.controls + 1);
    await update(page, { modes: { chrome_visible: false } });
    await page.waitForFunction(() => {
      const root = globalThis.fixture.element.shadowRoot;
      const cue = root.querySelector("[data-caption-cue]").getBoundingClientRect().bottom;
      return Math.abs(cue - root.querySelector("[part=captions]").getBoundingClientRect().bottom) <= 1;
    });
    await fixture(page, "(player.tracks[0].mode = 0)");
    await update(page, { menu: {} });
    await cue.waitFor({ state: "detached" });
    const idle = await page.evaluate(() => ({ ...globalThis.captionCalls }));
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    assert.deepEqual(await page.evaluate(() => ({ ...globalThis.captionCalls })), idle);
  });
});

test("picture-in-picture suspension and detaching the player stop the captions layer", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate((document) => {
      globalThis.fixture.element.captionsFactory = () => ({
        take: () => ({ changed: true, version: 1, showing: 1, cueCount: 1 }),
        read: () => document,
      });
    }, captionDocument);
    await fixture(page, "(player.tracks = [{ id: 'en', kind: 0, label: 'English', language: 'en', mode: 2 }], player.emit('loadedmetadata'), 0)");
    const cue = page.locator("lux-player [data-caption-cue]");
    await cue.waitFor({ state: "attached" });
    await update(page, { modes: { pip: { suspended: true, held: false, restore: "inline", captions_mirrored: false } } });
    await cue.waitFor({ state: "detached" });
    await update(page, { modes: { pip: { suspended: false, held: false, restore: "inline", captions_mirrored: false } } });
    await cue.waitFor({ state: "attached" });
    assert.equal(await fixture(page, "element.captionLayer !== null"), true);
    await fixture(page, "(element.detachPlayer(), 0)");
    assert.equal(await fixture(page, "element.captionLayer"), null);
    assert.equal(await cue.count(), 0);
  });
});

test("the statistics overlay lists engine statistics and integrator extras", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.locator("lux-player [part=stats]").isVisible(), false);
    await page.getByRole("button", { name: "Statistics" }).click();
    assert.equal(await page.getByRole("button", { name: "Statistics" }).getAttribute("aria-pressed"), "true");
    await fixture(page, "(element.statsExtras = { 'Output path': 'mse', 'WASM variant': 'single' }, 0)");
    const stats = await page.locator("lux-player [part=stats]").innerText();
    assert.match(stats, /Dropped frames\s+3/);
    assert.match(stats, /Bitrate \(kbit\/s\)\s+1200/);
    assert.match(stats, /Rendition switches\s+2/);
    assert.match(stats, /Display\s+1280×720/);
    assert.match(stats, /Capped at\s+720p \(display\)/);
    assert.match(stats, /Output path\s+mse/);
    assert.match(stats, /WASM variant\s+single/);
    await page.getByRole("button", { name: "Statistics" }).click();
    assert.equal(await page.locator("lux-player [part=stats]").isVisible(), false);
  });
});

test("the spinner and the error panel come from the modes section", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const spinner = page.locator("lux-player [part=spinner]");
    const panel = page.locator("lux-player [part=error]");
    await update(page, { modes: { phase: "buffering", spinner: false } });
    assert.equal(await spinner.isVisible(), false);
    await update(page, { modes: { phase: "buffering", spinner: true } });
    assert.equal(await spinner.isVisible(), true);
    await update(page, { modes: { phase: "playing", spinner: false } });
    assert.equal(await spinner.isVisible(), false);
    assert.equal(await panel.isVisible(), false);
    await update(page, { modes: { phase: "error", error: { code: 1001, retryable: true } } });
    assert.match(await panel.innerText(), /Playback error\s+Network error 1001\./);
    await update(page, { modes: { phase: "error", error: { code: 4003, retryable: false } } });
    assert.match(await panel.innerText(), /Decoder error 4003\./);
    await update(page, { modes: { phase: "error", error: { code: 8001, retryable: false } } });
    assert.match(await panel.innerText(), /Playback stopped\. Error 8001\./);
    await update(page, { modes: { phase: "idle", error: null } });
    assert.equal(await panel.isVisible(), false);
  });
});

test("an engine fault shows the error panel and survives a stale modes section", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const panel = page.locator("lux-player [part=error]");
    assert.equal(await panel.isVisible(), false);
    await fixture(page, `(player.faulted = true, player.dispatchEvent(new CustomEvent("error", {
      detail: { type: "error", sequence: 0n, currentTime: NaN, duration: NaN, error: { code: 3, luxCode: 8003 } }
    })), 0)`);
    assert.match(await panel.innerText(), /Playback stopped\. Error 8003\./);
    await update(page, { modes: { phase: "playing", spinner: true, error: null } });
    assert.match(await panel.innerText(), /Playback stopped\. Error 8003\./);
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), false);
  });
});

test("chrome visibility, picture-in-picture suspension and the ad band come from the modes section", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const controls = page.locator("lux-player [part=controls]");
    const hidden = () => page.evaluate(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    await update(page, { modes: { chrome_visible: false } });
    await page.waitForFunction(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    assert.equal(await controls.isVisible(), false);
    await update(page, { modes: { chrome_visible: true } });
    assert.equal(await hidden(), false);
    await update(page, { modes: { pip: { suspended: true, held: false, restore: "inline", captions_mirrored: false } } });
    await page.waitForFunction(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector("[part=controls]")).visibility === "hidden");
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.root').hasAttribute('data-pip-suspended')"), true);
    await update(page, { modes: { pip: { suspended: false, held: false, restore: "inline", captions_mirrored: false } } });
    assert.equal(await hidden(), false);
    const ad = { active: true, owner: "ui", skip: "waiting", phase: "playing", provider_owns_skip: false, show_countdown: true, show_pod_position: true, countdown_seconds: 3, pod_index: 1, pod_size: 2 };
    await update(page, { modes: { ad } });
    assert.match(await text(page, "[part=ad-band]"), /Ad 1 of 2\s*Skip in 3 seconds/);
    await update(page, { modes: { ad: { ...ad, active: false } } });
    assert.equal(await page.locator("lux-player [part=ad-band]").isVisible(), false);
  });
});

test("no timer is created for any interface behaviour", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate(() => {
      globalThis.timers = [];
      for (const name of ["setTimeout", "setInterval"]) {
        const original = globalThis[name];
        globalThis[name] = (...args) => {
          globalThis.timers.push(name);
          return original(...args);
        };
      }
    });
    await page.locator("lux-player [part=root]").hover();
    await page.mouse.move(30, 30);
    await page.mouse.move(60, 60);
    await page.getByRole("button", { name: "Play" }).click();
    await page.keyboard.press("ArrowRight");
    await update(page, { modes: { chrome_visible: false } });
    await update(page, { modes: { chrome_visible: true, spinner: true } });
    await fixture(page, "(player.emit('timeupdate'), player.emit('pause'), 0)");
    assert.deepEqual(await page.evaluate(() => globalThis.timers), []);
  });
});

test("pointer input over the player sends activity and pins the controls", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.locator("lux-player [part=surface]").hover({ position: { x: 20, y: 20 } });
    assert.ok((await rawIntents(page)).some(([kind]) => kind === "POINTER_ACTIVITY"));
    await clearCalls(page);
    await page.getByRole("button", { name: "Play" }).hover();
    const sent = (await rawIntents(page)).map(([kind]) => kind);
    assert.ok(sent.includes("POINTER_ENTERED"), JSON.stringify(sent));
    await clearCalls(page);
    await page.locator("lux-player [part=surface]").hover({ position: { x: 20, y: 20 } });
    assert.ok((await rawIntents(page)).some(([kind]) => kind === "POINTER_LEFT"));
  });
});

test("a click on the surface toggles playback with a fine pointer and the controls on a touch device", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.locator("lux-player [part=surface]").click({ position: { x: 20, y: 20 } });
    assert.ok((await intents(page)).some(([kind]) => kind === "TOGGLE_PLAY"));
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: defaults, state: playing }, async (page) => {
    await page.getByRole("button", { name: "Play" }).tap();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }]]);
    await clearCalls(page);
    await page.locator("lux-player [part=surface]").tap({ position: { x: 100, y: 60 } });
    assert.deepEqual(await intents(page), [["TOGGLE_CONTROLS", {}]]);
    await page.evaluate(() => document.documentElement.setAttribute("data-lux-density", "phone"));
    const box = await page.getByRole("button", { name: "Play" }).boundingBox();
    assert.ok(box.width >= 47.9 && box.height >= 47.9, JSON.stringify(box));
  });
});

test("a presentation request enters fullscreen from the gesture and the change is reported", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.effects = [], element.addEventListener('uieffect', (event) => globalThis.effects.push(event.detail.kind)), 0)");
    await page.getByRole("button", { name: "Full screen" }).evaluate((node) => {
      node.addEventListener("click", () => globalThis.fixture.ui.emitEffect({ kind: 0, sequence: 1, presentation: 1, enabled: false, text: "" }), { once: true });
    });
    await page.getByRole("button", { name: "Full screen" }).click();
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.deepEqual(await page.evaluate(() => globalThis.effects), [0]);
    await fixture(page, "(ui.emitEffect({ kind: 0, sequence: 2, presentation: 0, enabled: false, text: '' }), 0)");
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
  });
});

test("a presentation request that the browser refuses reports the unchanged mode and other effects are forwarded", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.effects = [], element.requestFullscreen = () => Promise.reject(new Error('denied')), element.addEventListener('uieffect', (event) => globalThis.effects.push(event.detail)), 0)");
    await fixture(page, "(ui.emitEffect({ kind: 0, sequence: 1, presentation: 1, enabled: false, text: '' }), ui.emitEffect({ kind: 2, sequence: 2, presentation: 0, enabled: false, text: 'share' }), 0)");
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation"));
    assert.deepEqual(await fixture(page, "ui.calls.filter((call) => call[0] === 'presentation')"), [["presentation", "INLINE"]]);
    assert.deepEqual((await page.evaluate(() => globalThis.effects)).map((effect) => [effect.kind, effect.text]), [[0, ""], [2, "share"]]);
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
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('[part=bar]').getAttribute('dir')"), "ltr");
    assert.match(await page.locator("lux-player [part~=play-button]").getAttribute("aria-label"), /^\[.*\]$/);
  });
});

test("replacing the UI factory recreates the UI and detaching stops event handling", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(globalThis.fixture.first = ui, element.uiFactory = (target, options) => (globalThis.fixture.ui = new (globalThis.fixture.ui.constructor)(target, options)), 0)");
    assert.equal(await page.evaluate(() => globalThis.fixture.first.disposed), true);
    assert.equal(await page.evaluate(() => globalThis.fixture.ui !== globalThis.fixture.first), true);
    assert.equal(await page.getByRole("button", { name: "Play" }).count(), 1);
    await fixture(page, "(globalThis.seen = 0, element.addEventListener('pause', () => { globalThis.seen += 1; }), element.detachPlayer(), player.emit('pause'), 0)");
    assert.equal(await page.evaluate(() => globalThis.seen), 0);
    assert.equal(await fixture(page, "element.player"), null);
  });
});

const iphone = {
  viewport: { width: 390, height: 844 },
  deviceScaleFactor: 3,
  isMobile: true,
  hasTouch: true,
  userAgent: "Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Mobile/15E148 Safari/604.1",
};

const iphoneSafari = () => {
  Object.defineProperty(Document.prototype, "fullscreenEnabled", { get: () => false, configurable: true });
  Object.defineProperty(Document.prototype, "webkitFullscreenEnabled", { get: () => false, configurable: true });
  HTMLVideoElement.prototype.webkitEnterFullscreen = function webkitEnterFullscreen() {};
};

const noFullscreen = () => {
  Object.defineProperty(Document.prototype, "fullscreenEnabled", { get: () => false, configurable: true });
  Object.defineProperty(Document.prototype, "webkitFullscreenEnabled", { get: () => false, configurable: true });
  delete HTMLVideoElement.prototype.webkitEnterFullscreen;
};

const orientationLock = () => {
  window.orientationCalls = [];
  Object.defineProperty(screen.orientation, "lock", {
    value: (type) => {
      window.orientationCalls.push(["lock", type]);
      return Promise.resolve();
    },
    configurable: true,
  });
  Object.defineProperty(screen.orientation, "unlock", {
    value: () => {
      window.orientationCalls.push(["unlock"]);
    },
    configurable: true,
  });
};

const presentationEffect = (presentation, sequence) => fixtureEffect(presentation, sequence);
function fixtureEffect(presentation, sequence) {
  return `(ui.emitEffect({ kind: 0, sequence: ${sequence}, presentation: ${presentation}, enabled: false, text: '' }), 0)`;
}
const reported = (page) => fixture(page, "ui.calls.filter((call) => call[0] === 'presentation').map((call) => call[1])");
const recordResizes = (page) => fixture(page, "(globalThis.resizes = [], element.addEventListener('presentationresize', (event) => globalThis.resizes.push(event.detail)), 0)");
const viewportSize = (page) => page.evaluate(() => ({ width: window.innerWidth, height: window.innerHeight }));
const frameBox = (page) => fixture(page, "(() => { const box = element.shadowRoot.querySelector('.frame').getBoundingClientRect(); return { x: box.x, y: box.y, width: box.width, height: box.height }; })()");

test("element fullscreen is the automatic mode in a browser that has the API and raises one resize per transition", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await fixture(page, "element.fullscreenMode"), "element");
    await recordResizes(page);
    await page.getByRole("button", { name: "Full screen" }).evaluate((node) => {
      node.addEventListener("click", () => globalThis.fixture.ui.emitEffect({ kind: 0, sequence: 1, presentation: 1, enabled: false, text: "" }), { once: true });
    });
    await page.getByRole("button", { name: "Full screen" }).click();
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await page.waitForFunction(() => globalThis.resizes.length === 1);
    const entered = (await page.evaluate(() => globalThis.resizes))[0];
    assert.equal(entered.presentation, "fullscreen");
    assert.equal(entered.fullscreenMode, "element");
    assert.deepEqual([entered.width, entered.height], [800, 600]);
    const controls = await page.locator("lux-player [part=controls]").boundingBox();
    assert.ok(controls.y + controls.height <= 600 && controls.y + controls.height > 500, JSON.stringify(controls));
    assert.equal(await page.locator("lux-player [part=controls]").isVisible(), true);
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => globalThis.resizes.length === 2);
    assert.equal((await page.evaluate(() => globalThis.resizes))[1].presentation, "inline");
    assert.equal((await page.evaluate(() => globalThis.resizes))[1].width, 640);
    assert.deepEqual(await reported(page), ["FULLSCREEN", "INLINE"]);
  });
});

test("pseudo-fullscreen covers the viewport in the top layer, keeps the controls and restores the page on exit", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await page.evaluate(() => {
      document.documentElement.style.overflow = "scroll";
    });
    assert.equal(await fixture(page, "element.fullscreenMode"), "pseudo");
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').getAttribute('role')"), "presentation");
    await recordResizes(page);
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.resizes.length === 1);
    assert.deepEqual(await reported(page), ["FULLSCREEN"]);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').open"), true);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').matches(':modal')"), true);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').getAttribute('role')"), "dialog");
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "hidden");
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, ...(await viewportSize(page)) });
    const resize = (await page.evaluate(() => globalThis.resizes))[0];
    assert.deepEqual([resize.presentation, resize.fullscreenMode, resize.width, resize.height], ["fullscreen", "pseudo", 700, 500]);
    const controls = await page.locator("lux-player [part=controls]").boundingBox();
    assert.ok(controls.y + controls.height <= 500 && controls.y > 250, JSON.stringify(controls));
    assert.equal(await page.locator("lux-player [part=controls]").isVisible(), true);
    assert.equal(await page.evaluate(() => document.fullscreenElement), null);
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => globalThis.resizes.length === 2);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').open"), false);
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "scroll");
    assert.equal((await page.evaluate(() => globalThis.resizes))[1].width, 640);
    assert.deepEqual(await reported(page), ["FULLSCREEN", "INLINE"]);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').getAttribute('role')"), "presentation");
  });
});

test("pseudo-fullscreen ends when the browser closes the dialog on its own", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    await fixture(page, "(element.shadowRoot.querySelector('.frame').close(), 0)");
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').open"), false);
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "");
  });
});

test("the playing video keeps its state while the player enters and leaves pseudo-fullscreen", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await fixture(page, "(globalThis.removed = 0, element.videoElement.addEventListener('emptied', () => { globalThis.removed += 1; }), element.videoElement.setAttribute('data-keep', 'yes'), 0)");
    await fixture(page, fixtureEffect(1, 1));
    await fixture(page, fixtureEffect(0, 2));
    assert.equal(await fixture(page, "element.videoElement.isConnected && element.videoElement.getAttribute('data-keep')"), "yes");
    assert.equal(await page.evaluate(() => globalThis.removed), 0);
  });
});

test("an iPhone without element fullscreen gets pseudo-fullscreen and a rotate hint in portrait", async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: iphoneSafari }, async (page) => {
    assert.equal(await fixture(page, "element.fullscreenMode"), "pseudo");
    assert.equal(await page.getByRole("button", { name: "Full screen" }).isVisible(), true);
    assert.equal(await page.locator("lux-player [part=rotate-hint]").isHidden(), true);
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, width: 390, height: 844 });
    assert.equal(await page.locator("lux-player [part=rotate-hint]").isVisible(), true);
    assert.match(await page.locator("lux-player [part=rotate-hint]").textContent(), /Rotate your device/);
    await page.setViewportSize({ width: 844, height: 390 });
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, width: 844, height: 390 });
    await page.setViewportSize({ width: 390, height: 844 });
    await page.waitForFunction(() => !globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.frame').open"), false);
  });
});

test("the rotate hint text can be replaced", async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: iphoneSafari }, async (page) => {
    await fixture(page, "(element.labels = { rotateHint: 'Turn the phone' }, 0)");
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.equal(await page.locator("lux-player [part=rotate-hint]").textContent(), "Turn the phone");
  });
});

test("native video fullscreen is opt in and an ad break falls back to the automatic mode", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "native_video" }, state: playing, init: iphoneSafari };
  await withPlayer(iphone, config, async (page) => {
    assert.equal(await fixture(page, "element.fullscreenMode"), "native-video");
    await fixture(page, "(globalThis.entered = 0, element.videoElement.webkitEnterFullscreen = () => { globalThis.entered += 1; element.videoElement.dispatchEvent(new Event('webkitbeginfullscreen')); }, element.videoElement.webkitExitFullscreen = () => element.videoElement.dispatchEvent(new Event('webkitendfullscreen')), 0)");
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.equal(await page.evaluate(() => globalThis.entered), 1);
    assert.equal(await fixture(page, "element.fullscreenMode"), "native-video");
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
    await update(page, { modes: { ad: { active: true, owner: "ui", skip: "not_skippable", phase: "playing", provider_owns_skip: false, show_countdown: true, show_pod_position: true, countdown_seconds: 0, pod_index: 0, pod_size: 0 } } });
    assert.equal(await fixture(page, "element.fullscreenMode"), "pseudo");
  });
});

test("the fullscreen control is hidden where no fullscreen exists", async () => {
  await withPlayer({}, { settings: defaults, state: playing, init: noFullscreen }, async (page) => {
    assert.equal(await fixture(page, "element.fullscreenMode"), null);
    assert.equal(await page.locator("lux-player [part~=fullscreen-button]").count(), 1);
    assert.equal(await page.locator("lux-player [part~=fullscreen-button]").isHidden(), true);
    await assert.rejects(page.evaluate(() => globalThis.fixture.element.requestFullscreen()), /Fullscreen is not available/);
  });
});

test("the landscape lock is applied in element fullscreen and released on exit", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.lock_orientation": "landscape" }, state: playing, init: orientationLock };
  await withPlayer({ viewport: { width: 800, height: 600 } }, config, async (page) => {
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await page.waitForFunction(() => globalThis.orientationCalls.length === 1);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), [["lock", "landscape"]]);
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => globalThis.orientationCalls.length === 2);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), [["lock", "landscape"], ["unlock"]]);
  });
});

test("no orientation lock is requested by default", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing, init: orientationLock }, async (page) => {
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => document.fullscreenElement === null);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), []);
  });
});

const streamVideo = () => {
  const attach = () => {
    const canvas = document.createElement("canvas");
    canvas.width = 64;
    canvas.height = 48;
    canvas.getContext("2d").fillRect(0, 0, 32, 24);
    return canvas.captureStream(5);
  };
  window.streamForVideo = attach;
};

async function playStream(page) {
  await fixture(page, "(element.videoElement.muted = true, element.videoElement.srcObject = window.streamForVideo(), element.videoElement.play())");
  await page.waitForFunction(() => globalThis.fixture.element.videoElement.readyState >= 2);
}

test("the picture-in-picture button enters and leaves picture-in-picture on the video and suspends nothing it should not", async () => {
  await withPlayer({}, { settings: defaults, state: playing, init: streamVideo }, async (page) => {
    await playStream(page);
    assert.equal(await fixture(page, "element.videoElement.disablePictureInPicture"), false);
    const button = page.locator("lux-player [part~=pip-button]");
    assert.equal(await button.isVisible(), true);
    assert.equal(await button.getAttribute("aria-label"), "Picture in picture");
    assert.equal(await button.getAttribute("aria-pressed"), "false");
    await clearCalls(page);
    await button.click();
    assert.deepEqual(await intents(page), [["TOGGLE_PIP", {}]]);
    await fixture(page, fixtureEffect(2, 1));
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === globalThis.fixture.element.videoElement);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "PICTURE_IN_PICTURE"));
    assert.equal(await button.getAttribute("aria-pressed"), "true");
    await fixture(page, fixtureEffect(0, 2));
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === null);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.filter((call) => call[0] === "presentation").at(-1)[1] === "INLINE");
    assert.equal(await button.getAttribute("aria-pressed"), "false");
  });
});

test("picture-in-picture entered from fullscreen is reported once and a fullscreen request leaves it first", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing, init: streamVideo }, async (page) => {
    await playStream(page);
    await fixture(page, fixtureEffect(2, 1));
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement !== null);
    await fixture(page, fixtureEffect(1, 2));
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === null);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    assert.equal((await reported(page)).at(-1), "FULLSCREEN");
  });
});

test("the picture-in-picture button is hidden when the setting turns it off or the browser lacks the API", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.pip.enabled": false }, state: playing, init: streamVideo }, async (page) => {
    assert.equal(await page.locator("lux-player [part~=pip-button]").isHidden(), true);
    assert.equal(await fixture(page, "element.videoElement.disablePictureInPicture"), true);
  });
  const unsupported = () => {
    Object.defineProperty(Document.prototype, "pictureInPictureEnabled", { get: () => false, configurable: true });
  };
  await withPlayer({}, { settings: defaults, state: playing, init: unsupported }, async (page) => {
    assert.equal(await page.locator("lux-player [part~=pip-button]").isHidden(), true);
  });
});

test("a picture-in-picture request the browser refuses reports the unchanged mode", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, "(element.videoElement.requestPictureInPicture = () => Promise.reject(new DOMException('no', 'NotAllowedError')), 0)");
    await fixture(page, fixtureEffect(2, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation"));
    assert.deepEqual(await reported(page), ["INLINE"]);
  });
});

test("automatic picture-in-picture sends background intents and registers the media session action", async () => {
  const init = () => {
    window.sessionHandlers = new Map();
    Object.defineProperty(navigator.mediaSession, "setActionHandler", {
      value: (name, handler) => window.sessionHandlers.set(name, handler),
      configurable: true,
    });
  };
  await withPlayer({}, { settings: { ...defaults, "ui.pip.auto_enter": true }, state: playing, init }, async (page) => {
    assert.equal(await page.evaluate(() => typeof window.sessionHandlers.get("enterpictureinpicture")), "function");
    await clearCalls(page);
    await page.evaluate(() => {
      Object.defineProperty(document, "visibilityState", { value: "hidden", configurable: true });
      document.dispatchEvent(new Event("visibilitychange"));
      Object.defineProperty(document, "visibilityState", { value: "visible", configurable: true });
      document.dispatchEvent(new Event("visibilitychange"));
      window.sessionHandlers.get("enterpictureinpicture")();
    });
    assert.deepEqual(await intents(page), [["APP_BACKGROUNDED", {}], ["APP_FOREGROUNDED", {}], ["ENTER_PIP", {}]]);
    await fixture(page, "(element.detachPlayer(), 0)");
    assert.equal(await page.evaluate(() => window.sessionHandlers.get("enterpictureinpicture")), null);
  });
});

test("removing the player from the page while in pseudo-fullscreen restores the page", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await fixture(page, fixtureEffect(1, 1));
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    await fixture(page, "(element.remove(), 0)");
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "");
    assert.equal((await reported(page)).at(-1), "INLINE");
  });
});
