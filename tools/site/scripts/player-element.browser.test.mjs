import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

import { contrastRatio } from "../playground/theme.mjs";
import { decodePng } from "./png-pixels.mjs";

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
  [".ttf", "font/ttf"],
]);
const routes = [
  ["/web/", "web/"],
  ["/fake.mjs", "tools/site/scripts/fake-media-player.mjs"],
  ["/fake-ui.mjs", "tools/site/scripts/fake-ui.mjs"],
  ["/tokens.css", "antumbra/generated/design-tokens.css"],
  ["/site.css", "tools/site/public/site.css"],
  ["/home.css", "tools/site/public/home.css"],
];

function withoutTables(font, tags) {
  const count = font.readUInt16BE(4);
  const records = [];
  for (let index = 0; index < count; index += 1) {
    const at = 12 + (index * 16);
    const tag = font.toString("latin1", at, at + 4);
    if (!tags.includes(tag)) {
      records.push({ tag, checksum: font.readUInt32BE(at + 4), offset: font.readUInt32BE(at + 8), length: font.readUInt32BE(at + 12) });
    }
  }
  let offset = 12 + (records.length * 16);
  const header = Buffer.alloc(offset);
  font.copy(header, 0, 0, 12);
  header.writeUInt16BE(records.length, 4);
  const searchRange = 2 ** Math.floor(Math.log2(records.length)) * 16;
  header.writeUInt16BE(searchRange, 6);
  header.writeUInt16BE(Math.floor(Math.log2(records.length)), 8);
  header.writeUInt16BE((records.length * 16) - searchRange, 10);
  const bodies = [];
  records.forEach((record, index) => {
    const at = 12 + (index * 16);
    header.write(record.tag, at, "latin1");
    header.writeUInt32BE(record.checksum, at + 4);
    header.writeUInt32BE(offset, at + 8);
    header.writeUInt32BE(record.length, at + 12);
    const body = Buffer.alloc(Math.ceil(record.length / 4) * 4);
    font.copy(body, 0, record.offset, record.offset + record.length);
    bodies.push(body);
    offset += body.length;
  });
  return Buffer.concat([header, ...bodies]);
}

let browser;
let server;
let origin;

before(async () => {
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    for (const [prefix, target] of routes) {
      const directory = prefix.endsWith("/");
      if (path === prefix || (directory && path.startsWith(prefix))) {
        const file = resolve(repositoryRoot, target + (directory ? path.slice(prefix.length) : ""));
        if (!directory || file.startsWith(resolve(repositoryRoot, target) + sep)) {
          try {
            response.writeHead(200, { "content-type": types.get(extname(file)) ?? "application/octet-stream" }).end(await readFile(file));
            return;
          } catch {
            break;
          }
        }
      }
    }
    if (path === "/inter.ttf" || path === "/inter-without-tnum.ttf") {
      const bytes = await readFile(resolve(repositoryRoot, "antumbra/desktop_ui/fonts/Inter-Regular.ttf"));
      response.writeHead(200, { "content-type": "font/ttf" }).end(path === "/inter.ttf" ? bytes : withoutTables(bytes, ["GSUB"]));
      return;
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
    document.body.innerHTML = `<lux-player id="p" style="display:block;width:640px;max-width:100%" ${markup}></lux-player>`;
    const player = new FakeMediaPlayer(initial);
    Object.assign(player, patch);
    const element = document.getElementById("p");
    globalThis.fixture = { element, player, ui: null, overrides };
    element.uiFactory = (target, uiOptions) => {
      globalThis.fixture.ui = new FakeLuxUi(target, uiOptions, defaultSections({ rtl: uiOptions.rtl, ...overrides }));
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

const fixture = async (page, inspect, argument) => {
  const handle = await page.evaluateHandle(() => globalThis.fixture);
  try {
    return await handle.evaluate(inspect, argument);
  } finally {
    await handle.dispose();
  }
};
const rawIntents = (page) => fixture(page, ({ ui }) => ui.calls.filter((call) => call[0] === "dispatch").map((call) => [call[1], call[2]]));
const intents = async (page) => (await rawIntents(page)).filter(([kind]) => !kind.startsWith("POINTER_"));
const keys = (page) => fixture(page, ({ ui }) => ui.calls.filter((call) => call[0] === "key").map((call) => call[1]));
const clearCalls = (page) => fixture(page, ({ ui }) => { ui.calls.length = 0; });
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
    assert.equal(await fixture(page, ({ player }) => player.src), "https://media.example/a.m3u8");
    assert.equal(await fixture(page, ({ player }) => player.autoplay), true);
    assert.equal(await fixture(page, ({ player }) => player.muted), true);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.playsInline), true);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.hasAttribute("playsinline")), true);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.controls), false);
    assert.equal(await fixture(page, ({ element }) => element.canvasElement.hidden), true);
    assert.equal(await page.locator("lux-player img[part=poster]").isVisible(), true);
    await update(page, { modes: { phase: "playing" } });
    assert.equal(await page.locator("lux-player img[part=poster]").isVisible(), false);
    await fixture(page, ({ element }) => { element.src = "https://media.example/b.m3u8"; element.removeAttribute("muted"); element.autoplay = false; });
    assert.equal(await fixture(page, ({ player }) => player.src), "https://media.example/b.m3u8");
    assert.equal(await fixture(page, ({ player }) => player.muted), false);
    assert.equal(await fixture(page, ({ player }) => player.autoplay), false);
    assert.equal(await fixture(page, ({ element }) => element.controls), true);
  });
});

test("the ad container sits above the controls and takes pointer events only during a break", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "playing" },
  }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.adContainer.getAttribute("part")), "ad-container");
    assert.equal(await fixture(page, ({ element }) => element.adContainer.getRootNode() === element.shadowRoot), true);
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.adContainer).pointerEvents), "none");
    const layers = await fixture(page, ({ element }) => [Number(getComputedStyle(element.adContainer).zIndex), Number(getComputedStyle(element.shadowRoot.querySelector(".controls")).zIndex)]);
    assert.ok(layers[0] > layers[1], String(layers));
    await fixture(page, ({ element }) => { element.adContainer.toggleAttribute("data-active", true); });
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.adContainer).pointerEvents), "auto");
    await fixture(page, ({ element }) => { element.adContainer.toggleAttribute("data-active", false); });
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.adContainer).pointerEvents), "none");
  });
});

const adMode = { active: true, owner: "ad", skip: "waiting", phase: "playing", provider_owns_skip: true, show_countdown: true, show_pod_position: true, countdown_seconds: 3, pod_index: 1, pod_size: 2 };

const attachRefitRecorder = async (page) => {
  await page.evaluate(async () => {
    const { createImaAdsSession } = await import("/web/lux_ima_ads_session.mjs");
    const { element, player } = globalThis.fixture;
    globalThis.refits = [];
    class FakeAds extends EventTarget {
      constructor(options) {
        super();
        this.container = options.adContainer;
      }

      initialize() {}

      requestAds() {
        return Promise.resolve({ cuePoints: [] });
      }

      start() {
        return true;
      }

      fit(options) {
        globalThis.refits.push({ width: this.container.clientWidth, height: this.container.clientHeight, fullscreen: options.fullscreen });
        return true;
      }

      destroy() {}
    }
    player.committedOutput = "mse";
    player.getSetting = () => undefined;
    globalThis.fixture.session = createImaAdsSession({
      loadImaSdk: () => Promise.resolve({}),
      LuxImaAds: FakeAds,
      bridgeImaAds: () => ({ destroy() {} }),
      probeAdLayering: undefined,
    }, { element, adTagUrl: "https://ads.example/vast" });
    await new Promise((resolve) => setTimeout(resolve, 0));
  });
};

const startAdBreak = async (page) => {
  await update(page, { modes: { ad: adMode } });
  await fixture(page, ({ element }) => { element.adContainer.toggleAttribute("data-active", true); });
};

const rects = (page) => fixture(page, ({ element }) => {
  const box = (node) => { const r = node.getBoundingClientRect(); return { top: r.top, bottom: r.bottom, left: r.left, right: r.right }; };
  const parts = element.shadowRoot;
  return { root: box(parts.querySelector(".root")), container: box(element.adContainer), band: box(parts.querySelector(".ad-band")), controls: box(parts.querySelector(".controls")) };
});

test("during an ad break the container stops above the band and the controls, and nothing of Lux covers it", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "playing" },
  }, async (page) => {
    await startAdBreak(page);
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    const box = await rects(page);
    assert.ok(box.container.bottom <= box.band.top + 0.5, JSON.stringify(box));
    assert.ok(box.band.bottom <= box.controls.top + 0.5, JSON.stringify(box));
    assert.equal(box.container.top, box.root.top);
    const probe = await fixture(page, async ({ element }) => {
      const { probeAdLayering } = await import("/web/ima_layering_probe.mjs");
      return probeAdLayering({ container: element.adContainer, steps: 8 });
    });
    assert.equal(probe.clear, true, JSON.stringify(probe.obstructions));
    assert.equal(probe.samples, 64);
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.shadowRoot.querySelector(".captions")).display), "none");
    await update(page, { modes: { ad: { ...adMode, active: false } } });
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".root").style.getPropertyValue("--lux-ad-controls-inset")), "");
    const after = await rects(page);
    assert.equal(after.container.bottom, after.root.bottom);
  });
});

test("the probe reports Lux chrome that overlaps the ad container", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "playing" },
  }, async (page) => {
    await startAdBreak(page);
    await fixture(page, ({ element }) => {
      const node = document.createElement("div");
      node.setAttribute("part", "intruder");
      node.style.cssText = "position:absolute;inset:0;z-index:99999";
      element.shadowRoot.querySelector(".root").append(node);
    });
    const probe = await fixture(page, async ({ element }) => {
      const { probeAdLayering } = await import("/web/ima_layering_probe.mjs");
      return probeAdLayering({ container: element.adContainer, steps: 4 });
    });
    assert.equal(probe.clear, false);
    assert.ok(probe.obstructions.some((item) => item.kind === "hit" && item.part === "intruder"), JSON.stringify(probe.obstructions));
    assert.ok(probe.obstructions.some((item) => item.kind === "overlap" && item.part === "intruder"), JSON.stringify(probe.obstructions));
  });
});

test("skip and learn more inside the container receive real clicks while the band's controls stay reachable", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "playing" },
  }, async (page) => {
    await startAdBreak(page);
    await fixture(page, ({ element }) => {
      globalThis.adClicks = [];
      for (const [name, anchor] of [["skip", "right:0;bottom:0"], ["learn-more", "left:0;top:0"]]) {
        const button = document.createElement("button");
        button.textContent = name;
        button.style.cssText = "position:absolute;width:90px;height:40px;" + anchor;
        button.addEventListener("click", () => globalThis.adClicks.push(name));
        element.adContainer.append(button);
      }
    });
    for (const name of ["skip", "learn-more"]) {
      await page.locator(`lux-player button:text-is("${name}")`).click();
    }
    assert.deepEqual(await page.evaluate(() => globalThis.adClicks), ["skip", "learn-more"]);
    const box = await rects(page);
    const target = await fixture(page, ({ element }, { x, y }) => {
      const top = element.shadowRoot.elementsFromPoint(x, y)[0];
      return element.adContainer.contains(top) ? "container" : top.closest(".controls") ? "controls" : top.className;
    }, { x: (box.controls.left + box.controls.right) / 2, y: (box.controls.top + box.controls.bottom) / 2 });
    assert.equal(target, "controls");
  });
});

test("the session refits the ad when the player resizes and when it enters fullscreen", async () => {
  await withPlayer({}, {
    settings: defaults,
    attributes: "src=\"https://media.example/a.m3u8\" controls",
    state: { ...playing, currentTime: 0 },
    sections: { phase: "playing" },
  }, async (page) => {
    await attachRefitRecorder(page);
    await startAdBreak(page);
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    await page.evaluate(() => { globalThis.refits.length = 0; });
    await fixture(page, ({ element }) => { element.style.width = "480px"; });
    await page.evaluate(() => new Promise((resolve) => requestAnimationFrame(resolve)));
    const [first] = await page.evaluate(() => globalThis.refits);
    assert.ok(first, "the container size change reached the provider within a frame");
    assert.equal(first.width, 480);
    assert.equal(first.fullscreen, false);
    await fixture(page, ({ element }) => { element.dispatchEvent(new CustomEvent("presentationresize", { detail: { presentation: "fullscreen" } })); });
    assert.equal((await page.evaluate(() => globalThis.refits)).at(-1).fullscreen, true);
    await page.evaluate(() => globalThis.fixture.session.destroy());
  });
});

test("the source is applied when the player is attached after the attribute", async () => {
  const { context, page } = await open({}, { settings: defaults, attributes: "controls" });
  try {
    await fixture(page, ({ element }) => { element.player = null; element.setAttribute("src", "https://media.example/late.mpd"); });
    assert.equal(await fixture(page, ({ player }) => player.src), "");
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
    assert.deepEqual(await fixture(page, ({ ui }) => ui.options), { layout: "desktop", rtl: false, drawsThemeLayout: true });
    assert.equal(await fixture(page, ({ element, ui }) => element.ui === ui), true);
    await fixture(page, ({ element }) => { element.setAttribute("lang", "ar-XB"); });
    assert.equal(await fixture(page, () => globalThis.fixture.ui.options.rtl), true);
    assert.equal(await fixture(page, ({ element }) => element.ui === globalThis.fixture.ui), true);
    await fixture(page, ({ element, ui }) => { globalThis.fixture.previous = ui; element.detachPlayer(); });
    assert.equal(await page.evaluate(() => globalThis.fixture.previous.disposed), true);
    assert.equal(await fixture(page, ({ element }) => element.ui), null);
    assert.equal(await page.getByRole("button", { name: "Play" }).count(), 0);
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: defaults, state: playing }, async (page) => {
    assert.equal((await fixture(page, ({ ui }) => ui.options)).layout, "mobile");
  });
  await withPlayer({ viewport: { width: 800, height: 600 }, hasTouch: true, isMobile: true }, { settings: { ...defaults, "ui.spatial_navigation": "off" }, state: playing }, async (page) => {
    assert.equal((await fixture(page, ({ ui }) => ui.options)).layout, "mobile");
  });
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on" }, state: playing }, async (page) => {
    assert.equal((await fixture(page, ({ ui }) => ui.options)).layout, "tv");
  });
});

test("reported ad events reach the UI, survive a rebuild and end with their player", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const reported = () => fixture(page, () => globalThis.fixture.ui.calls.filter((call) => call[0] === "ad").map((call) => call[1]));
    assert.equal(await fixture(page, ({ element }) => ["adbreakstart", "adstart", "adprogress", "adprogress", "adpause"].every((type) => element.reportAdEvent({ type }))), true);
    assert.deepEqual(await reported(), ["adbreakstart", "adstart", "adprogress", "adprogress", "adpause"]);
    await fixture(page, ({ element }) => { element.uiFactory = element.uiFactory; });
    assert.deepEqual(await reported(), ["adstart", "adprogress", "adpause"]);
    await fixture(page, ({ element }) => {
      element.reportAdEvent({ type: "adresume" });
      element.reportAdEvent({ type: "adbreakend" });
      element.uiFactory = element.uiFactory;
    });
    assert.deepEqual(await reported(), []);
    await fixture(page, ({ element, player }) => {
      element.reportAdEvent({ type: "adbreakstart" });
      globalThis.fixture.player = player;
      element.detachPlayer();
    });
    assert.equal(await fixture(page, ({ element }) => element.reportAdEvent({ type: "adpause" })), false);
    await fixture(page, ({ element }) => { element.player = globalThis.fixture.player; });
    assert.deepEqual(await reported(), []);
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
    await fixture(page, ({ element }) => {
      globalThis.seen = [];
      ["play", "pause", "timeupdate"].forEach((type) => element.addEventListener(type, (event) => globalThis.seen.push([type, event.detail.type])));
    });
    await page.getByRole("button", { name: "Play" }).click();
    await fixture(page, ({ player }) => { player.emit("play"); player.emit("timeupdate"); player.emit("pause"); });
    assert.deepEqual(await page.evaluate(() => globalThis.seen), [["play", "play"], ["timeupdate", "timeupdate"], ["pause", "pause"]]);
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }]]);
    assert.deepEqual(await fixture(page, ({ player }) => player.calls.filter(([name]) => name !== "src").map(([name]) => name)), []);
  });
});

test("the statistics button does not share the settings drawing", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const mask = (part) => page.locator(`lux-player [part~=${part}] .icon`)
      .evaluate((node) => getComputedStyle(node).maskImage);
    const statistics = await mask("stats-button");
    assert.match(statistics, /stats\.svg/);
    assert.notEqual(statistics, await mask("settings-button"));
    const drawing = await page.evaluate(async () => {
      const { iconUrl } = await import("/web/lux_player_element.mjs");
      return (await fetch(iconUrl("stats"))).ok;
    });
    assert.ok(drawing);
  });
});

for (const [language, mirror] of [["en", false], ["ar", true]]) {
  test(`the ${language} volume slider shows its track filled to the set level`, async () => {
    const attributes = `controls lang="${language}"`;
    await withPlayer({ deviceScaleFactor: 1 }, { settings: defaults, attributes, sections: { volume: 0.25 } }, async (page) => {
      await update(page, { modes: { control_bar_rtl: mirror } });
      const slider = page.locator("lux-player input.volume");
      const colours = async () => {
        const shot = (await slider.screenshot()).toString("base64");
        return page.evaluate(async (data) => {
          const image = new Image();
          image.src = `data:image/png;base64,${data}`;
          await image.decode();
          const canvas = document.createElement("canvas");
          canvas.width = image.width;
          canvas.height = image.height;
          const context = canvas.getContext("2d");
          context.drawImage(image, 0, 0);
          const pixel = (x, y) => [...context.getImageData(Math.floor(x), Math.floor(y), 1, 1).data];
          const at = (fraction) => pixel(image.width * fraction, image.height / 2);
          const above = pixel(image.width / 2, 0);
          return { start: at(0.05), middle: at(0.6), end: at(0.95), above };
        }, shot);
      };
      const painted = async () => {
        const { start, middle, end, above } = await colours();
        return mirror ? { filled: end, empty: middle, far: start, above } : { filled: start, empty: middle, far: end, above };
      };
      const same = (first, second) => first.every((channel, index) => Math.abs(channel - second[index]) <= 4);
      const low = await painted();
      assert.equal(same(low.filled, low.empty), false, JSON.stringify(low));
      assert.equal(same(low.far, low.empty), true, JSON.stringify(low));
      assert.equal(same(low.empty, low.above), false, JSON.stringify(low));
      await slider.evaluate((node) => {
        node.value = "0.8";
        node.dispatchEvent(new Event("input", { bubbles: true }));
      });
      const high = await painted();
      assert.equal(same(high.empty, high.filled), true, JSON.stringify(high));
      assert.equal(same(high.far, high.filled), false, JSON.stringify(high));
    });
  });
}

test("controls come from the controls section and follow its state", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const names = () => page.evaluate(() => [...globalThis.fixture.element.shadowRoot.querySelectorAll(".leading > *, .trailing > *")]
      .filter((node) => !node.hidden).map((node) => node.getAttribute("data-control")));
    assert.deepEqual(await names(), ["play_pause", "mute", "volume", "settings", "pip", "fullscreen"]);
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

test("the element registers a video effect and says why it refuses one", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.deepEqual(await fixture(page, ({ element }) => {
      const fragment = "#version 300 es\nprecision highp float;\nout vec4 colour;\nvoid main() { colour = vec4(1.0); }";
      const effect = { name: "cat.lux.effect.glow", fragment, parameters: [{ name: "strength", value: 0.5 }] };
      return [
        element.registerVideoEffect(effect),
        element.registerVideoEffect({ ...effect, blur: true }),
        element.registerVideoEffect({ ...effect, name: "glow" }),
        element.registerVideoEffect({ ...effect, parameters: [{ name: "strength" }, { name: "strength" }] }),
        element.registerVideoEffect({ ...effect, passes: 2 }),
        element.registerVideoEffect({ ...effect, fragment: "" }),
        element.registerVideoEffect(null),
      ];
    }), ["registered", "registered", "invalid_name", "invalid_parameters", "unsupported_passes", "missing_shader",
      "invalid_name"]);
  });
});

test("a control registered on the element reaches every UI and draws its slotted content", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.registerControl({ name: "share", labelKey: "control.share", slot: "trailing" })), 64);
    await fixture(page, ({ element }) => { element.updateControl("share", { pressed: true }); element.updateControl("share", { enabled: false }); });
    assert.equal(await fixture(page, ({ element }) => {
      try { element.registerControl({ name: "share" }); return "registered"; } catch (error) { return error.name; }
    }), "TypeError");
    assert.equal(await fixture(page, ({ element }) => {
      try { element.updateControl("missing", { visible: false }); return "updated"; } catch (error) { return error.name; }
    }), "TypeError");
    assert.deepEqual(await fixture(page, ({ ui }) => ui.calls.filter((call) => call[0] === "register" || call[0] === "update")), [
      ["register", "share"], ["update", "share", { pressed: true }], ["update", "share", { enabled: false }],
    ]);
    await page.evaluate(async () => {
      const { controlsSection } = await import("/fake-ui.mjs");
      const drawn = document.createElement("span");
      drawn.slot = "control-share";
      drawn.textContent = "Share it";
      globalThis.fixture.element.append(drawn);
      const section = controlsSection();
      section.items.push({
        control_id: 64, name: "share", kind: "custom", role: "button", slot: "trailing", visible: true, enabled: true,
        focusable: true, pressed: true, expanded: null, label_key: "control.share", icon_token: "icon.custom",
      });
      globalThis.fixture.ui.update({ controls: section });
    });
    const share = page.locator("lux-player [data-control=share]");
    assert.equal(await share.getAttribute("aria-label"), "control.share");
    assert.equal(await share.getAttribute("aria-pressed"), "true");
    assert.deepEqual(await fixture(page, ({ element }) => element.shadowRoot.querySelector("[data-control=share] slot").assignedNodes().map((node) => node.textContent)), ["Share it"]);
    assert.equal(await page.getByText("Share it").isVisible(), true);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector("[data-control=share] .label").hidden), true);
    await share.click();
    assert.deepEqual(await intents(page), [["ACTIVATE_CUSTOM", { argument: 64 }]]);
    await fixture(page, ({ element, player }) => { element.detachPlayer(); element.player = player; });
    assert.deepEqual(await fixture(page, () => globalThis.fixture.ui.calls.filter((call) => call[0] === "register" || call[0] === "update")), [
      ["register", "share"], ["update", "share", { pressed: true, enabled: false }],
    ]);
  });
});

test("the seek bar draws the sections and sends clicks and drags as intents", async () => {
  const sections = { position: 20_000_000, fraction: 0.2, elapsed: 20, total: 100, buffered: [[0, 50_000_000]] };
  await withPlayer({}, { settings: defaults, state: playing, sections }, async (page) => {
    await fixture(page, ({ element }) => { element.cueMarkers = [10, 30, 500]; });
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

test("a seek drag stops when the active pointer is cancelled or loses capture", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const seekbar = page.locator("lux-player [part=seekbar]");
    const box = await seekbar.boundingBox();
    const y = box.y + box.height / 2;
    await seekbar.evaluate((node) => {
      node.addEventListener("pointerdown", ({ pointerId }) => {
        node.dataset.testPointerId = String(pointerId);
      }, { once: true });
    });
    await page.mouse.move(box.x + 10, y);
    await page.mouse.down();
    await page.mouse.move(box.x + 60, y);
    const pointerId = Number(await seekbar.getAttribute("data-test-pointer-id"));
    assert.ok(pointerId > 0);
    await seekbar.dispatchEvent("pointercancel", { pointerId: pointerId + 1 });
    assert.deepEqual((await intents(page)).map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE"]);
    await seekbar.dispatchEvent("pointercancel", { pointerId });
    assert.deepEqual((await intents(page)).map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_CANCEL"]);
    await page.mouse.up();

    await clearCalls(page);
    await page.mouse.down();
    await page.mouse.move(box.x + 100, y);
    await seekbar.evaluate((node, id) => node.releasePointerCapture(id), pointerId);
    await page.mouse.move(box.x + 120, y);
    await page.mouse.up();
    assert.deepEqual((await intents(page)).map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_CANCEL"]);
  });
});

test("disconnecting the player cancels an active seek drag", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const box = await page.locator("lux-player [part=seekbar]").boundingBox();
    const y = box.y + box.height / 2;
    await page.mouse.move(box.x + 10, y);
    await page.mouse.down();
    await page.mouse.move(box.x + 60, y);
    await fixture(page, ({ element }) => { element.remove(); });
    await page.mouse.up();
    await fixture(page, ({ element }) => { document.body.append(element); });
    await page.mouse.move(box.x + 10, y);
    await page.mouse.down();
    await page.mouse.move(box.x + 60, y);
    await page.mouse.up();
    assert.deepEqual((await intents(page)).map(([kind]) => kind), [
      "SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_CANCEL",
      "SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_END",
    ]);
  });
});

test("a second finger leaves the first finger in control of a phone seek drag", {
  skip: browserName !== "chromium" && "Requires Chromium touch event injection",
}, async () => {
  await withPlayer({
    viewport: { width: 360, height: 800 }, isMobile: true, hasTouch: true,
  }, { settings: defaults, state: playing }, async (page) => {
    const seekbar = page.locator("lux-player [part=seekbar]");
    const box = await seekbar.boundingBox();
    const point = (id, fraction) => ({
      id, x: Math.round(box.x + box.width * fraction), y: Math.round(box.y + box.height / 2),
    });
    const session = await page.context().newCDPSession(page);
    const touch = (type, ...touchPoints) => session.send("Input.dispatchTouchEvent", { type, touchPoints });
    try {
      await touch("touchStart", point(1, 0.25));
      await touch("touchMove", point(1, 0.4));
      await touch("touchStart", point(1, 0.4), point(2, 0.9));
      await touch("touchMove", point(1, 0.7), point(2, 0.9));
      await touch("touchEnd");
      const sent = await intents(page);
      assert.deepEqual(sent.map(([kind]) => kind), ["SCRUB_BEGIN", "SCRUB_MOVE", "SCRUB_MOVE", "SCRUB_END"]);
      assert.ok(Math.abs(sent[2][1].value - 0.7) < 0.02, JSON.stringify(sent));
    } finally {
      await session.detach();
    }
  });
});

test("a live stream behind the edge shows the distance and a go-to-live badge that activates", async () => {
  const sections = {
    live: true, atLiveEdge: false, position: 95_000_000, duration: 100_000_000,
    seekText: { key: "value.live", args: { behind_s: 5 } },
  };
  await withPlayer({}, { settings: defaults, state: { duration: Number.POSITIVE_INFINITY }, sections }, async (page) => {
    assert.equal(await text(page, "[part=time]"), "-0:05");
    assert.equal(await page.getByRole("slider", { name: "Seek" }).getAttribute("aria-valuetext"), "Live, 5 seconds behind");
    const badge = page.getByRole("button", { name: "Go to live" });
    assert.equal(await badge.getAttribute("data-live-edge"), "false");
    assert.equal(await badge.textContent(), "Go to live");
    await badge.click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 8 }]]);
  });
});

test("a live stream at the edge shows a LIVE badge and no distance", async () => {
  const sections = { live: true, atLiveEdge: true, position: 100_000_000, duration: 100_000_000 };
  await withPlayer({}, { settings: defaults, state: { duration: Number.POSITIVE_INFINITY }, sections }, async (page) => {
    assert.equal(await text(page, "[part=time]"), "");
    const badge = page.getByRole("button", { name: "LIVE" });
    assert.equal(await badge.getAttribute("data-live-edge"), "true");
    assert.equal(await badge.textContent(), "LIVE");
    await badge.focus();
    await page.keyboard.press("Enter");
    assert.deepEqual((await intents(page)).at(-1), ["ACTIVATE", { argument: 8 }]);
  });
});

test("on-demand media has no live badge", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.locator("lux-player [part~=live-button]").evaluate((node) => node.hidden), true);
  });
});

test("the seek bar moves every animation frame while playing without reading a section, and holds still when paused", async () => {
  await withPlayer({}, { settings: defaults, state: playing, sections: { rate: 1, phase: "playing", position: 0 } }, async (page) => {
    await fixture(page, ({ ui }) => { ui.clock = null; });
    await update(page, { seek_bar: { playhead: { position_us: 0, rate: 1, anchor_us: await page.evaluate(() => performance.now() * 1000) } } });
    const frames = () => page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    const width = () => page.locator("lux-player [part=seekbar-played]").evaluate((node) => Number.parseFloat(node.style.width));
    const reads = await fixture(page, ({ ui }) => ui.sectionReads);
    const first = await width();
    await frames();
    const second = await width();
    await frames();
    const third = await width();
    assert.ok(second > first, `${first} ${second}`);
    assert.ok(third > second, `${second} ${third}`);
    assert.equal(await fixture(page, ({ ui }) => ui.sectionReads), reads);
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
    await fixture(page, ({ ui }) => {
      ui.handledKeys.delete("m");
      globalThis.prevented = [];
      document.addEventListener("keydown", (event) => globalThis.prevented.push([event.key, event.defaultPrevented]));
    });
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

test("unavailable fullscreen respects the desktop ad shortcut policy", async () => {
  await withPlayer({}, {
    settings: { ...defaults, "ui.spatial_navigation": "off" },
    state: playing,
    init: () => {
      Object.defineProperty(document, "fullscreenEnabled", { value: false });
      Object.defineProperty(document, "webkitFullscreenEnabled", { value: false });
      Object.defineProperty(HTMLVideoElement.prototype, "webkitEnterFullscreen", { value: undefined });
    },
  }, async (page) => {
    await page.evaluate(() => {
      const { ui } = globalThis.fixture;
      const controls = ui.section("controls");
      const skip = controls.items.find(({ name }) => name === "skip_ad");
      Object.assign(skip, { visible: true, enabled: true, focusable: true });
      const modes = ui.section("modes");
      ui.update({ controls, modes: { ...modes, ad: { ...modes.ad, active: true, skip: "available" } }, focus: {
        target: "volume", restore: "volume", edges: [
          { id: "volume", right: "fullscreen" },
          { id: "fullscreen", left: "volume", right: "skip_ad" },
        ],
      } });
    });
    const volume = page.getByRole("slider", { name: "Volume" });
    await volume.and(page.locator(":focus")).waitFor();
    await page.locator("lux-player [data-control=fullscreen]").waitFor({ state: "hidden" });
    await clearCalls(page);
    await page.keyboard.press("ArrowRight");
    assert.deepEqual(await keys(page), ["ArrowRight"]);
    assert.deepEqual(await intents(page), []);
  });
});

test("Learn more shows its label during an ad and is activated by pointer and keyboard", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.locator("lux-player [data-control=ad_learn_more]").isVisible(), false);
    await page.evaluate(() => {
      const { ui } = globalThis.fixture;
      const controls = ui.section("controls");
      const learnMore = controls.items.find(({ name }) => name === "ad_learn_more");
      Object.assign(learnMore, { visible: true, enabled: true, focusable: true });
      const modes = ui.section("modes");
      ui.update({ controls, modes: { ...modes, ad: { ...modes.ad, active: true } } });
    });
    const learnMore = page.getByRole("button", { name: "Learn more" });
    await learnMore.waitFor();
    assert.equal(await learnMore.getAttribute("part"), "button ad-learn-more-button");
    assert.equal((await learnMore.textContent()).trim(), "Learn more");
    await clearCalls(page);
    await learnMore.click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 9 }]]);
    await learnMore.focus();
    await clearCalls(page);
    await page.keyboard.press("Enter");
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 9 }]]);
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

test("the video fit from the modes section sets how the picture fills the player box", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const fitOf = () => page.evaluate(() => {
      const root = globalThis.fixture.element.shadowRoot;
      return {
        attribute: root.querySelector(".root").getAttribute("data-fit"),
        video: getComputedStyle(root.querySelector("video")).objectFit,
        canvas: getComputedStyle(root.querySelector("canvas")).objectFit,
      };
    });
    assert.deepEqual(await fitOf(), { attribute: "contain", video: "contain", canvas: "contain" });
    await update(page, { modes: { video_fit: "cover" } });
    assert.deepEqual(await fitOf(), { attribute: "cover", video: "cover", canvas: "cover" });
    await update(page, { modes: { video_fit: "stretch" } });
    assert.deepEqual(await fitOf(), { attribute: "stretch", video: "fill", canvas: "fill" });
    await update(page, { modes: { video_fit: "contain" } });
    assert.deepEqual(await fitOf(), { attribute: "contain", video: "contain", canvas: "contain" });
  });
});

test("the video fill from the modes section paints the box behind the picture", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const fillOf = () => page.evaluate(() => {
      const root = globalThis.fixture.element.shadowRoot.querySelector(".root");
      return {
        property: root.style.getPropertyValue("--lux-video-fill"),
        background: getComputedStyle(root).backgroundColor,
      };
    });
    await update(page, { modes: { video_fill_color: "#336699", video_fill_mode: "solid" } });
    assert.deepEqual(await fillOf(), { property: "#336699", background: "rgb(51, 102, 153)" });
    await update(page, { modes: { video_fill_color: "{player.video.backdrop}" } });
    assert.equal((await fillOf()).property, "var(--lux-player-video-backdrop)");
    await update(page, { modes: { video_fill_color: "not a colour" } });
    assert.equal((await fillOf()).property, "");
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
    await fixture(page, ({ player }) => {
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 0 }];
      player.emit("loadedmetadata");
    });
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
    await fixture(page, ({ element }) => { element.shadowRoot.querySelector("[aria-live=polite]").textContent = "spoken"; });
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
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.activeElement.textContent), "Quality");
    await page.getByRole("menuitem", { name: "Audio" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 0 }]);

    await update(page, { menu: { open: true, path: [0], highlighted: 0, root } });
    assert.deepEqual(await page.getByRole("menuitemradio").allTextContents(), ["English", "Deutsch"]);
    assert.equal(await page.getByRole("menuitemradio", { name: "English" }).getAttribute("aria-checked"), "true");
    assert.equal(await page.getByRole("menuitemradio", { name: "Deutsch" }).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menu").getAttribute("aria-label"), "Audio");
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.activeElement.textContent), "English");
    await page.getByRole("menuitemradio", { name: "Deutsch" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);
    await page.getByRole("button", { name: /Audio/ }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_BACK", {}]);

    await update(page, { focus: { target: "settings" }, menu: { open: false, path: [], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu").count(), 0);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.activeElement.getAttribute("data-control")), "settings");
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
    await fixture(page, ({ element }) => { element.labels = { captions: "Subtitles", captionsOff: "None", speed: "Playback speed" }; });
    assert.equal(await page.getByRole("menu", { name: "Subtitles" }).count(), 1);
    assert.equal(await page.getByRole("menuitemradio", { name: "None" }).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "English" }).click();
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);

    await update(page, { menu: { open: true, path: [1], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu", { name: "Playback speed" }).count(), 1);
    assert.equal(await page.getByRole("menuitemradio", { name: "Normal" }).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "1.5×" }).press("Space");
    assert.deepEqual((await intents(page)).at(-1), ["MENU_PICK", { argument: 1 }]);
    assert.equal(await fixture(page, ({ player }) => player.playbackRate), 1);

    await fixture(page, ({ element }) => { element.labels = {}; });
    await update(page, { menu: { open: true, path: [0], highlighted: 0, root } });
    assert.equal(await page.getByRole("menu", { name: "Captions" }).count(), 1);
    await fixture(page, ({ element }) => { element.lang = "ru"; });
    assert.equal(await page.getByRole("menu", { name: "Субтитры" }).count(), 1);
    await fixture(page, ({ element }) => { element.labels = { captions: "Captions" }; });
    assert.equal(await page.getByRole("menu", { name: "Captions" }).count(), 1);
  });
});

test("the caption shortcut goes to the shared UI without changing track mode locally", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, ({ player }) => {
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 0 }];
      player.emit("loadedmetadata");
    });
    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("c");
    await page.keyboard.press("Shift+C");
    assert.deepEqual(await keys(page), ["c", "Shift", "c"]);
    assert.equal(await fixture(page, ({ player }) => player.tracks[0].mode), 0);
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
    fade_in_us: 0, fade_out_us: 0, font_size_basis_height: 0, ruby: null,
    runs: [{
      text: "Hello", voice: "", language: "", classes: [], bold: false, italic: false, underline: false,
      font_family: null, font_size: 0, colour: null,
    }],
  }],
  bitmap_cues: [],
};

test("a control bar that paints no surface still occupies the bounds of its controls", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate((document) => {
      globalThis.fixture.element.captionsFactory = () => ({
        take: () => ({ changed: true, version: 1, showing: 1, cueCount: 1 }),
        read: () => document,
      });
    }, captionDocument);
    await fixture(page, ({ element, player }) => {
      const bar = element.shadowRoot.querySelector("[part=controls]");
      bar.style.setProperty("background", "transparent");
      bar.style.setProperty("padding", "0");
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 2 }];
      player.emit("loadedmetadata");
    });
    await update(page, { menu: {}, modes: { chrome_visible: true } });
    await page.locator("lux-player [data-caption-cue]").waitFor({ state: "attached" });
    const measure = () => fixture(page, ({ element }) => {
      const root = element.shadowRoot;
      const frame = root.querySelector("[part=captions]").getBoundingClientRect();
      const cue = root.querySelector("[data-caption-cue]").getBoundingClientRect();
      const controls = [...root.querySelectorAll("[part=controls] :is(button, .seekbar, .volume, .time)")]
        .map((node) => node.getBoundingClientRect()).filter((box) => box.width > 0 && box.height > 0);
      const home = { left: (frame.left + frame.right - cue.width) / 2, right: (frame.left + frame.right + cue.width) / 2,
        top: frame.bottom - cue.height, bottom: frame.bottom };
      const row = controls.filter((box) => box.bottom > home.top && box.top < home.bottom)
        .sort((a, b) => a.left - b.left);
      return {
        covered: row.some((box) => box.right > home.left && box.left < home.right),
        gap: Math.max(...row.slice(1).map((box, index) => box.left - row[index].right)),
        width: cue.width,
        top: Math.min(...controls.map((box) => box.top)),
        bottom: cue.bottom,
        shift: (cue.left + cue.right - frame.left - frame.right) / 2,
      };
    });
    const start = await measure();
    assert.ok(start.covered, "a control covers the caption's own place");
    assert.ok(start.gap > start.width, "the caption would fit between two controls of the row");
    await page.waitForFunction(() => {
      const root = globalThis.fixture.element.shadowRoot;
      const tops = [...root.querySelectorAll("[part=controls] :is(button, .seekbar, .volume, .time)")]
        .map((node) => node.getBoundingClientRect()).filter((box) => box.width > 0 && box.height > 0)
        .map((box) => box.top);
      return root.querySelector("[data-caption-cue]").getBoundingClientRect().bottom <= Math.min(...tops) + 0.5;
    });
    const settled = await measure();
    assert.ok(Math.abs(settled.shift) < 0.5, `the caption moved ${settled.shift}px sideways`);
  });
});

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
    await fixture(page, ({ player }) => {
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 0 }];
      player.emit("loadedmetadata");
    });
    const cue = page.locator("lux-player [data-caption-cue]");
    assert.equal(await cue.count(), 0);
    assert.deepEqual(await page.evaluate(() => globalThis.captionCalls), { take: 0, read: 0 });
    await fixture(page, ({ player }) => { player.tracks[0].mode = 2; });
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
      return Math.abs(cue - root.querySelector("[part=captions]").getBoundingClientRect().bottom) < 0.02;
    });
    const resting = await fixture(page, ({ element }) => {
      const root = element.shadowRoot;
      const frame = root.querySelector("[part=captions]").getBoundingClientRect();
      const cue = root.querySelector("[data-caption-cue]").getBoundingClientRect();
      const overlay = document.createElement("div");
      overlay.slot = "overlay";
      Object.assign(overlay.style, { position: "absolute", inset: "0" });
      const empty = document.createElement("div");
      Object.assign(empty.style, { position: "absolute", inset: "0", backgroundColor: "rgb(255 0 0 / 0)" });
      const badge = document.createElement("span");
      Object.assign(badge.style, { position: "absolute", border: "1px solid currentColor", width: "36px", left: `${cue.right - frame.left - 4}px`,
        top: `${cue.top - frame.top}px`, height: `${cue.height}px` });
      overlay.append(empty, badge);
      element.append(overlay);
      return { x: cue.x, y: cue.y };
    });
    await page.waitForFunction(({ x, y }) => {
      const cue = globalThis.fixture.element.shadowRoot.querySelector("[data-caption-cue]").getBoundingClientRect();
      return Math.abs(cue.x - (x - 4)) < 0.1 && Math.abs(cue.y - y) < 0.1;
    }, resting);
    await fixture(page, ({ player }) => { player.tracks[0].mode = 0; });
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
    await fixture(page, ({ player }) => {
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 2 }];
      player.emit("loadedmetadata");
    });
    const cue = page.locator("lux-player [data-caption-cue]");
    await cue.waitFor({ state: "attached" });
    await update(page, { modes: { pip: { suspended: true, held: false, restore: "inline", captions_mirrored: false } } });
    await cue.waitFor({ state: "detached" });
    await update(page, { modes: { pip: { suspended: false, held: false, restore: "inline", captions_mirrored: false } } });
    await cue.waitFor({ state: "attached" });
    assert.equal(await fixture(page, ({ element }) => element.captionLayer !== null), true);
    await fixture(page, ({ element }) => { element.detachPlayer(); });
    assert.equal(await fixture(page, ({ element }) => element.captionLayer), null);
    assert.equal(await cue.count(), 0);
  });
});

test("caption mirroring effects drive one native track on the video and only while enabled", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate((document) => {
      globalThis.fixture.element.captionsFactory = () => ({
        take: () => ({ changed: true, version: 1, showing: 1, cueCount: 1 }),
        read: () => document,
      });
    }, { ...captionDocument, cues: captionDocument.cues.map((cue) => ({ ...cue, track: 0 })) });
    await fixture(page, ({ player }) => {
      player.tracks = [{ id: "en", kind: 0, label: "English", language: "en", mode: 2 }];
      player.emit("loadedmetadata");
    });
    const state = () => page.evaluate(() => {
      const video = globalThis.fixture.element.shadowRoot.querySelector("video");
      return [...video.textTracks].map((track) => ({
        mode: track.mode,
        kind: track.kind,
        cues: [...(track.cues ?? [])].map((cue) => [cue.id, cue.startTime, cue.endTime, cue.text]),
      }));
    });
    assert.deepEqual(await state(), []);
    await fixture(page, ({ ui }) => { ui.emitEffect({ kind: 5, sequence: 1, presentation: 0, enabled: true, text: "" }); });
    assert.deepEqual(await state(), [{ mode: "showing", kind: "captions", cues: [["0:1", 0, 5, "Hello"]] }]);
    await fixture(page, ({ ui }) => { ui.emitEffect({ kind: 5, sequence: 2, presentation: 0, enabled: false, text: "" }); });
    assert.deepEqual(await state(), [{ mode: "disabled", kind: "captions", cues: [] }]);
    await fixture(page, ({ ui }) => { ui.emitEffect({ kind: 5, sequence: 3, presentation: 0, enabled: true, text: "" }); });
    assert.deepEqual(await state(), [{ mode: "showing", kind: "captions", cues: [["0:1", 0, 5, "Hello"]] }]);
    await fixture(page, ({ element }) => { element.detachPlayer(); });
    assert.deepEqual(await state(), [{ mode: "disabled", kind: "captions", cues: [] }]);
  });
});

test("the statistics overlay lists engine statistics and integrator extras", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await page.locator("lux-player [part=stats]").isVisible(), false);
    await page.getByRole("button", { name: "Statistics" }).click();
    assert.equal(await page.getByRole("button", { name: "Statistics" }).getAttribute("aria-pressed"), "true");
    await fixture(page, ({ element }) => { element.statsExtras = { "Output path": "mse", "WASM variant": "single" }; });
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

test("loading and buffering are spoken the same with reduced motion", async () => {
  await withPlayer({ reducedMotion: "no-preference" }, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, ({ ui }) => {
      ui.reportContexts = (contexts) => ui.calls.push(["contexts", contexts.motion]);
    });
    const listen = async (first) => {
      await fixture(page, ({ element }) => {
        for (const region of element.shadowRoot.querySelectorAll("[aria-live]")) region.textContent = "";
      });
      const heard = [];
      const steps = [["loading", true], ["playing", false], ["buffering", true], ["playing", false]];
      for (const [index, [phase, spinner]] of steps.entries()) {
        const queue = index === 1 ? [{ sequence: first, key: "announce.play", args: {}, politeness: "polite" }] : [];
        await update(page, { modes: { phase, spinner }, announcements: { queue } });
        const indicator = page.locator("lux-player [part=spinner]");
        heard.push({
          tree: await page.locator("lux-player").ariaSnapshot(),
          indicated: await indicator.isVisible(),
          busy: await indicator.getAttribute("aria-busy"),
          polite: await text(page, "[aria-live=polite]"),
          assertive: await text(page, "[aria-live=assertive]"),
        });
      }
      return heard;
    };
    const full = await listen(1);
    await page.emulateMedia({ reducedMotion: "reduce" });
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "contexts" && call[1] === "reduced"));
    const reduced = await listen(2);
    assert.deepEqual(full.map((step) => [step.indicated, step.busy]), [[true, "true"], [false, "false"], [true, "true"], [false, "false"]]);
    assert.equal(full[1].polite, "Playing");
    assert.deepEqual(reduced, full);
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

for (const viewport of [{ width: 402, height: 874 }, { width: 1280, height: 800 }]) {
  for (const theme of ["default", "site dark", "site light"]) {
    test(`the error panel is readable at ${viewport.width}px with the ${theme} theme`, async () => {
      const colorScheme = theme === "site dark" ? "dark" : "light";
      await withPlayer({ viewport, colorScheme }, { settings: defaults, state: playing }, async (page) => {
        if (theme !== "default") {
          await page.addStyleTag({ url: `${origin}/site.css` });
          await page.addStyleTag({ url: `${origin}/home.css` });
          await fixture(page, ({ element }, light) => {
            document.documentElement.classList.toggle("light", light);
            document.body.classList.add("home");
            const stage = document.createElement("section");
            stage.className = "stage wrap";
            const frame = document.createElement("div");
            frame.className = "frame";
            const screen = document.createElement("div");
            screen.className = "screen";
            frame.append(screen);
            stage.append(frame);
            document.body.append(stage);
            element.id = "player";
            element.removeAttribute("style");
            screen.append(element);
          }, theme === "site light");
        }
        const controls = page.locator("lux-player [part=controls]");
        const panel = page.getByRole("alert");
        assert.equal(await controls.isVisible(), true);
        await update(page, { modes: { phase: "error", error: { code: 4001, retryable: false } } });
        assert.equal(await controls.isVisible(), false);
        assert.match(await panel.innerText(), /Playback error\s+Decoder error 4001\./);
        const { background, text } = await panel.evaluate((error) => {
          const canvas = document.createElement("canvas");
          const context = canvas.getContext("2d");
          const rgba = (colour) => {
            context.clearRect(0, 0, 1, 1);
            context.fillStyle = colour;
            context.fillRect(0, 0, 1, 1);
            return Array.from(context.getImageData(0, 0, 1, 1).data, (value) => value / 255);
          };
          const bounds = error.getBoundingClientRect();
          return {
            background: rgba(getComputedStyle(error).backgroundColor),
            text: [...error.children].map((node) => {
              const box = node.getBoundingClientRect();
              const topmost = error.getRootNode().elementFromPoint(box.x + box.width / 2, box.y + box.height / 2);
              const contained = box.left >= bounds.left && box.right <= bounds.right &&
                box.top >= bounds.top && box.bottom <= bounds.bottom;
              return { colour: rgba(getComputedStyle(node).color), contained, unoccluded: node.contains(topmost) };
            }),
          };
        });
        assert.equal(background[3], 1, "the video cannot affect the panel contrast");
        assert.equal(text.length, 2);
        for (const { colour, contained, unoccluded } of text) {
          assert.equal(contained, true);
          assert.equal(unoccluded, true);
          const ratio = contrastRatio(colour, background.slice(0, 3));
          assert.ok(ratio >= 4.5, `contrast ${ratio.toFixed(2)}:1 is below 4.5:1`);
        }
        await update(page, { modes: { phase: "paused", error: null } });
        assert.equal(await panel.isVisible(), false);
        assert.equal(await controls.isVisible(), true);
      });
    });
  }
}

test("an engine fault shows the error panel and survives a stale modes section", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    const panel = page.locator("lux-player [part=error]");
    const controls = page.locator("lux-player [part=controls]");
    assert.equal(await panel.isVisible(), false);
    assert.equal(await controls.isVisible(), true);
    await fixture(page, ({ player }) => {
      player.faulted = true;
      player.dispatchEvent(new CustomEvent("error", {
        detail: { type: "error", sequence: 0n, currentTime: NaN, duration: NaN, error: { code: 3, luxCode: 8003 } }
      }));
    });
    assert.match(await panel.innerText(), /Playback stopped\. Error 8003\./);
    assert.equal(await controls.isVisible(), false);
    await update(page, { modes: { phase: "playing", chrome_visible: true, spinner: true, error: null } });
    assert.match(await panel.innerText(), /Playback stopped\. Error 8003\./);
    assert.equal(await controls.isVisible(), false);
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
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".root").hasAttribute("data-pip-suspended")), true);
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
    await fixture(page, ({ player }) => { player.emit("timeupdate"); player.emit("pause"); });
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
  await withPlayer({ viewport: { width: 390, height: 844 }, hasTouch: true, isMobile: true }, { settings: defaults, state: playing }, async (page) => {
    await page.evaluate(() => document.documentElement.setAttribute("data-lux-density", "phone"));
    const play = page.getByRole("button", { name: "Play" });
    await play.tap();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 1 }]]);
    await clearCalls(page);
    await page.locator("lux-player [part=surface]").tap({ position: { x: 12, y: 12 } });
    assert.deepEqual(await intents(page), [["TOGGLE_CONTROLS", {}]]);
    const box = await play.boundingBox();
    assert.ok(box.width >= 47.9 && box.height >= 47.9, JSON.stringify(box));
  });
});

for (const [device, pointer, width, height, setting, input, expected] of [
  ["phone", "coarse", 390, 844, ["phone"], "touch", -1],
  ["tablet", "coarse", 820, 1180, ["tablet"], "touch", -1],
  ["tablet with phone-only setting", "coarse", 820, 1180, ["phone"], "touch", null],
  ["desktop", "fine", 1440, 900, ["desktop"], "mouse", -1],
  ["TV", "none", 1920, 1080, ["tv"], "mouse", -1],
  ["touchscreen laptop with default settings", "fine", 1440, 900, undefined, "touch", -1],
  ["touchscreen laptop using its mouse", "fine", 1440, 900, undefined, "mouse", null],
  ["phone with seeking disabled", "coarse", 390, 844, [], "touch", null],
]) {
  test(`surface double tap uses the configured device classes on a ${device}`, async () => {
    await withPlayer({}, {
      settings: { ...defaults, "ui.double_tap_seek.devices": setting },
      state: playing,
    }, async (page) => {
      await page.evaluate(({ pointer, width, height }) => {
        const matchMedia = window.matchMedia.bind(window);
        window.matchMedia = (query) => {
          if (query === "(pointer: coarse)") {
            return { matches: pointer === "coarse" };
          }
          if (query === "(any-pointer: none)") {
            return { matches: pointer === "none" };
          }
          return matchMedia(query);
        };
        Object.defineProperties(screen, { width: { value: width }, height: { value: height } });
        const { element, player } = globalThis.fixture;
        element.player = null;
        element.player = player;
      }, { pointer, width, height });
      await page.evaluate((pointerType) => {
        const surface = globalThis.fixture.element.shadowRoot.querySelector("[part=surface]");
        const rect = surface.getBoundingClientRect();
        for (const timeStamp of [100, 200]) {
          const tap = new PointerEvent("click", {
            bubbles: true, pointerType, detail: 1, clientX: rect.x + 16, clientY: rect.y + 16,
          });
          Object.defineProperty(tap, "timeStamp", { value: timeStamp });
          surface.dispatchEvent(tap);
        }
      }, input);
      assert.deepEqual((await intents(page)).filter(([kind]) => kind === "SEEK_STEPS"),
        expected === null ? [] : [["SEEK_STEPS", { argument: expected }]]);
    });
  });
}

test("touchscreen double tap on the right seeks forward with real pointer events", async () => {
  await withPlayer({ viewport: { width: 390, height: 844 }, hasTouch: true }, { settings: defaults, state: playing }, async (page) => {
    const node = page.locator("lux-player [part=surface]");
    await node.evaluate((surface) => {
      globalThis.surfaceEvents = [];
      for (const kind of ["pointerup", "touchend", "click"]) {
        surface.addEventListener(kind, (event) => globalThis.surfaceEvents.push({
          kind, pointerType: event.pointerType, detail: event.detail, time: event.timeStamp,
        }));
      }
    });
    const surface = await node.boundingBox();
    await page.touchscreen.tap(surface.x + surface.width * 0.75, surface.y + 24);
    await page.touchscreen.tap(surface.x + surface.width * 0.75, surface.y + 24);
    assert.deepEqual(await intents(page), [["TOGGLE_CONTROLS", {}], ["SEEK_STEPS", { argument: 1 }]],
      JSON.stringify(await page.evaluate(() => globalThis.surfaceEvents)));
  });
});

for (const eventType of ["loadstart", "emptied"]) {
  test(`surface seeking starts a new tap pair after ${eventType}`, async () => {
    await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
      await fixture(page, ({ element, player }, type) => {
        const surface = element.shadowRoot.querySelector("[part=surface]");
        const rect = surface.getBoundingClientRect();
        const tap = (timeStamp) => {
          const event = new PointerEvent("click", {
            bubbles: true, pointerType: "touch", detail: 1, clientX: rect.x + 16, clientY: rect.y + 16,
          });
          Object.defineProperty(event, "timeStamp", { value: timeStamp });
          surface.dispatchEvent(event);
        };
        tap(100);
        player.emit(type);
        tap(200);
        tap(250);
      }, eventType);
      assert.deepEqual(await intents(page), [
        ["TOGGLE_CONTROLS", {}], ["TOGGLE_CONTROLS", {}], ["SEEK_STEPS", { argument: -1 }],
      ]);
    });
  });
}

test("surface seeking drops a tap pair when a press is cancelled or settings change", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await page.locator("lux-player [part=surface]").evaluate((surface) => {
      const rect = surface.getBoundingClientRect();
      const tap = (timeStamp) => {
        const event = new PointerEvent("click", {
          bubbles: true, pointerType: "touch", detail: 1, clientX: rect.x + 16, clientY: rect.y + 16,
        });
        Object.defineProperty(event, "timeStamp", { value: timeStamp });
        surface.dispatchEvent(event);
      };
      tap(100);
      surface.dispatchEvent(new PointerEvent("pointercancel", { bubbles: true, pointerType: "touch" }));
      tap(200);
      globalThis.fixture.player.settings["ui.double_tap_seek.devices"] = [];
      tap(250);
    });
    assert.deepEqual(await intents(page), Array.from({ length: 3 }, () => ["TOGGLE_CONTROLS", {}]));
  });
});

test("a presentation request enters fullscreen from the gesture and the change is reported", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, ({ element }) => {
      globalThis.effects = [];
      element.addEventListener("uieffect", (event) => globalThis.effects.push(event.detail.kind));
    });
    await page.getByRole("button", { name: "Full screen" }).evaluate((node) => {
      node.addEventListener("click", () => globalThis.fixture.ui.emitEffect({ kind: 0, sequence: 1, presentation: 1, enabled: false, text: "" }), { once: true });
    });
    await page.getByRole("button", { name: "Full screen" }).click();
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.deepEqual(await page.evaluate(() => globalThis.effects), [0]);
    await fixture(page, ({ ui }) => { ui.emitEffect({ kind: 0, sequence: 2, presentation: 0, enabled: false, text: "" }); });
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
  });
});

test("a presentation request that the browser refuses reports the unchanged mode and other effects are forwarded", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, ({ element }) => {
      globalThis.effects = [];
      element.requestFullscreen = () => Promise.reject(new Error("denied"));
      element.addEventListener("uieffect", (event) => globalThis.effects.push(event.detail));
    });
    await fixture(page, ({ ui }) => {
      ui.emitEffect({ kind: 0, sequence: 1, presentation: 1, enabled: false, text: "" });
      ui.emitEffect({ kind: 2, sequence: 2, presentation: 0, enabled: false, text: "share" });
    });
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation"));
    assert.deepEqual(await fixture(page, ({ ui }) => ui.calls.filter((call) => call[0] === "presentation")), [["presentation", "INLINE"]]);
    assert.deepEqual((await page.evaluate(() => globalThis.effects)).map((effect) => [effect.kind, effect.text]), [[0, ""], [2, "share"]]);
  });
});

test("the player locale follows the lang attribute and mirrors right-to-left languages", async () => {
  await withPlayer({}, { settings: defaults, attributes: "src=\"https://media.example/a.m3u8\" controls lang=\"ru\"", state: playing }, async (page) => {
    const label = await page.locator("lux-player [part~=play-button]").getAttribute("aria-label");
    const expected = await page.evaluate(async () => (await import("/web/generated/ui_strings.mjs")).uiStrings["control.play"].ru);
    assert.equal(label, expected);
    assert.notEqual(label, "Play");
    await fixture(page, ({ element }) => { element.setAttribute("lang", "ar-XB"); });
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector("[part=root]").getAttribute("dir")), "rtl");
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.shadowRoot.querySelector("[part=bar]")).direction), "rtl");
    assert.match(await page.locator("lux-player [part~=play-button]").getAttribute("aria-label"), /^\[.*\]$/);
  });
});

async function compareControlScreenshot(page, file) {
  const actual = await page.locator("lux-player").screenshot({ animations: "disabled" });
  if (process.env.LUX_UPDATE_RTL_GOLDENS === "1") {
    await writeFile(file, actual);
    return;
  }
  const expected = await readFile(file);
  const changedFraction = await page.evaluate(async ([reference, capture]) => {
    async function pixels(encoded) {
      const image = new Image();
      image.src = `data:image/png;base64,${encoded}`;
      await image.decode();
      const canvas = document.createElement("canvas");
      canvas.width = image.width;
      canvas.height = image.height;
      const context = canvas.getContext("2d");
      context.drawImage(image, 0, 0);
      return context.getImageData(0, 0, canvas.width, canvas.height);
    }
    const [before, after] = await Promise.all([pixels(reference), pixels(capture)]);
    if (before.width !== after.width || before.height !== after.height) {
      return 1;
    }
    let changed = 0;
    for (let i = 0; i < before.data.length; i += 4) {
      if ([0, 1, 2].some((c) => Math.abs(before.data[i + c] - after.data[i + c]) > 40)) {
        changed++;
      }
    }
    return changed / (before.width * before.height);
  }, [expected.toString("base64"), actual.toString("base64")]);
  assert.ok(changedFraction < 0.03, `${file}: ${(changedFraction * 100).toFixed(2)}% changed pixels`);
}

for (const [language, trackLabel] of [["ar", "العربية"], ["he", "עברית"]]) {
  test(`the ${language} player paints and seeks from the selected end of the control bar`, async () => {
    const sections = { position: 25_000_000, buffered: [[35_000_000, 65_000_000]], volume: 0.4 };
    const attributes = `controls lang="${language}"`;
    await withPlayer({ reducedMotion: "reduce", colorScheme: "light", deviceScaleFactor: 1 }, { sections, attributes, settings: { "ui.pip.enabled": false } }, async (page) => {
      assert.equal(await fixture(page, ({ ui }) => ui.options.rtl), true);
      await fixture(page, ({ element }) => { element.cueMarkers = [75]; });
      await page.evaluate(() => {
        const { ui } = globalThis.fixture;
        const controls = structuredClone(ui.sections.controls);
        Object.assign(controls.items.find(({ name }) => name === "skip_ad"), { visible: true, enabled: true });
        ui.update({ controls });
      });
      const track = page.locator("[part=seekbar-track]");
      const bar = page.locator("[part=bar]");
      const seek = page.locator("[part=seek]");
      const root = { id: "captions", kind: "submenu", children: [
        { id: language, kind: "choice", label_key: "menu.literal", label_args: { text: trackLabel }, selected: true, children: [] },
      ] };
      for (const mirror of [true, false]) {
        await update(page, { modes: { control_bar_rtl: mirror }, menu: { open: true, path: [], highlighted: 0, root } });
        assert.equal(await bar.evaluate((node) => getComputedStyle(node).direction), mirror ? "rtl" : "ltr");
        const menu = page.getByRole("menuitemradio", { name: trackLabel });
        assert.equal(await menu.evaluate((node) => getComputedStyle(node).direction), "rtl");
        const play = await page.locator("[part~=play-button]").boundingBox();
        const settings = await page.locator("[part~=settings-button]").boundingBox();
        assert.equal(play.x > settings.x, mirror);
        const panel = await page.locator("[part=menu]").boundingBox();
        assert.equal(panel.x < play.x, mirror);
        const box = await track.boundingBox();
        for (const [part, start, end] of [["played", 0, 0.25], ["buffered", 0.35, 0.65], ["marker", 0.75, 0.75]]) {
          const drawn = await page.locator(`[part=seekbar-${part}]`).boundingBox();
          const offset = mirror ? box.x + box.width - drawn.x - drawn.width : drawn.x - box.x;
          assert.ok(Math.abs(offset / box.width - start) < 0.005, part);
          if (part !== "marker") {
            assert.ok(Math.abs(drawn.width / box.width - (end - start)) < 0.005, part);
          }
        }
        if (browserName === "chromium") {
          const file = resolve(repositoryRoot, `test/web/ui_rtl/${language}-${mirror ? "mirror" : "menus-only"}.png`);
          await compareControlScreenshot(page, file);
        }
        const iconTransform = (control) => page.locator(`[data-control=${control}] .icon`).evaluate((node) => getComputedStyle(node).transform);
        assert.equal(await iconTransform("play_pause"), "none");
        assert.equal(await iconTransform("skip_ad"), "none");
        await update(page, { menu: { open: false } });
        await clearCalls(page);
        await page.mouse.click(box.x + 0.8 * box.width, box.y + box.height / 2);
        const [[kind, { value }]] = await intents(page);
        assert.equal(kind, "SEEK_TO_FRACTION");
        assert.ok(Math.abs(value - (mirror ? 0.2 : 0.8)) < 0.01);
        await fixture(page, ({ ui }) => { ui.handledKeys.delete("ArrowRight"); });
        await seek.press("ArrowRight");
        assert.deepEqual((await intents(page)).at(-1), ["SEEK_STEPS", { argument: mirror ? -1 : 1 }]);
      }
    });
  });
}

test("replacing the UI factory recreates the UI and detaching stops event handling", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await fixture(page, ({ element, ui }) => {
      globalThis.fixture.first = ui;
      element.uiFactory = (target, options) => (globalThis.fixture.ui = new (globalThis.fixture.ui.constructor)(target, options));
    });
    assert.equal(await page.evaluate(() => globalThis.fixture.first.disposed), true);
    assert.equal(await page.evaluate(() => globalThis.fixture.ui !== globalThis.fixture.first), true);
    assert.equal(await page.getByRole("button", { name: "Play" }).count(), 1);
    await fixture(page, ({ element, player }) => {
      globalThis.seen = 0;
      element.addEventListener("pause", () => { globalThis.seen += 1; });
      element.detachPlayer();
      player.emit("pause");
    });
    assert.equal(await page.evaluate(() => globalThis.seen), 0);
    assert.equal(await fixture(page, ({ element }) => element.player), null);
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
  delete ScreenOrientation.prototype.lock;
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

const emitPresentation = (page, presentation, sequence) => fixture(page, ({ ui }, effect) => {
  ui.emitEffect(effect);
}, { kind: 0, sequence, presentation, enabled: false, text: "" });
const reported = (page) => fixture(page, ({ ui }) => ui.calls.filter((call) => call[0] === "presentation").map((call) => call[1]));
const recordResizes = (page) => fixture(page, ({ element }) => {
  globalThis.resizes = [];
  element.addEventListener("presentationresize", (event) => globalThis.resizes.push(event.detail));
});
const viewportSize = (page) => page.evaluate(() => ({ width: window.innerWidth, height: window.innerHeight }));
const frameBox = (page) => fixture(page, ({ element }) => {
  const box = element.shadowRoot.querySelector(".frame").getBoundingClientRect();
  return { x: box.x, y: box.y, width: box.width, height: box.height };
});

test("element fullscreen is the automatic mode in a browser that has the API and raises one resize per transition", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "element");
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
    await emitPresentation(page, 0, 2);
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
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "pseudo");
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").getAttribute("role")), "presentation");
    await recordResizes(page);
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.resizes.length === 1);
    assert.deepEqual(await reported(page), ["FULLSCREEN"]);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").open), true);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").matches(":modal")), true);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").getAttribute("role")), "dialog");
    const label = await fixture(page, ({ element }) => element.shadowRoot.querySelector('[part="root"]').getAttribute("aria-label"));
    assert.ok(label);
    assert.equal(await page.getByRole("dialog", { name: label, exact: true }).count(), 1);
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "hidden");
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, ...(await viewportSize(page)) });
    const resize = (await page.evaluate(() => globalThis.resizes))[0];
    assert.deepEqual([resize.presentation, resize.fullscreenMode, resize.width, resize.height], ["fullscreen", "pseudo", 700, 500]);
    const controls = await page.locator("lux-player [part=controls]").boundingBox();
    assert.ok(controls.y + controls.height <= 500 && controls.y > 250, JSON.stringify(controls));
    assert.equal(await page.locator("lux-player [part=controls]").isVisible(), true);
    assert.equal(await page.evaluate(() => document.fullscreenElement), null);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => globalThis.resizes.length === 2);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").open), false);
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "scroll");
    assert.equal((await page.evaluate(() => globalThis.resizes))[1].width, 640);
    assert.deepEqual(await reported(page), ["FULLSCREEN", "INLINE"]);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").getAttribute("role")), "presentation");
    assert.equal(await page.getByRole("dialog").count(), 0);
  });
});

test("pseudo-fullscreen ends when the browser closes the dialog on its own", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    await fixture(page, ({ element }) => { element.shadowRoot.querySelector(".frame").close(); });
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").open), false);
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "");
  });
});

test("a playback error keeps the exit control reachable in pseudo-fullscreen", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 402, height: 874 } }, config, async (page) => {
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".frame").open);
    const error = { code: 4001, retryable: false };
    await update(page, { modes: { phase: "error", error, presentation: "fullscreen", chrome_visible: true } });
    assert.equal(await page.getByRole("alert").isVisible(), true);
    await page.getByRole("button", { name: "Full screen" }).click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 6 }]]);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => !globalThis.fixture.element.shadowRoot.querySelector(".frame").open);
    await update(page, { modes: { phase: "error", error, presentation: "inline", chrome_visible: true } });
    await page.locator("lux-player [part=controls]").waitFor({ state: "hidden" });
  });
});

test("the playing video keeps its state while the player enters and leaves pseudo-fullscreen", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await fixture(page, ({ element }) => {
      globalThis.removed = 0;
      element.videoElement.addEventListener("emptied", () => { globalThis.removed += 1; });
      element.videoElement.setAttribute("data-keep", "yes");
    });
    await emitPresentation(page, 1, 1);
    await emitPresentation(page, 0, 2);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.isConnected && element.videoElement.getAttribute("data-keep")), "yes");
    assert.equal(await page.evaluate(() => globalThis.removed), 0);
  });
});

test("an iPhone without element fullscreen gets pseudo-fullscreen and a rotate hint in portrait", async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: iphoneSafari }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "pseudo");
    assert.equal(await page.getByRole("button", { name: "Full screen" }).isVisible(), true);
    assert.equal(await page.locator("lux-player [part=rotate-hint]").isHidden(), true);
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, width: 390, height: 844 });
    assert.equal(await page.locator("lux-player [part=rotate-hint]").isVisible(), true);
    assert.match(await page.locator("lux-player [part=rotate-hint]").textContent(), /Rotate your device/);
    await page.setViewportSize({ width: 844, height: 390 });
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, width: 844, height: 390 });
    await page.setViewportSize({ width: 390, height: 844 });
    await page.waitForFunction(() => !globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[part=rotate-hint]").hidden);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").open), false);
  });
});

test("the rotate hint text can be replaced", async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: iphoneSafari }, async (page) => {
    await fixture(page, ({ element }) => { element.labels = { rotateHint: "Turn the phone" }; });
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.equal(await page.locator("lux-player [part=rotate-hint]").textContent(), "Turn the phone");
  });
});

test("native video fullscreen is opt in and an ad break falls back to the automatic mode", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "native_video" }, state: playing, init: iphoneSafari };
  await withPlayer(iphone, config, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "native-video");
    await fixture(page, ({ element }) => {
      globalThis.entered = 0;
      element.videoElement.webkitEnterFullscreen = () => { globalThis.entered += 1; element.videoElement.dispatchEvent(new Event("webkitbeginfullscreen")); };
      element.videoElement.webkitExitFullscreen = () => element.videoElement.dispatchEvent(new Event("webkitendfullscreen"));
    });
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.equal(await page.evaluate(() => globalThis.entered), 1);
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "native-video");
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "INLINE"));
    await update(page, { modes: { ad: { active: true, owner: "ui", skip: "not_skippable", phase: "playing", provider_owns_skip: false, show_countdown: true, show_pod_position: true, countdown_seconds: 0, pod_index: 0, pod_size: 0 } } });
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "pseudo");
  });
});

test("the fullscreen control is hidden where no fullscreen exists", async () => {
  await withPlayer({}, { settings: defaults, state: playing, init: noFullscreen }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), null);
    assert.equal(await page.locator("lux-player [part~=fullscreen-button]").count(), 1);
    assert.equal(await page.locator("lux-player [part~=fullscreen-button]").isHidden(), true);
    await assert.rejects(page.evaluate(() => globalThis.fixture.element.requestFullscreen()), /Fullscreen is not available/);
  });
});

const portraitOrientationLock = () => {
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
  Object.defineProperty(HTMLVideoElement.prototype, "videoWidth", { get: () => 720, configurable: true });
  Object.defineProperty(HTMLVideoElement.prototype, "videoHeight", { get: () => 1280, configurable: true });
};

async function enterAndLeaveFullscreen(page, expectedCalls) {
  await emitPresentation(page, 1, 1);
  await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
  await page.waitForFunction((count) => globalThis.orientationCalls.length === count, expectedCalls);
  const entered = await page.evaluate(() => [...globalThis.orientationCalls]);
  await emitPresentation(page, 0, 2);
  await page.waitForFunction(() => document.fullscreenElement === null);
  return entered;
}

test("a phone locks landscape in element fullscreen by default and unlocks on exit", async () => {
  const config = { settings: defaults, state: playing, init: orientationLock };
  await withPlayer(iphone, config, async (page) => {
    assert.deepEqual(await enterAndLeaveFullscreen(page, 1), [["lock", "landscape"]]);
    await page.waitForFunction(() => globalThis.orientationCalls.length === 2);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), [["lock", "landscape"], ["unlock"]]);
  });
});

test("a phone follows the video shape under the content setting", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.lock_orientation": "content" }, state: playing, init: portraitOrientationLock };
  await withPlayer(iphone, config, async (page) => {
    assert.deepEqual(await enterAndLeaveFullscreen(page, 1), [["lock", "portrait"]]);
  });
});

test("a phone is left alone under the none setting and a desktop is never locked", async () => {
  const none = { settings: { ...defaults, "ui.fullscreen.lock_orientation": "none" }, state: playing, init: orientationLock };
  await withPlayer(iphone, none, async (page) => {
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => document.fullscreenElement === null);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), []);
  });
  const desktop = { settings: { ...defaults, "ui.fullscreen.lock_orientation": "landscape" }, state: playing, init: orientationLock };
  await withPlayer({ viewport: { width: 800, height: 600 } }, desktop, async (page) => {
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => document.fullscreenElement === null);
    assert.deepEqual(await page.evaluate(() => globalThis.orientationCalls), []);
  });
});

async function swipeOnSurface(page, { from, to, steps = 8 }) {
  await page.evaluate(([start, end, count]) => {
    const surface = globalThis.fixture.element.shadowRoot.querySelector(".surface");
    const fire = (type, x, y) => surface.dispatchEvent(new PointerEvent(type, {
      pointerId: 7, pointerType: "touch", isPrimary: true, clientX: x, clientY: y, bubbles: true, composed: true,
    }));
    fire("pointerdown", start[0], start[1]);
    for (let step = 1; step <= count; step += 1) {
      fire("pointermove", start[0] + ((end[0] - start[0]) * step) / count, start[1] + ((end[1] - start[1]) * step) / count);
    }
    fire("pointerup", end[0], end[1]);
  }, [from, to, steps]);
}

test("a swipe up enters fullscreen and a swipe down leaves it when the gesture is on", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.swipe_gesture": true }, state: playing, init: orientationLock };
  await withPlayer(iphone, config, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".root").hasAttribute("data-swipe")), true);
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element.shadowRoot.querySelector(".surface")).touchAction), "pan-x pinch-zoom");
    await clearCalls(page);
    await swipeOnSurface(page, { from: [200, 300], to: [205, 160] });
    assert.deepEqual(await intents(page), [["TOGGLE_FULLSCREEN", {}]]);
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await clearCalls(page);
    await swipeOnSurface(page, { from: [200, 300], to: [205, 160] });
    assert.deepEqual(await intents(page), []);
    await swipeOnSurface(page, { from: [200, 300], to: [195, 440] });
    assert.deepEqual(await intents(page), [["TOGGLE_FULLSCREEN", {}]]);
  });
});

test("the swipe leaves scrolling, edge gestures and taps alone", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.swipe_gesture": true }, state: playing, init: orientationLock };
  await withPlayer(iphone, config, async (page) => {
    await clearCalls(page);
    await swipeOnSurface(page, { from: [200, 300], to: [200, 270] });
    await swipeOnSurface(page, { from: [200, 300], to: [320, 190] });
    await swipeOnSurface(page, { from: [200, 835], to: [200, 600] });
    await swipeOnSurface(page, { from: [200, 8], to: [200, 300] });
    assert.deepEqual(await intents(page), []);
    await page.evaluate(() => {
      const surface = globalThis.fixture.element.shadowRoot.querySelector(".surface");
      const fire = (type, id, y, primary) => surface.dispatchEvent(new PointerEvent(type, {
        pointerId: id, pointerType: "touch", isPrimary: primary, clientX: 200, clientY: y, bubbles: true, composed: true,
      }));
      fire("pointerdown", 1, 300, true);
      fire("pointerdown", 2, 300, false);
      fire("pointerup", 1, 100, true);
    });
    assert.deepEqual(await intents(page), []);
  });
});

test("without the gesture setting a swipe does nothing and the surface keeps page scrolling", async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: orientationLock }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".root").hasAttribute("data-swipe")), false);
    assert.notEqual(await fixture(page, ({ element }) => getComputedStyle(element.shadowRoot.querySelector(".surface")).touchAction), "pan-x pinch-zoom");
    await clearCalls(page);
    await swipeOnSurface(page, { from: [200, 300], to: [205, 160] });
    assert.deepEqual(await intents(page), []);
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
  await fixture(page, ({ element }) => {
    element.videoElement.muted = true;
    element.videoElement.srcObject = window.streamForVideo();
    return element.videoElement.play();
  });
  await page.waitForFunction(() => globalThis.fixture.element.videoElement.readyState >= 2);
}

test("the picture-in-picture button enters and leaves picture-in-picture on the video and suspends nothing it should not", async () => {
  await withPlayer({}, { settings: defaults, state: playing, init: streamVideo }, async (page) => {
    await playStream(page);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.disablePictureInPicture), false);
    const button = page.locator("lux-player [part~=pip-button]");
    assert.equal(await button.isVisible(), true);
    assert.equal(await button.getAttribute("aria-label"), "Picture in picture");
    assert.equal(await button.getAttribute("aria-pressed"), "false");
    await clearCalls(page);
    await button.click();
    assert.deepEqual(await intents(page), [["ACTIVATE", { argument: 10 }]]);
    await emitPresentation(page, 2, 1);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === globalThis.fixture.element.videoElement);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "PICTURE_IN_PICTURE"));
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === null);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.filter((call) => call[0] === "presentation").at(-1)[1] === "INLINE");
  });
});

test("picture-in-picture entered from fullscreen is reported once and a fullscreen request leaves it first", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing, init: streamVideo }, async (page) => {
    await playStream(page);
    await emitPresentation(page, 2, 1);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement !== null);
    await emitPresentation(page, 1, 2);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.pictureInPictureElement === null);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    assert.equal((await reported(page)).at(-1), "FULLSCREEN");
  });
});

test("the picture-in-picture label an application sets replaces the catalogue one", async () => {
  await withPlayer({}, { settings: defaults, state: playing, init: streamVideo }, async (page) => {
    await fixture(page, ({ element }) => { element.labels = { pictureInPicture: "Float" }; });
    assert.equal(await page.locator("lux-player [part~=pip-button]").getAttribute("aria-label"), "Float");
  });
});

test("the picture-in-picture button is hidden when the setting turns it off or the browser lacks the API", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.pip.enabled": false }, state: playing, init: streamVideo }, async (page) => {
    assert.equal(await page.locator("lux-player [part~=pip-button]").isHidden(), true);
    assert.equal(await fixture(page, ({ element }) => element.videoElement.disablePictureInPicture), true);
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
    await fixture(page, ({ element }) => {
      element.videoElement.requestPictureInPicture = () => Promise.reject(new DOMException("no", "NotAllowedError"));
    });
    await emitPresentation(page, 2, 1);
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
    await fixture(page, ({ element }) => { element.detachPlayer(); });
    assert.equal(await page.evaluate(() => window.sessionHandlers.get("enterpictureinpicture")), null);
  });
});

test("removing the player from the page while in pseudo-fullscreen restores the page", async () => {
  const config = { settings: { ...defaults, "ui.fullscreen.mode": "pseudo" }, state: playing };
  await withPlayer({ viewport: { width: 700, height: 500 } }, config, async (page) => {
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    await fixture(page, ({ element }) => { element.remove(); });
    assert.equal(await page.evaluate(() => document.documentElement.style.overflow), "");
    assert.equal((await reported(page)).at(-1), "INLINE");
  });
});

test("ui.motion.reduce decides whether the controls fade, whatever the system preference", async () => {
  const motion = (page) => fixture(page, ({ element }) => element.shadowRoot.querySelector(".root").getAttribute("data-motion"));
  const transition = (page) => fixture(page, ({ element }) => getComputedStyle(element.shadowRoot.querySelector(".controls")).transitionProperty);
  await withPlayer({ reducedMotion: "no-preference" }, { settings: { ...defaults, "ui.motion.reduce": "always" }, state: playing }, async (page) => {
    assert.equal(await motion(page), "reduced");
    assert.equal(await transition(page), "none");
    await fixture(page, ({ player }) => { player.settings["ui.motion.reduce"] = "platform"; });
    await update(page, { modes: { chrome_visible: false } });
    assert.equal(await motion(page), null);
    assert.notEqual(await transition(page), "none");
  });
  await withPlayer({ reducedMotion: "reduce" }, { settings: { ...defaults, "ui.motion.reduce": "never" }, state: playing }, async (page) => {
    assert.equal(await motion(page), "full");
    assert.notEqual(await transition(page), "none");
  });
  await withPlayer({ reducedMotion: "reduce" }, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await motion(page), null);
    assert.equal(await transition(page), "none");
  });
});

const fontFace = (name, url) => `@font-face { font-family: "${name}"; src: url("${url}"); }`;
const useFont = (page, css) => page.addStyleTag({ content: css });
const timeWidth = (page) => page.locator("lux-player .time").evaluate((node) => {
  const range = document.createRange();
  range.selectNodeContents(node);
  return range.getBoundingClientRect().width;
});

test("the player text uses the font of the host page with the default token", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await useFont(page, `${fontFace("Host Inter", "/inter.ttf")} body { font-family: "Host Inter", serif; }`);
    await page.evaluate(() => document.fonts.ready);
    const families = await page.evaluate(() => {
      const element = document.querySelector("lux-player");
      const time = element.shadowRoot.querySelector(".time");
      return [getComputedStyle(document.body).fontFamily, getComputedStyle(element).fontFamily, getComputedStyle(time).fontFamily];
    });
    assert.equal(families[1], families[0]);
    assert.equal(families[2], families[0]);
    assert.match(families[2], /Host Inter/);
  });
});

for (const [name, url] of [["with", "/inter.ttf"], ["without", "/inter-without-tnum.ttf"]]) {
  test(`the time display keeps its width from 0:00 to 59:59 with a font ${name} tabular figures`, async () => {
    await withPlayer({}, { settings: defaults, state: { ...playing, duration: 3600 }, sections: { duration: 3_600_000_000 } }, async (page) => {
      await useFont(page, `${fontFace("Clock Face", url)} body { font-family: "Clock Face", serif; }`);
      await page.evaluate(() => document.fonts.load('16px "Clock Face"'));
      await page.evaluate(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done))));
      const measure = async (seconds) => {
        await update(page, { seek_bar: { playhead: { position_us: seconds * 1_000_000, rate: 0, anchor_us: 0 } } });
        return timeWidth(page);
      };
      const short = new Set();
      for (const seconds of [0, 71, 284, 427, 488, 599]) {
        short.add(Math.round((await measure(seconds)) * 100));
      }
      const long = new Set();
      for (const seconds of [600, 671, 1668, 2706, 3599]) {
        long.add(Math.round((await measure(seconds)) * 100));
      }
      assert.equal(short.size, 1, [...short].join());
      assert.equal(long.size, 1, [...long].join());
    });
  });
}

const ipad = {
  viewport: { width: 1024, height: 768 },
  deviceScaleFactor: 2,
  isMobile: true,
  hasTouch: true,
  userAgent: "Mozilla/5.0 (iPad; CPU OS 18_0 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Mobile/15E148 Safari/604.1",
};

const pixel = {
  viewport: { width: 412, height: 915 },
  deviceScaleFactor: 2.625,
  isMobile: true,
  hasTouch: true,
  userAgent: "Mozilla/5.0 (Linux; Android 15; Pixel 9) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/141.0.0.0 Mobile Safari/537.36",
};

const creativeColour = [255, 0, 255];
const isCreative = ([red, green, blue]) => red === creativeColour[0] && green === creativeColour[1] && blue === creativeColour[2];
const nextFrames = (page) => page.evaluate(() => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve))));
const placeCreative = (page) => fixture(page, ({ element }, colour) => {
  const node = document.createElement("div");
  node.setAttribute("data-creative", "");
  node.style.cssText = `position:absolute;inset:0;background:rgb(${colour.join(",")})`;
  element.adContainer.append(node);
}, creativeColour);

async function checkAdBreakLayout(page, expected) {
  await nextFrames(page);
  const box = await rects(page);
  const where = JSON.stringify(box);
  assert.equal(box.container.top, box.root.top, where);
  assert.equal(box.container.left, box.root.left, where);
  assert.equal(box.container.right, box.root.right, where);
  assert.ok(box.container.bottom <= box.band.top + 0.5, where);
  assert.ok(box.band.bottom <= box.controls.top + 0.5, where);
  assert.ok(box.controls.bottom <= box.root.bottom + 0.5, where);
  assert.deepEqual([box.root.right - box.root.left, box.root.bottom - box.root.top], expected, where);
  const probe = await fixture(page, async ({ element }) => {
    const { probeAdLayering } = await import("/web/ima_layering_probe.mjs");
    return probeAdLayering({ container: element.adContainer, steps: 8 });
  });
  assert.equal(probe.clear, true, JSON.stringify(probe.obstructions));
  const picture = decodePng(await page.screenshot({ scale: "css" }));
  const inside = (area, fraction) => [Math.round(area.left + (area.right - area.left) * fraction), Math.round(area.top + (area.bottom - area.top) * fraction)];
  for (const fraction of [0.02, 0.5, 0.98]) {
    const [x, y] = inside(box.container, fraction);
    assert.ok(isCreative(picture.pixel(x, y)), `creative at ${x},${y} in ${where}`);
  }
  for (const part of ["band", "controls"]) {
    const [x, y] = inside(box[part], 0.5);
    assert.ok(!isCreative(picture.pixel(x, y)), `${part} at ${x},${y} in ${where}`);
  }
  return box;
}

const refit = (box, fullscreen) => ({ width: Math.round(box.container.right - box.container.left), height: Math.round(box.container.bottom - box.container.top), fullscreen });
const lastRefit = (page) => page.evaluate(() => globalThis.refits.at(-1));

const fullscreenDevices = [
  ["a desktop browser", { viewport: { width: 800, height: 600 } }, undefined, [800, 600], [640, 360]],
  ["an iPad", ipad, undefined, [1024, 768], [640, 360]],
  ["an Android phone", pixel, orientationLock, [412, 915], [396, 222.75]],
];

for (const [name, device, init, full, inline] of fullscreenDevices) {
  test(`an ad break keeps its creative, band and controls visible through fullscreen on ${name}`, { skip: device.isMobile === true && browserName !== "chromium" }, async () => {
    await withPlayer(device, { settings: defaults, state: playing, init: init ?? null }, async (page) => {
      await attachRefitRecorder(page);
      await startAdBreak(page);
      await placeCreative(page);
      const before = await checkAdBreakLayout(page, inline);
      assert.deepEqual(await lastRefit(page), refit(before, false));
      await emitPresentation(page, 1, 1);
      await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
      await page.waitForFunction((size) => globalThis.fixture.element.shadowRoot.querySelector(".root").getBoundingClientRect().width === size, full[0]);
      const entered = await checkAdBreakLayout(page, full);
      assert.deepEqual(await lastRefit(page), refit(entered, true));
      assert.equal(await fixture(page, ({ element }) => element.adContainer.hasAttribute("data-active")), true);
      await emitPresentation(page, 0, 2);
      await page.waitForFunction(() => document.fullscreenElement === null);
      await page.waitForFunction((size) => globalThis.fixture.element.shadowRoot.querySelector(".root").getBoundingClientRect().width === size, inline[0]);
      const left = await checkAdBreakLayout(page, inline);
      assert.deepEqual(await lastRefit(page), refit(left, false));
      await page.evaluate(() => globalThis.fixture.session.destroy());
    });
  });
}

const podPositions = [
  { pod_index: 1, pod_size: 1, skip: "not_skippable" },
  { pod_index: 1, pod_size: 3, skip: "waiting" },
  { pod_index: 2, pod_size: 3, skip: "available" },
  { pod_index: 3, pod_size: 3, skip: "available" },
];

const placeAdControls = (page) => fixture(page, ({ element }) => {
  globalThis.adClicks = [];
  element.adContainer.replaceChildren();
  for (const [name, anchor] of [["skip", "right:0;bottom:0"], ["learn-more", "left:0;top:0"]]) {
    const button = document.createElement("button");
    button.textContent = name;
    button.style.cssText = "position:absolute;width:90px;height:40px;" + anchor;
    button.addEventListener("click", () => globalThis.adClicks.push(name));
    element.adContainer.append(button);
  }
});

const pressAdControl = async (page, device, name) => {
  const box = await page.locator(`lux-player button:text-is("${name}")`).boundingBox();
  const x = box.x + box.width / 2;
  const y = box.y + box.height / 2;
  if (device.hasTouch === true) {
    await page.touchscreen.tap(x, y);
  } else {
    await page.mouse.click(x, y);
  }
};

for (const [name, device, init] of [
  ["a desktop browser", { viewport: { width: 800, height: 600 } }, undefined],
  ["an iPad", ipad, undefined],
  ["an Android phone", pixel, orientationLock],
]) {
  test(`at every pod position the container is clear and Skip and Learn more receive real input on ${name}`, { skip: device.isMobile === true && browserName !== "chromium" && "Requires Chromium touch event injection" }, async () => {
    await withPlayer(device, { settings: defaults, state: playing, init: init ?? null }, async (page) => {
      await startAdBreak(page);
      for (const position of podPositions) {
        await update(page, { modes: { ad: { ...adMode, ...position } } });
        await placeAdControls(page);
        await nextFrames(page);
        const probe = await fixture(page, async ({ element }) => {
          const { probeAdLayering } = await import("/web/ima_layering_probe.mjs");
          return probeAdLayering({ container: element.adContainer, steps: 8 });
        });
        const where = JSON.stringify({ position, obstructions: probe.obstructions });
        assert.equal(probe.clear, true, where);
        for (const control of ["skip", "learn-more"]) {
          await pressAdControl(page, device, control);
        }
        assert.deepEqual(await page.evaluate(() => globalThis.adClicks), ["skip", "learn-more"], where);
      }
    });
  });
}

test("an ad break that starts while the player is already fullscreen fills it", async () => {
  await withPlayer({ viewport: { width: 800, height: 600 } }, { settings: defaults, state: playing }, async (page) => {
    await attachRefitRecorder(page);
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    await startAdBreak(page);
    await placeCreative(page);
    const box = await checkAdBreakLayout(page, [800, 600]);
    assert.equal(box.container.top, 0);
    await page.evaluate(() => globalThis.fixture.session.destroy());
  });
});

const safeAreas = (page, insets) => page.context().newCDPSession(page).then((session) => session.send("Emulation.setSafeAreaInsetsOverride", { insets }));

test("an ad break in iPhone pseudo-fullscreen stays inside the safe area in portrait and landscape", { skip: browserName !== "chromium" }, async () => {
  await withPlayer(iphone, { settings: defaults, state: playing, init: iphoneSafari }, async (page) => {
    await safeAreas(page, { top: 47, bottom: 34, left: 0, right: 0 });
    await attachRefitRecorder(page);
    await startAdBreak(page);
    await placeCreative(page);
    await emitPresentation(page, 1, 1);
    await page.waitForFunction(() => globalThis.fixture.ui.calls.some((call) => call[0] === "presentation" && call[1] === "FULLSCREEN"));
    assert.equal(await fixture(page, ({ element }) => element.fullscreenMode), "pseudo");
    assert.deepEqual(await frameBox(page), { x: 0, y: 0, width: 390, height: 844 });
    await nextFrames(page);
    let box = await rects(page);
    assert.deepEqual([box.root.top, box.root.bottom, box.root.left, box.root.right], [47, 810, 0, 390]);
    await checkAdBreakLayout(page, [390, 763]);
    let picture = decodePng(await page.screenshot({ scale: "css" }));
    for (const y of [2, 30, 46, 811, 830, 842]) {
      assert.ok(!isCreative(picture.pixel(195, y)), `the creative is outside the safe area at y ${y}`);
    }
    assert.deepEqual(await lastRefit(page), refit(box, true));
    await safeAreas(page, { top: 0, bottom: 21, left: 47, right: 47 });
    await page.setViewportSize({ width: 844, height: 390 });
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".root").getBoundingClientRect().width === 750);
    box = await checkAdBreakLayout(page, [750, 369]);
    assert.deepEqual([box.root.left, box.root.right, box.root.top, box.root.bottom], [47, 797, 0, 369]);
    picture = decodePng(await page.screenshot({ scale: "css" }));
    for (const x of [2, 30, 46, 798, 820, 842]) {
      assert.ok(!isCreative(picture.pixel(x, 100)), `the creative is outside the safe area at x ${x}`);
    }
    assert.equal((await lastRefit(page)).fullscreen, true);
    await emitPresentation(page, 0, 2);
    await page.waitForFunction(() => globalThis.refits.at(-1).fullscreen === false);
    assert.equal(await fixture(page, ({ element }) => element.shadowRoot.querySelector(".frame").open), false);
    await page.evaluate(() => globalThis.fixture.session.destroy());
  });
});

const hostBox = (page) => fixture(page, ({ element }) => (({ width, height }) => [Math.round(width), Math.round(height)])(element.getBoundingClientRect()));
const hostRatio = (page) => fixture(page, ({ element }) => getComputedStyle(element).aspectRatio);
const resize = (page, size) => page.evaluate((value) => globalThis.fixture.ui.update({ size: value }), size);
const latched = (width, height) => ({ latched: true, aspect_ratio: { width, height } });
const countTransitions = (page) => fixture(page, ({ element }) => (
  globalThis.fixture.transitions = 0,
  element.addEventListener("transitionrun", (event) => {
    if (event.target === element && event.propertyName === "aspect-ratio") globalThis.fixture.transitions += 1;
  }),
  0
));
const transitions = (page) => page.evaluate(() => globalThis.fixture.transitions);
const settled = (page, ratio) => page.waitForFunction(
  (wanted) => getComputedStyle(globalThis.fixture.element).aspectRatio === wanted, ratio);
const still = { reducedMotion: "reduce" };

test("the host takes the preferred aspect ratio from the size section", async () => {
  const sections = { size: { mode: "fixed", latched: false, aspect_ratio: { width: 4, height: 3 } } };
  await withPlayer(still, { settings: defaults, state: playing, sections }, async (page) => {
    assert.equal(await hostRatio(page), "4 / 3");
    assert.deepEqual(await hostBox(page), [640, 480]);
    for (const [ratio, height] of [[[16, 9], 360], [[1, 1], 640], [[64, 27], 270], [[9, 16], 1138]]) {
      await resize(page, { mode: "dynamic", ...latched(...ratio) });
      assert.equal(await hostRatio(page), `${ratio[0]} / ${ratio[1]}`);
      assert.deepEqual(await hostBox(page), [640, height]);
      const inner = await fixture(page, ({ element }) => [".root", ".surface"].map((selector) =>
        Math.round(element.shadowRoot.querySelector(selector).getBoundingClientRect().height)));
      assert.deepEqual(inner, [height, height]);
    }
  });
});

test("an explicit host size or aspect ratio always wins over the size section", async () => {
  const sections = { size: latched(9, 16) };
  await withPlayer(still, { settings: defaults, state: playing, sections }, async (page) => {
    await fixture(page, ({ element }) => (element.style.width = '400px', element.style.height = '300px', 0));
    assert.deepEqual(await hostBox(page), [400, 300]);
    await resize(page, latched(1, 1));
    assert.deepEqual(await hostBox(page), [400, 300]);
    await fixture(page, ({ element }) => (element.style.width = '', element.style.height = '270px', 0));
    assert.deepEqual(await hostBox(page), [270, 270]);
    await fixture(page, ({ element }) => (element.style.height = '', element.style.width = '640px', element.style.aspectRatio = '', 0));
    await page.addStyleTag({ content: "lux-player { aspect-ratio: 4 / 3; }" });
    await resize(page, latched(9, 16));
    assert.equal(await hostRatio(page), "4 / 3");
    assert.deepEqual(await hostBox(page), [640, 480]);
  });
});

test("a new ratio is one transition of the medium duration", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    assert.equal(await fixture(page, ({ element }) => element.getAnimations().length), 0);
    await countTransitions(page);
    await resize(page, { mode: "dynamic", ...latched(4, 3) });
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element).transitionDuration), "0.2s");
    assert.equal(await fixture(page, ({ element }) => getComputedStyle(element).transitionProperty), "aspect-ratio");
    await settled(page, "4 / 3");
    await resize(page, latched(4, 3));
    await page.evaluate(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done))));
    assert.equal(await transitions(page), 1);
  });
});

test("reduced motion applies a new ratio immediately", async () => {
  const cases = [
    [{ reducedMotion: "reduce" }, "platform", 0],
    [{ reducedMotion: "no-preference" }, "always", 0],
    [{ reducedMotion: "reduce" }, "never", 1],
  ];
  for (const [options, preference, expected] of cases) {
    const settings = { ...defaults, "ui.motion.reduce": preference };
    await withPlayer(options, { settings, state: playing }, async (page) => {
      if (preference === "never") {
        await page.evaluate(() => document.documentElement.setAttribute("data-lux-motion", "full"));
      }
      await countTransitions(page);
      await resize(page, latched(4, 3));
      if (expected === 0) {
        assert.deepEqual(await hostBox(page), [640, 480], preference);
      }
      await settled(page, "4 / 3");
      assert.equal(await transitions(page), expected, preference);
    });
  }
});

test("full screen and picture-in-picture leave the host ratio alone", async () => {
  await withPlayer({}, { settings: defaults, state: playing, sections: { size: latched(4, 3) } }, async (page) => {
    await countTransitions(page);
    await resize(page, { active: false, ...latched(1, 1) });
    assert.equal(await hostRatio(page), "4 / 3");
    assert.deepEqual(await hostBox(page), [640, 480]);
    await resize(page, { active: true });
    assert.equal(await hostRatio(page), "1 / 1");
    assert.deepEqual(await hostBox(page), [640, 640]);
    assert.equal(await transitions(page), 0);
  });
});

test("a UI that starts inactive keeps the default shape until the section applies", async () => {
  const sections = { size: { active: false, ...latched(1, 1) } };
  await withPlayer({}, { settings: defaults, state: playing, sections }, async (page) => {
    assert.equal(await hostRatio(page), "auto");
    assert.deepEqual(await hostBox(page), [640, 360]);
    await resize(page, { active: true });
    assert.deepEqual(await hostBox(page), [640, 640]);
  });
});

test("detaching the player restores the default shape", async () => {
  await withPlayer({}, { settings: defaults, state: playing, sections: { size: latched(1, 1) } }, async (page) => {
    assert.deepEqual(await hostBox(page), [640, 640]);
    await fixture(page, ({ element }) => (element.player = null, 0));
    assert.equal(await hostRatio(page), "auto");
    assert.deepEqual(await hostBox(page), [640, 360]);
  });
});

test("the mobile layout keeps its controls inside the preferred shape", async () => {
  const sections = { layout: "mobile", size: latched(4, 3) };
  await withPlayer({}, { settings: defaults, state: playing, sections }, async (page) => {
    assert.deepEqual(await hostBox(page), [640, 480]);
    const controls = await fixture(page, ({ element }) => (() => {
      const host = element.getBoundingClientRect();
      const box = element.shadowRoot.querySelector(".controls").getBoundingClientRect();
      return { inside: box.top >= host.top && box.bottom <= host.bottom + 1, atBottom: Math.abs(box.bottom - host.bottom) <= 1 };
    })());
    assert.deepEqual(controls, { inside: true, atBottom: true });
    await fixture(page, ({ element }) => (element.style.width = '320px', 0));
    await resize(page, latched(32, 9));
    await settled(page, "32 / 9");
    await page.waitForFunction(() => globalThis.fixture.element.getBoundingClientRect().height > 100);
    const narrow = await fixture(page, ({ element }) => (() => {
      const host = element.getBoundingClientRect();
      const bar = element.shadowRoot.querySelector(".controls").getBoundingClientRect();
      return { grew: host.height > 320 * 9 / 32, inside: bar.bottom <= host.bottom + 1, exposed: Math.round(bar.top - host.top) };
    })());
    assert.deepEqual({ ...narrow, exposed: narrow.exposed >= 44 }, { grew: true, inside: true, exposed: true }, JSON.stringify(narrow));
    await fixture(page, ({ element }) => (element.style.height = '100px', 0));
    assert.deepEqual(await hostBox(page), [320, 100]);
    const short = await fixture(page, ({ element }) => (() => {
      const host = element.getBoundingClientRect();
      const heights = [".surface", ".captions"].map((selector) =>
        Math.round(element.shadowRoot.querySelector(selector).getBoundingClientRect().height));
      return { exposed: Math.round(element.shadowRoot.querySelector(".controls").getBoundingClientRect().top - host.top), heights,
        spills: document.elementFromPoint(host.left + 5, host.bottom + 5) === element };
    })());
    assert.deepEqual(short, { exposed: 44, heights: [100, 100], spills: false });
  });
});

test("a short player at the narrowest ratio is never lower than four targets", async () => {
  await withPlayer(still, { settings: defaults, state: playing, sections: { size: latched(32, 9) } }, async (page) => {
    await settled(page, "32 / 9");
    await page.waitForFunction(() => Math.round(globalThis.fixture.element.getBoundingClientRect().height) === 180);
    await fixture(page, ({ element }) => (element.style.width = '320px', 0));
    assert.deepEqual(await hostBox(page), [320, 176]);
  });
});

test("a sized mobile player gives an ad break the whole 16:9 box", async () => {
  const sections = { layout: "mobile", size: latched(16, 9) };
  await withPlayer(still, { settings: defaults, state: playing, sections }, async (page) => {
    await fixture(page, ({ element }) => (element.style.width = '400px', 0));
    assert.deepEqual(await hostBox(page), [400, 225]);
    await update(page, { modes: { ad: { ...adMode, active: true } } });
    await page.locator("lux-player [part=root][data-ad]").waitFor({ state: "attached" });
    const ad = await rects(page);
    assert.ok(ad.container.bottom - ad.container.top >= 225, JSON.stringify(ad));
    await update(page, { modes: { ad: { ...adMode, active: false } } });
    assert.deepEqual(await hostBox(page), [400, 225]);
  });
});

const addSkipButton = (page) => fixture(page, ({ element }) => {
  element.adContainer.append(Object.assign(document.createElement("button"), { id: "skip", textContent: "Skip" }));
});
const handFocus = (page, options = {}) => fixture(page, ({ element }, handOptions) => element.handFocusToAd(() => {
  element.shadowRoot.getElementById("skip").focus();
  return true;
}, handOptions), options);
const returnFocus = (page) => fixture(page, ({ element }) => element.returnFocusFromAd());
const focusedIn = (page) => fixture(page, ({ element }) => (element.shadowRoot.activeElement?.id || element.shadowRoot.activeElement?.getAttribute("data-control")) ?? element.shadowRoot.activeElement?.getAttribute("part") ?? document.activeElement?.id);

test("focus moves to the ad for keyboard users and returns to where it was", async () => {
  await withPlayer({}, { settings: defaults, state: playing }, async (page) => {
    await addSkipButton(page);
    assert.equal(await handFocus(page), false);
    assert.equal(await returnFocus(page), false);
    await page.locator("lux-player [data-control=mute]").focus();
    assert.equal(await handFocus(page), true);
    assert.equal(await focusedIn(page), "skip");
    assert.equal(await returnFocus(page), true);
    assert.equal(await focusedIn(page), "mute");
    assert.equal(await returnFocus(page), false);
    await update(page, { focus: { target: "mute" } });
    assert.equal(await handFocus(page), true);
    await update(page, { focus: { target: "mute" } });
    assert.equal(await focusedIn(page), "skip");
    assert.equal(await returnFocus(page), true);
    await page.getByRole("button", { name: "Play" }).click();
    assert.equal(await handFocus(page), false);
    await page.evaluate(() => document.body.append(Object.assign(document.createElement("button"), { id: "outside", textContent: "Outside" })));
    await page.locator("#outside").focus();
    assert.equal(await handFocus(page), false);
    assert.equal(await handFocus(page, { requested: true }), true);
    assert.equal(await focusedIn(page), "skip");
    assert.equal(await returnFocus(page), true);
    assert.equal(await page.evaluate(() => document.activeElement.id), "outside");
    assert.equal(await handFocus(page, { requested: true }), true);
    await page.locator("#outside").focus();
    assert.equal(await returnFocus(page), false);
    assert.equal(await page.evaluate(() => document.activeElement.id), "outside");
  });
});

test("on the tv layout an unfocused page hands focus to the ad and ArrowUp asks for it again", async () => {
  await withPlayer({}, { settings: { ...defaults, "ui.spatial_navigation": "on" }, state: playing }, async (page) => {
    await addSkipButton(page);
    assert.equal(await handFocus(page), true);
    assert.equal(await focusedIn(page), "skip");
    assert.equal(await returnFocus(page), true);
    assert.equal(await focusedIn(page), "root");
    await fixture(page, ({ element }) => {
      globalThis.fixture.requests = 0;
      element.addEventListener("adfocusrequest", (event) => { globalThis.fixture.requests += 1; if (globalThis.fixture.accept) event.preventDefault(); });
    });
    const requests = () => page.evaluate(() => globalThis.fixture.requests);
    await clearCalls(page);
    await page.keyboard.press("ArrowUp");
    assert.equal(await requests(), 0);
    await startAdBreak(page);
    await clearCalls(page);
    await page.keyboard.press("ArrowUp");
    assert.equal(await requests(), 1);
    const unhandled = (await rawIntents(page)).length + (await keys(page)).length;
    assert.ok(unhandled > 0);
    await page.evaluate(() => {
      globalThis.fixture.accept = true;
    });
    await clearCalls(page);
    await page.keyboard.press("ArrowUp");
    assert.equal(await requests(), 2);
    assert.deepEqual(await rawIntents(page), []);
    assert.deepEqual(await keys(page), []);
  });
});
