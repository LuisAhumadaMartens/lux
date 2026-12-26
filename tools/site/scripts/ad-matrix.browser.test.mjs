import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, join, resolve, sep } from "node:path";
import { after, before, describe, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

import { contextOptions as demoContextOptions } from "../demo/profiles.mjs";
import {
  AD_HOST, applicable, browsers, omidScript, profiles, resultReport, scenarios, thrownByImaSdk, vast, vastPod, vmap,
  writeReport,
} from "./ad-matrix.mjs";
import { eventSequence, goldenEventTypes, goldenResponse, goldenTags, requestTally } from "./ad-matrix-golden.mjs";
import goldens from "./ad-matrix-golden.json" with { type: "json" };

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const browserName = process.env.LUX_BROWSER ?? "chromium";
const resultDirectory = process.env.LUX_AD_MATRIX_RESULT_DIR;
const traceDirectory = process.env.LUX_AD_MATRIX_TRACE_DIR;
const canaryDrill = process.env.LUX_AD_MATRIX_CANARY === "1";
const live = process.env.LUX_AD_MATRIX_LIVE === "1";
const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";
const AD_TIMEOUT = 30000;

const liveTags = Object.freeze({
  skippable: "https://pubads.g.doubleclick.net/gampad/ads?iu=%2F21775744923%2Fexternal%2Fsingle_preroll_skippable&sz=640x480&ciu_szs=300x250%2C728x90&gdfp_req=1&output=vast&unviewed_position_start=1&env=vp&correlator=",
});

const types = new Map([
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".svg", "image/svg+xml"],
  [".json", "application/json"],
  [".wasm", "application/wasm"],
  [".webm", "video/webm"],
  [".m3u8", "application/vnd.apple.mpegurl"],
  [".mp4", "video/mp4"],
  [".m4s", "video/iso.segment"],
  [".ts", "video/mp2t"],
]);
const files = new Map([
  ["/ad.webm", "test/fixtures/web/av_sync/flash_beep_vp9_vorbis.webm"],
  ["/short-ad.webm", "test/umbra/demux/fixtures/webm_vp8_vorbis.webm"],
  ["/ad.mp4", "test/umbra/demux/fixtures/abr_high_320x180.mp4"],
  ["/short-ad.mp4", "test/umbra/demux/fixtures/progressive_faststart.mp4"],
  ["/content.mp4", "test/umbra/demux/fixtures/abr_baseline_160x90.mp4"],
  ["/tokens.css", "antumbra/generated/design-tokens.css"],
]);
const directories = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/engine/", bindingsDirectory],
  ["/content/", resolve(repositoryRoot, "test/fixtures/web/hls_switch")],
];

let browser;
let server;
let origin;
let browserVersion = null;
let verificationSessions = [];
const results = new Map();

function fileFor(path) {
  if (files.has(path)) {
    return resolve(repositoryRoot, files.get(path));
  }
  for (const [prefix, directory] of directories) {
    if (path.startsWith(prefix)) {
      const file = resolve(directory, path.slice(prefix.length));
      return file.startsWith(directory + sep) ? file : null;
    }
  }
  return null;
}

async function serve(request, response) {
  const { pathname: path, searchParams } = new URL(request.url, origin);
  if (path === "/omid.js") {
    response.writeHead(200, { "content-type": "text/javascript", "access-control-allow-origin": "*" })
      .end(omidScript(`${origin}/omid-session`));
    return;
  }
  if (path === "/omid-session") {
    verificationSessions.push(searchParams.get("accessMode"));
    response.writeHead(204).end();
    return;
  }
  if (path === "/") {
    response.writeHead(200, { "content-type": "text/html" }).end(
      "<!doctype html><html lang=\"en\"><head><title>ad matrix</title><meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\"><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body></body></html>");
    return;
  }
  const file = fileFor(path);
  let body;
  try {
    body = await readFile(file);
  } catch {
    response.writeHead(404).end();
    return;
  }
  const headers = { "content-type": types.get(extname(file)) ?? "application/octet-stream", "accept-ranges": "bytes" };
  const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
  if (range === null) {
    response.writeHead(200, { ...headers, "content-length": body.length }).end(body);
    return;
  }
  const first = Number(range[1]);
  const last = Math.min(range[2] === "" ? body.length - 1 : Number(range[2]), body.length - 1);
  response.writeHead(206, { ...headers, "content-range": `bytes ${first}-${last}/${body.length}`, "content-length": last - first + 1 })
    .end(body.subarray(first, last + 1));
}

before(async () => {
  if (skip) {
    return;
  }
  assert.ok(Object.hasOwn(browsers, browserName), `Unsupported browser: ${browserName}`);
  server = createServer((request, response) => {
    serve(request, response).catch(() => response.destroy());
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  const { engine, channel } = browsers[browserName];
  browser = await playwright[engine].launch({ channel });
  browserVersion = browser.version();
  console.log(`${browserName} ${browserVersion}`);
});

after(async () => {
  try {
    await browser?.close();
  } finally {
    if (server?.listening) {
      server.closeAllConnections();
      await new Promise((resolveClose) => server.close(resolveClose));
    }
  }
  if (!skip && !live && resultDirectory) {
    await writeReport(resultDirectory, resultReport({
      browser: browserName, version: browserVersion, platform: process.platform, environment: process.env, results,
    }));
  }
});

function trackAdListeners() {
  const add = EventTarget.prototype.addEventListener;
  const remove = EventTarget.prototype.removeEventListener;
  const held = [];
  const captures = (options) => (typeof options === "boolean" ? options : Boolean(options?.capture));
  const indexOf = (target, type, listener, capture) => held.findIndex((entry) => entry.target === target
    && entry.type === type && entry.listener === listener && entry.capture === capture);
  const drop = (entry) => {
    const index = held.indexOf(entry);
    if (index >= 0) {
      held.splice(index, 1);
    }
  };
  EventTarget.prototype.addEventListener = function addTracked(type, listener, options) {
    const [, caller = ""] = new Error().stack.split("\n").filter((line) => line !== "Error");
    let owner = null;
    const script = /https?:\/\/[^\s)]+/.exec(caller)?.[0];
    if (script && new URL(script).hostname === "imasdk.googleapis.com") {
      owner = "sdk";
    } else if (caller.includes("/web/lux_ima")) {
      owner = "adapter";
    }
    const capture = captures(options);
    if (owner && listener && !options?.signal?.aborted && indexOf(this, type, listener, capture) < 0) {
      const entry = { target: this, type, listener, capture, owner };
      held.push(entry);
      if (options?.once) {
        add.call(this, type, () => drop(entry), { capture, once: true });
      }
      if (options?.signal) {
        add.call(options.signal, "abort", () => drop(entry), { once: true });
      }
    }
    return add.call(this, type, listener, options);
  };
  EventTarget.prototype.removeEventListener = function removeTracked(type, listener, options) {
    const index = indexOf(this, type, listener, captures(options));
    if (index >= 0) {
      held.splice(index, 1);
    }
    return remove.call(this, type, listener, options);
  };
  const nameOf = (target) => {
    if (target === window) {
      return "window";
    }
    return target.nodeName ?? target.constructor.name;
  };
  window.heldAdListeners = () => held
    .filter(({ target }) => !(target instanceof Node && !target.isConnected))
    .map(({ target, type, owner }) => ({ owner, type, target: nameOf(target) }));
}

async function openPlayer(profileName, traceName, {
  response, tag = `${AD_HOST}/ad`, locale, settings = {}, sdk, expected = "ready", initScript,
}) {
  const profile = profiles[profileName];
  const context = await browser.newContext({
    ...(profile.device ? demoContextOptions(profile.device) : profile.context),
    ...(locale === undefined ? {} : { locale }),
  });
  const requests = [];
  const accessModes = [];
  const failures = [];
  verificationSessions = accessModes;
  let tracing = false;
  const close = async (failed) => {
    try {
      if (tracing) {
        await context.tracing.stop(failed ? { path: join(traceDirectory, `${traceName}.zip`) } : undefined);
      }
    } finally {
      await context.close();
    }
  };
  try {
    if (traceDirectory) {
      await context.tracing.start({ screenshots: true, snapshots: true });
      tracing = true;
    }
    await context.route(`${AD_HOST}/**`, async (route) => {
      const url = new URL(route.request().url());
      requests.push(url.pathname);
      const headers = {
        "access-control-allow-origin": route.request().headers().origin ?? "*",
        "access-control-allow-credentials": "true",
      };
      if (url.pathname === "/ad" && response !== undefined) {
        await route.fulfill({ headers, contentType: "text/xml", body: response });
      } else {
        await route.fulfill({ headers, contentType: "text/html", body: "<!doctype html><title>landing</title>" });
      }
    });
    if (sdk !== undefined) {
      await context.route("https://imasdk.googleapis.com/**", sdk);
    }
    if (initScript !== undefined) {
      await context.addInitScript(initScript);
    }
    const page = await context.newPage();
    page.on("pageerror", (error) => {
      if (thrownByImaSdk(error.stack)) {
        console.log(`IMA SDK error: ${error.message}`);
      } else {
        failures.push(error.message);
      }
    });
    await page.goto(`${origin}/`);
    await page.evaluate(async ({ adTagUrl, source, overrides }) => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { LuxPlayer } = await import("/web/lux.mjs");
      const { attachImaAds } = await import("/web/lux_ima_ads.mjs");
      const { default: createModule } = await import("/engine/lux_web_bindings.mjs");
      document.body.innerHTML = "<lux-player controls style=\"display:block;width:640px;max-width:100%\"></lux-player>";
      const element = document.querySelector("lux-player");
      element.setAttribute("src", new URL(source, location.href).href);
      defineLuxPlayer();
      const player = LuxPlayer.create(await createModule(), { video: element.videoElement });
      for (const [key, value] of Object.entries(overrides)) {
        player.setSetting(key, value);
      }
      element.player = player;
      for (const [key, value] of Object.entries(overrides)) {
        player.setSetting(key, value);
      }
      const events = [];
      const session = attachImaAds({ element, adTagUrl });
      for (const type of ["adbreakstart", "adstart", "adskippablestatechange", "adskip", "adclick", "adcomplete", "adpause", "adresume", "adbreakend", "alladscompleted", "aderror"]) {
        session.addEventListener(type, (event) => events.push({ type, message: event.detail.message ?? "" }));
      }
      globalThis.matrix = { element, player, session, events };
    }, { adTagUrl: tag, source: browsers[browserName].media.content, overrides: settings });
    await page.waitForFunction(() => ["ready", "skipped"].includes(globalThis.matrix.session.state), undefined, { timeout: AD_TIMEOUT });
    const state = await page.evaluate(() => ({ state: globalThis.matrix.session.state, events: globalThis.matrix.events }));
    assert.equal(state.state, expected, JSON.stringify(state.events));
    return { context, page, profile, profileName, requests, accessModes, failures, close };
  } catch (error) {
    await close(true).catch((traceError) => console.error(traceError));
    throw error;
  }
}

const count = (page, type) => page.evaluate((name) => globalThis.matrix.events.filter((event) => event.type === name).length, type);

async function waitForAdEvent(page, type, times = 1) {
  try {
    await page.waitForFunction(({ name, wanted }) => globalThis.matrix.events.filter((event) => event.type === name).length >= wanted,
      { name: type, wanted: times }, { timeout: AD_TIMEOUT });
  } catch (error) {
    const events = await page.evaluate(() => globalThis.matrix.events);
    throw new Error(`No ${type} event; saw ${JSON.stringify(events)}`, { cause: error });
  }
}

const content = (page) => page.evaluate(() => {
  const { player } = globalThis.matrix;
  return { paused: player.paused, time: player.currentTime, ended: player.ended };
});

async function assertContentHeld(page) {
  const before = await content(page);
  await page.waitForTimeout(400);
  const later = await content(page);
  assert.equal(later.paused, true, "the content plays during the break");
  assert.equal(later.time, before.time, "the content position moves during the break");
}

async function assertContentPlays(page, from) {
  await page.waitForFunction((start) => !globalThis.matrix.player.paused && globalThis.matrix.player.currentTime > start + 0.5,
    from, { timeout: AD_TIMEOUT });
}

const control = (page, name) => page.locator(`lux-player [data-control=${name}]`);
const adFrame = (page) => page.frameLocator("lux-player iframe[src*='/js/core/bridge']");
const skipButton = (page) => adFrame(page).locator("button.videoAdUiSkipButton");

async function waitForFocus(page, description, focused) {
  const deadline = Date.now() + AD_TIMEOUT;
  while (!await focused()) {
    assert.ok(Date.now() < deadline, `focus never reaches ${description}`);
    await page.waitForTimeout(50);
  }
}

const waitForSkipFocus = (page) => waitForFocus(page, "Skip", () => skipButton(page)
  .evaluate((node) => node.ownerDocument.activeElement === node && node.ownerDocument.hasFocus()));

const waitForControlFocus = (page, name) => waitForFocus(page, name, () => page.evaluate((wanted) => globalThis.matrix
  .element.shadowRoot.activeElement?.getAttribute("data-control") === wanted, name));

async function playByKey(run) {
  await control(run.page, "play_pause").focus();
  await run.page.keyboard.press("Enter");
  await waitForAdEvent(run.page, "adstart");
  if (canaryDrill) {
    await maskTheAd(run.page);
  }
  await assertContentHeld(run.page);
  await waitForAdEvent(run.page, "adskippablestatechange");
  await skipButton(run.page).waitFor({ state: "visible", timeout: AD_TIMEOUT });
}

async function press({ page, profile }, target) {
  await target.waitFor({ state: "visible", timeout: AD_TIMEOUT });
  const box = await target.boundingBox();
  assert.ok(box !== null, "the control has no box");
  const x = box.x + (box.width / 2);
  const y = box.y + (box.height / 2);
  if (profile.touch) {
    await page.touchscreen.tap(x, y);
  } else {
    await page.mouse.click(x, y);
  }
}

const probe = (page) => page.evaluate(async () => {
  const { probeAdLayering } = await import("/web/ima_layering_probe.mjs");
  return probeAdLayering({ container: globalThis.matrix.element.adContainer, steps: 8 });
});

async function assertAdMode(page) {
  await page.waitForFunction(() => globalThis.matrix.element.shadowRoot.querySelector(".root").hasAttribute("data-ad"),
    undefined, { timeout: AD_TIMEOUT });
  await page.locator("lux-player [part=ad-band]").waitFor({ state: "visible", timeout: AD_TIMEOUT });
}

async function assertAdKeepsItsSize(page) {
  const box = await page.evaluate(() => {
    const { width, height } = globalThis.matrix.element.adContainer.getBoundingClientRect();
    return { width, height };
  });
  assert.ok(box.height * 3 >= box.width, `the ad is squeezed to ${JSON.stringify(box)}`);
}

async function assertAdIsClear(page) {
  const result = await probe(page);
  assert.ok(result.samples > 0, "the ad container has no area");
  assert.equal(result.clear, true, JSON.stringify(result.obstructions));
}

const maskTheAd = (page, background = "rgba(0, 0, 0, 0.5)") => page.evaluate((paint) => {
  const mask = document.createElement("div");
  mask.id = "canary";
  mask.setAttribute("part", "canary");
  mask.style.cssText = `position:absolute;inset:0;z-index:2147483647;background:${paint}`;
  mask.addEventListener("click", () => {
    mask.dataset.clicked = "";
  });
  globalThis.matrix.element.shadowRoot.querySelector(".root").append(mask);
  return new Promise((resolveFrame) => requestAnimationFrame(() => requestAnimationFrame(() => resolveFrame())));
}, background);

const unmaskTheAd = (page) => page.evaluate(() => globalThis.matrix.element.shadowRoot.querySelector("#canary").remove());

async function startPreroll(run) {
  await press(run, control(run.page, "play_pause"));
  await waitForAdEvent(run.page, "adstart");
  if (canaryDrill) {
    await maskTheAd(run.page);
  }
  await assertContentHeld(run.page);
  await assertAdIsClear(run.page);
}

async function skipAd(run) {
  await waitForAdEvent(run.page, "adskippablestatechange");
  await press(run, skipButton(run.page));
  await waitForAdEvent(run.page, "adskip");
  await waitForAdEvent(run.page, "adbreakend");
}

const presented = (page, name) => page.waitForFunction((wanted) => globalThis.matrix.element.shadowRoot
  .querySelector(".root").dataset.presentation === wanted, name, { timeout: AD_TIMEOUT });

const watchAdSize = (page) => page.evaluate(() => {
  const container = globalThis.matrix.element.adContainer;
  const samples = [];
  const measure = () => {
    const box = container.querySelector("iframe[src*='/js/core/bridge']").getBoundingClientRect();
    samples.push({
      container: [container.clientWidth, container.clientHeight],
      ad: [Math.round(box.width), Math.round(box.height)],
    });
  };
  new ResizeObserver(() => requestAnimationFrame(measure)).observe(container);
  globalThis.matrix.adSizes = samples;
});

async function assertAdFollows(page, change) {
  await page.waitForFunction(() => globalThis.matrix.adSizes.length > 0);
  const [width, height] = await page.evaluate(() => globalThis.matrix.adSizes.splice(0).at(-1).container);
  await change();
  await page.waitForFunction(([wide, high]) => globalThis.matrix.adSizes.some(({ container }) => Math.abs(container[0] - wide) > 1
    || Math.abs(container[1] - high) > 1), [width, height], { timeout: AD_TIMEOUT });
  await page.waitForTimeout(300);
  const samples = await page.evaluate(() => [...globalThis.matrix.adSizes]);
  const late = samples.filter(({ container, ad }) => container.some((size, axis) => Math.abs(size - ad[axis]) > 1));
  assert.deepEqual(late, [], `the ad lags the player: ${JSON.stringify(samples)}`);
}

async function verificationMode(run, expected) {
  await startPreroll(run);
  const deadline = Date.now() + AD_TIMEOUT;
  while (run.accessModes.length === 0 && Date.now() < deadline) {
    await run.page.waitForTimeout(100);
  }
  assert.deepEqual(run.accessModes, [expected]);
}

const creative = (path) => ({ media: `${origin}${path}`, type: browsers[browserName].media.adType });

const preroll = () => vast({ id: "preroll", ...creative(browsers[browserName].media.ad), duration: 8, skipAfter: 2 });

const bodies = {
  async skip(run) {
    await startPreroll(run);
    assert.equal(await skipButton(run.page).isVisible(), false, "Skip is offered before the skip offset");
    await skipAd(run);
    await assertContentPlays(run.page, 0);
    assert.ok(run.requests.includes("/beacon/preroll/skip"), run.requests.join(" "));
  },

  async "learn-more"(run) {
    await startPreroll(run);
    await waitForAdEvent(run.page, "adskippablestatechange");
    const learnMore = adFrame(run.page).locator(run.profile.touch ? ".videoAdUiLearnMore" : ".videoAdUiClickElement");
    const [popup] = await Promise.all([
      run.context.waitForEvent("page", { timeout: AD_TIMEOUT }),
      press(run, learnMore),
    ]);
    await popup.waitForURL(`${AD_HOST}/landing`);
    await popup.close();
    await run.page.bringToFront();
    await waitForAdEvent(run.page, "adclick");
    assert.ok(run.requests.includes("/beacon/preroll/click"), run.requests.join(" "));
    await assertContentHeld(run.page);
    await assertAdIsClear(run.page);
    await skipAd(run);
    await assertContentPlays(run.page, 0);
  },

  async fullscreen(run) {
    const presentation = (name) => run.page.waitForFunction((wanted) => globalThis.matrix.element.shadowRoot
      .querySelector(".root").dataset.presentation === wanted, name, { timeout: AD_TIMEOUT });
    const size = () => run.page.evaluate(() => {
      const { width, height } = globalThis.matrix.element.adContainer.getBoundingClientRect();
      return { width, height };
    });
    const inline = await size();
    await press(run, control(run.page, "fullscreen"));
    await presentation("fullscreen");
    await startPreroll(run);
    const full = await size();
    assert.ok(full.width > inline.width || full.height > inline.height, `the ad stays at ${JSON.stringify(full)}`);
    await skipAd(run);
    await assertContentPlays(run.page, 0);
    await press(run, control(run.page, "fullscreen"));
    await presentation("inline");
    await assertContentPlays(run.page, (await content(run.page)).time);
  },

  async keyboard(run) {
    await playByKey(run);
    await waitForSkipFocus(run.page);
    await run.page.keyboard.press("Escape");
    await run.page.waitForTimeout(500);
    assert.equal(await count(run.page, "adskip"), 0, "Escape skipped the ad");
    await waitForSkipFocus(run.page);
    await run.page.keyboard.press("Enter");
    await waitForAdEvent(run.page, "adskip");
    await waitForAdEvent(run.page, "adbreakend");
    await waitForControlFocus(run.page, "play_pause");
    await assertContentPlays(run.page, 0);
  },

  async remote(run) {
    await playByKey(run);
    await waitForSkipFocus(run.page);
    await control(run.page, "mute").focus();
    await run.page.keyboard.press("ArrowUp");
    await waitForSkipFocus(run.page);
    await run.page.keyboard.press("Enter");
    await waitForAdEvent(run.page, "adskip");
    await waitForAdEvent(run.page, "adbreakend");
    await waitForControlFocus(run.page, "mute");
    await assertContentPlays(run.page, 0);
  },

  async shortcut(run) {
    await startPreroll(run);
    await assertAdMode(run.page);
    await control(run.page, "play_pause").focus();
    await run.page.keyboard.press("k");
    await waitForAdEvent(run.page, "adpause");
    await assertContentHeld(run.page);
    await run.page.keyboard.press("k");
    await waitForAdEvent(run.page, "adresume");
    await assertContentHeld(run.page);
  },

  async controls(run) {
    await startPreroll(run);
    await assertAdMode(run.page);
    await assertAdKeepsItsSize(run.page);
    for (const hidden of ["stats", "pip"]) {
      assert.equal(await run.page.locator(`lux-player [data-chrome=${hidden}]`).isVisible(), false, hidden);
    }
    await press(run, control(run.page, "play_pause"));
    await waitForAdEvent(run.page, "adpause");
    await assertContentHeld(run.page);
    await press(run, control(run.page, "play_pause"));
    await waitForAdEvent(run.page, "adresume");
    await press(run, control(run.page, "mute"));
    await run.page.waitForFunction(() => globalThis.matrix.session.ads.adsManager.getVolume() === 0, undefined,
      { timeout: AD_TIMEOUT });
    await press(run, control(run.page, "mute"));
    await run.page.waitForFunction(() => globalThis.matrix.session.ads.adsManager.getVolume() > 0, undefined,
      { timeout: AD_TIMEOUT });
    const presentation = (name) => run.page.waitForFunction((wanted) => globalThis.matrix.element.shadowRoot
      .querySelector(".root").dataset.presentation === wanted, name, { timeout: AD_TIMEOUT });
    await press(run, control(run.page, "fullscreen"));
    await presentation("fullscreen");
    await assertAdIsClear(run.page);
    await press(run, control(run.page, "fullscreen"));
    await presentation("inline");
    await assertContentHeld(run.page);
  },

  async breaks(run) {
    await press(run, control(run.page, "play_pause"));
    await waitForAdEvent(run.page, "adbreakstart");
    const held = await content(run.page);
    assert.ok(held.time >= 2.5 && held.time < 6, `the mid-roll started at ${held.time}`);
    if (canaryDrill) {
      await maskTheAd(run.page);
    }
    await assertContentHeld(run.page);
    await assertAdIsClear(run.page);
    await waitForAdEvent(run.page, "adbreakend");
    await assertContentPlays(run.page, held.time);
    await waitForAdEvent(run.page, "adbreakstart", 2);
    await assertAdIsClear(run.page);
    await waitForAdEvent(run.page, "adbreakend", 2);
    await waitForAdEvent(run.page, "alladscompleted");
    assert.equal((await content(run.page)).ended, true, "the content restarted after the post-roll");
  },

  async pod(run) {
    await startPreroll(run);
    await assertAdMode(run.page);
    assert.equal(await skipButton(run.page).isVisible(), false, "Skip is offered before the skip offset");
    await waitForAdEvent(run.page, "adskippablestatechange");
    await skipButton(run.page).waitFor({ state: "visible", timeout: AD_TIMEOUT });
    await assertAdIsClear(run.page);
    await press(run, skipButton(run.page));
    await waitForAdEvent(run.page, "adstart", 2);
    await assertAdMode(run.page);
    await assertContentHeld(run.page);
    await assertAdIsClear(run.page);
    await waitForAdEvent(run.page, "adstart", 3);
    await assertAdMode(run.page);
    await assertContentHeld(run.page);
    await assertAdIsClear(run.page);
    await waitForAdEvent(run.page, "adskippablestatechange", 2);
    await skipButton(run.page).waitFor({ state: "visible", timeout: AD_TIMEOUT });
    await assertAdIsClear(run.page);
    await press(run, skipButton(run.page));
    await waitForAdEvent(run.page, "adbreakend");
    assert.equal(await count(run.page, "adbreakstart"), 1, "the pod ran as more than one break");
    await assertContentPlays(run.page, 0);
    for (const request of ["pod-first/skip", "pod-middle/complete", "pod-last/skip"]) {
      assert.ok(run.requests.includes(`/beacon/${request}`), run.requests.join(" "));
    }
  },

  async resize(run) {
    await startPreroll(run);
    await assertAdMode(run.page);
    await press(run, control(run.page, "play_pause"));
    await waitForAdEvent(run.page, "adpause");
    await watchAdSize(run.page);
    const viewport = run.page.viewportSize();
    await assertAdFollows(run.page, () => run.page.setViewportSize({ width: 360, height: viewport.height }));
    await assertAdFollows(run.page, () => run.page.setViewportSize(viewport));
    await assertAdFollows(run.page, async () => {
      await press(run, control(run.page, "fullscreen"));
      await presented(run.page, "fullscreen");
    });
    await assertAdIsClear(run.page);
    await assertAdFollows(run.page, async () => {
      await press(run, control(run.page, "fullscreen"));
      await presented(run.page, "inline");
    });
    await assertAdIsClear(run.page);
  },

  async omid(run) {
    await verificationMode(run, "limited");
    const full = await openPlayer(run.profileName, `${browserName}-${run.profileName}-omid-full`,
      { response: response("omid"), settings: { "ads.ima.omid_access_mode": "full" } });
    let failed = true;
    try {
      await verificationMode(full, "full");
      assert.deepEqual(full.failures, []);
      failed = false;
    } finally {
      await full.close(failed);
    }
  },

  async canary(run) {
    await press(run, control(run.page, "play_pause"));
    await waitForAdEvent(run.page, "adstart");
    await assertAdIsClear(run.page);
    await waitForAdEvent(run.page, "adskippablestatechange");
    await skipButton(run.page).waitFor({ state: "visible", timeout: AD_TIMEOUT });
    await maskTheAd(run.page, "transparent");
    assert.equal((await probe(run.page)).clear, false, "the probe misses an invisible mask");
    await unmaskTheAd(run.page);
    await maskTheAd(run.page);
    assert.equal((await probe(run.page)).clear, false, "the probe misses a painted mask");
    await press(run, skipButton(run.page));
    await run.page.waitForFunction(() => globalThis.matrix.element.shadowRoot.querySelector("#canary").dataset.clicked === "",
      undefined, { timeout: 5000 }).catch((error) => {
      throw new Error("the click went past the mask", { cause: error });
    });
    assert.equal(await count(run.page, "adskip"), 0, "a click reached IMA through the mask");
    await unmaskTheAd(run.page);
    await assertAdIsClear(run.page);
    await press(run, skipButton(run.page));
    await waitForAdEvent(run.page, "adskip");
  },
};

function pod() {
  const skippable = (id) => ({ id, ...creative(browsers[browserName].media.ad), duration: 8, skipAfter: 2 });
  return vastPod([
    skippable("pod-first"),
    { id: "pod-middle", ...creative(browsers[browserName].media.shortAd), duration: 2 },
    skippable("pod-last"),
  ]);
}

function response(scenario) {
  if (scenario === "pod") {
    return pod();
  }
  if (scenario === "omid") {
    return vast({ id: "preroll", ...creative(browsers[browserName].media.ad), duration: 8, skipAfter: 2,
      verificationScript: `${origin}/omid.js` });
  }
  if (scenario !== "breaks") {
    return preroll();
  }
  const short = (id) => ({ id, ...creative(browsers[browserName].media.shortAd), duration: 2 });
  return vmap([{ offset: 3, ad: short("midroll") }, { offset: "end", ad: short("postroll") }]);
}

const scenarioSettings = Object.freeze({ remote: Object.freeze({ "ui.spatial_navigation": "on" }) });

for (const profile of browsers[browserName]?.profiles ?? []) {
  describe(`${browserName} ${profile}`, { skip: skip || (live && "live sample tags run instead") }, () => {
    for (const { id, title } of scenarios) {
      if (!applicable(id, profile)) {
        continue;
      }
      test(title, async () => {
        const key = `${profile}/${id}`;
        results.set(key, "failed");
        const run = await openPlayer(profile, `${browserName}-${profile}-${id}`,
          { response: response(id), settings: scenarioSettings[id] });
        let failed = true;
        try {
          await bodies[id](run);
          assert.deepEqual(run.failures, []);
          failed = false;
        } finally {
          await run.close(failed);
        }
        results.set(key, "passed");
      });
    }
  });

  describe(`${browserName} ${profile} with live sample tags`, { skip: skip || (!live && "set LUX_AD_MATRIX_LIVE=1") }, () => {
    test("Skip a live pre-roll and resume the content", async () => {
      const run = await openPlayer(profile, `${browserName}-${profile}-live`, { tag: `${liveTags.skippable}${Date.now()}` });
      let failed = true;
      try {
        await press(run, control(run.page, "play_pause"));
        await waitForAdEvent(run.page, "adstart");
        await assertContentHeld(run.page);
        await assertAdIsClear(run.page);
        await skipAd(run);
        await assertContentPlays(run.page, 0);
        failed = false;
      } finally {
        await run.close(failed);
      }
    });
  });
}
const sdkSettings = (page) => page.evaluate(() => {
  const { settings } = globalThis.google.ima;
  return {
    locale: settings.getLocale(),
    redirects: settings.getNumRedirects(),
    vpaid: settings.getVpaidMode(),
    ownElement: settings.getDisableCustomPlaybackForIOS10Plus(),
    ppid: settings.getPpid(),
  };
});

const reattach = (page, values) => page.evaluate(async (next) => {
  const { attachImaAds } = await import("/web/lux_ima_ads.mjs");
  const { element, player, session } = globalThis.matrix;
  session.destroy();
  for (const [key, value] of Object.entries(next)) {
    player.setSetting(key, value);
  }
  globalThis.matrix.session = attachImaAds({ element, adTagUrl: "https://ads.lux.test/ad" });
}, values).then(() => page.waitForFunction(() => globalThis.matrix.session.state === "ready",
  undefined, { timeout: AD_TIMEOUT }));

const changeSource = async (page) => {
  await page.evaluate(() => {
    const { element, session } = globalThis.matrix;
    globalThis.replacedAds = session.ads;
    element.setAttribute("src", `${element.getAttribute("src")}?again`);
  });
  await page.waitForFunction(() => {
    const { session } = globalThis.matrix;
    return session.ads !== null && session.ads !== globalThis.replacedAds;
  }, undefined, { timeout: AD_TIMEOUT });
};

const waitUntilReady = (page) => page.waitForFunction(() => globalThis.matrix.session.state === "ready",
  undefined, { timeout: AD_TIMEOUT });

const heldListeners = (page) => page.evaluate(() => globalThis.heldAdListeners()
  .filter((entry) => entry.target !== "LuxImaAds"));

const PAGE_TARGETS = ["window", "#document", "SCRIPT"];

async function waitForHeld(page, held, wanted) {
  const deadline = Date.now() + AD_TIMEOUT;
  while (held.length < wanted && Date.now() < deadline) {
    await page.waitForTimeout(50);
  }
  assert.equal(held.length, wanted, "the ad request did not arrive");
}

const adFrames = (page) => page.evaluate(() => {
  const roots = [document, globalThis.matrix.element.shadowRoot];
  return roots.flatMap((root) => [...root.querySelectorAll("iframe")])
    .filter((frame) => new URL(frame.src, document.baseURI).hostname === "imasdk.googleapis.com").length;
});

describe(`${browserName} IMA loader`, { skip: skip || (live && "live sample tags run instead") }, () => {
  const withPlayer = async (name, options, body) => {
    const run = await openPlayer("desktop", `${browserName}-loader-${name}`, { response: preroll(), ...options });
    let failed = true;
    try {
      await body(run);
      assert.deepEqual(run.failures, []);
      failed = false;
    } finally {
      await run.close(failed);
    }
  };

  test("Give the SDK the browser language and the documented defaults", async () => {
    await withPlayer("defaults", { locale: "es-ES" }, async ({ page }) => {
      assert.deepEqual(await sdkSettings(page),
        { locale: "es", redirects: 4, vpaid: 1, ownElement: true, ppid: null });
    });
  });

  test("Apply changed IMA settings on the next load and forget a cleared identifier", async () => {
    await withPlayer("settings", {
      settings: {
        "ads.ima.ppid": "lux-matrix-viewer-0123456789abcdef",
        "ads.ima.max_redirects": 7,
        "ads.ima.vpaid_mode": "disabled",
        "ads.ima.custom_playback.enabled": true,
      },
    }, async ({ page }) => {
      assert.deepEqual(await sdkSettings(page),
        { locale: "en", redirects: 7, vpaid: 0, ownElement: false, ppid: "lux-matrix-viewer-0123456789abcdef" });
      await reattach(page, {
        "ads.ima.ppid": "",
        "ads.ima.max_redirects": 4,
        "ads.ima.vpaid_mode": "enabled",
        "ads.ima.custom_playback.enabled": false,
      });
      assert.deepEqual(await sdkSettings(page),
        { locale: "en", redirects: 4, vpaid: 1, ownElement: true, ppid: "" });
    });
  });

  for (const [language, options, label] of [
    ["the browser language", { locale: "es-ES" }, /anuncio/i],
    ["the locale setting", { locale: "es-ES", settings: { "ads.ima.locale": "fr" } }, /annonce/i],
  ]) {
    test(`Show the ad controls in ${language}`, async () => {
      await withPlayer("language", options, async (run) => {
        await press(run, control(run.page, "play_pause"));
        await waitForAdEvent(run.page, "adskippablestatechange");
        await skipButton(run.page).waitFor({ state: "visible", timeout: AD_TIMEOUT });
        assert.match(await skipButton(run.page).innerText(), label);
      });
    });
  }

  for (const [failure, sdk] of [
    ["is blocked", (route) => route.abort()],
    ["never answers", () => {}],
  ]) {
    test(`Start the content when the SDK ${failure}`, async () => {
      await withPlayer("sdk", { sdk, expected: "skipped", settings: { "ads.ima.sdk_load_timeout_ms": 1000 } },
        async (run) => {
          assert.equal(await count(run.page, "aderror"), 1);
          await press(run, control(run.page, "play_pause"));
          await assertContentPlays(run.page, 0);
          assert.equal(await count(run.page, "aderror"), 1);
        });
    });
  }

  test("Make no SDK or ad request when ads are disabled", async () => {
    const sdkRequests = [];
    const sdk = (route) => {
      sdkRequests.push(route.request().url());
      return route.abort();
    };
    await withPlayer("disabled", { sdk, expected: "skipped", settings: { "ads.enabled": false } }, async (run) => {
      await press(run, control(run.page, "play_pause"));
      await assertContentPlays(run.page, 0);
      assert.deepEqual(sdkRequests, []);
      assert.deepEqual(run.requests, []);
      assert.equal(await count(run.page, "aderror"), 0);
    });
  });

  test("Leave no SDK frame behind when a break is torn down", async () => {
    await withPlayer("destroy", {}, async (run) => {
      await press(run, control(run.page, "play_pause"));
      await waitForAdEvent(run.page, "adstart");
      assert.ok(await adFrames(run.page) > 0, "the SDK frame is not where the test looks");
      await run.page.evaluate(() => globalThis.matrix.session.destroy());
      assert.equal(await adFrames(run.page), 0);
      assert.equal(await run.page.evaluate(() => globalThis.matrix.element.adContainer.hasAttribute("data-active")),
        false);
    });
  });

  const teardownMoments = [
    ["idle", "before the first Play", async () => {}],
    ["mid-break", "during a break", async (run) => {
      await press(run, control(run.page, "play_pause"));
      await waitForAdEvent(run.page, "adstart");
    }],
    ["new-source", "after a change of source", async (run) => {
      await press(run, control(run.page, "play_pause"));
      await waitForAdEvent(run.page, "adstart");
      await changeSource(run.page);
      await waitUntilReady(run.page);
    }],
  ];

  for (const [id, moment, reach] of teardownMoments) {
    test(`Leave no adapter listener, and no SDK listener on the player, when destroyed ${moment}`, async () => {
      await withPlayer(`listeners-${id}`, { initScript: trackAdListeners }, async (run) => {
        await reach(run);
        const owners = new Set((await heldListeners(run.page)).map((entry) => entry.owner));
        assert.deepEqual([...owners].sort(), ["adapter", "sdk"], "the listeners are not where the test looks");
        await run.page.evaluate(() => globalThis.matrix.session.destroy());
        await run.page.waitForTimeout(SETTLE_MS);
        const left = await heldListeners(run.page);
        assert.deepEqual(left.filter((entry) => entry.owner === "adapter" || !PAGE_TARGETS.includes(entry.target)), []);
        assert.equal(await adFrames(run.page), 0);
      });
    });
  }

  test("Add no lasting SDK page listener for a further source", async () => {
    const response = goldenResponse("linear", goldenMedia());
    await withPlayer("sources", { initScript: trackAdListeners, response }, async (run) => {
      const pageListeners = async () => (await heldListeners(run.page))
        .filter((entry) => entry.owner === "sdk" && PAGE_TARGETS.includes(entry.target))
        .map((entry) => `${entry.target} ${entry.type}`)
        .sort();
      const lasting = (listeners) => listeners.filter((listener) => listener !== "window message");
      const messages = (listeners) => listeners.length - lasting(listeners).length;
      const playBreak = async (number) => {
        await waitUntilReady(run.page);
        await press(run, control(run.page, "play_pause"));
        await waitForAdEvent(run.page, "alladscompleted", number);
        await assertContentPlays(run.page, 0);
        await press(run, control(run.page, "play_pause"));
        await run.page.waitForFunction(() => globalThis.matrix.player.paused, undefined, { timeout: AD_TIMEOUT });
        await run.page.waitForTimeout(SETTLE_MS);
      };
      await playBreak(1);
      await changeSource(run.page);
      await playBreak(2);
      const settled = await pageListeners();
      assert.ok(settled.includes("#document mousedown"), settled.join(", "));
      for (const number of [3, 4]) {
        await changeSource(run.page);
        await playBreak(number);
      }
      const later = await pageListeners();
      assert.deepEqual(lasting(later), lasting(settled));
      assert.ok(messages(later) <= messages(settled) + 2, later.join(", "));
      assert.equal(await count(run.page, "aderror"), 0);
      await run.page.evaluate(() => globalThis.matrix.session.destroy());
      await run.page.waitForTimeout(SETTLE_MS);
      const released = await pageListeners();
      assert.ok(messages(released) <= 1, released.join(", "));
    });
  });

  test("Drop the ad answer for a source that has been replaced", async () => {
    await withPlayer("late", {}, async (run) => {
      const held = [];
      await run.page.route(`${AD_HOST}/ad*`, (route) => {
        held.push(route);
      });
      const answer = async (route, id) => route.fulfill({
        headers: {
          "access-control-allow-origin": await route.request().headerValue("origin") ?? "*",
          "access-control-allow-credentials": "true",
        },
        contentType: "text/xml",
        body: vast({ id, ...creative(browsers[browserName].media.shortAd), duration: 2 }),
      });
      await run.page.evaluate(() => {
        globalThis.startedAds = [];
        globalThis.matrix.session.addEventListener("adstart", (event) => globalThis.startedAds.push(event.detail.adId));
      });
      for (const expected of [1, 2]) {
        await changeSource(run.page);
        await waitForHeld(run.page, held, expected);
      }
      await answer(held[0], "replaced");
      await run.page.waitForTimeout(SETTLE_MS);
      assert.equal(await run.page.evaluate(() => globalThis.matrix.session.state), "requesting");
      await answer(held[1], "current");
      await waitUntilReady(run.page);
      await press(run, control(run.page, "play_pause"));
      await waitForAdEvent(run.page, "adstart");
      assert.deepEqual(await run.page.evaluate(() => globalThis.startedAds), ["current"]);
    });
  });
});

const SETTLE_MS = 1000;

const goldenMedia = () => ({
  media: `${origin}${browsers[browserName].media.ad}`,
  shortAd: `${origin}${browsers[browserName].media.shortAd}`,
  adType: browsers[browserName].media.adType,
});

async function waitForRequests({ page, requests }, wanted) {
  const deadline = Date.now() + AD_TIMEOUT;
  while (Date.now() < deadline) {
    const seen = requestTally(requests);
    if (Object.entries(wanted).every(([path, times]) => (seen[path] ?? 0) >= times)) {
      break;
    }
    await page.waitForTimeout(100);
  }
  await page.waitForTimeout(SETTLE_MS);
}

for (const profile of browsers[browserName]?.profiles ?? []) {
  describe(`${browserName} ${profile} golden sequences`, { skip: skip || (live && "live sample tags run instead") }, () => {
    for (const { id, title, ends, skips } of goldenTags) {
      test(`Match the recorded events and requests for ${title}`, async () => {
        const run = await openPlayer(profile, `${browserName}-${profile}-golden-${id}`,
          { response: goldenResponse(id, goldenMedia()), expected: id === "empty" ? "skipped" : "ready" });
        let failed = true;
        try {
          const cuePoints = await run.page.evaluate((types) => {
            const { events, session } = globalThis.matrix;
            const recorded = events.map(({ type }) => ({ type }));
            for (const type of types) {
              session.addEventListener(type, (event) => recorded.push({ type, detail: { ...event.detail } }));
            }
            globalThis.matrix.recorded = recorded;
            return session.ads?.cuePoints ?? [];
          }, goldenEventTypes);
          await press(run, control(run.page, "play_pause"));
          if (skips) {
            await skipAd(run);
          }
          await waitForAdEvent(run.page, ends);
          if (id === "empty") {
            await assertContentPlays(run.page, 0);
          }
          await waitForRequests(run, goldens[id].requests);
          const events = await run.page.evaluate(() => globalThis.matrix.recorded);
          assert.deepEqual(
            { events: eventSequence({ cuePoints, events, skips }), requests: requestTally(run.requests) },
            goldens[id],
          );
          assert.deepEqual(run.failures, []);
          failed = false;
        } finally {
          await run.close(failed);
        }
      });
    }

    test("Resume after a mid-roll at the position and audio track from before it", async () => {
      const run = await openPlayer(profile, `${browserName}-${profile}-golden-resume`,
        { response: goldenResponse("vmap", goldenMedia()) });
      let failed = true;
      try {
        await run.page.evaluate(() => {
          const { element, player, session } = globalThis.matrix;
          const snapshot = () => ({
            time: element.videoElement.currentTime,
            audio: player.audioTracks.filter((track) => track.enabled).map((track) => track.language),
          });
          const breaks = [];
          session.addEventListener("adbreakstart", () => {
            const other = player.audioTracks.find((track) => !track.enabled);
            if (breaks.length === 0 && other !== undefined) {
              player.selectAudioTrack(other.id);
            }
            breaks.push({ start: snapshot() });
          });
          session.addEventListener("adbreakend", () => {
            breaks.at(-1).end = snapshot();
          });
          globalThis.matrix.breaks = breaks;
        });
        await press(run, control(run.page, "play_pause"));
        await waitForAdEvent(run.page, "adbreakend", 2);
        const [, midroll] = await run.page.evaluate(() => globalThis.matrix.breaks);
        assert.ok(midroll.start.time >= 2.5, JSON.stringify(midroll));
        assert.ok(Math.abs(midroll.end.time - midroll.start.time) < 0.5, JSON.stringify(midroll));
        if (browsers[browserName].media.content.endsWith(".m3u8")) {
          assert.deepEqual(midroll.start.audio, ["es"], JSON.stringify(midroll));
        }
        assert.deepEqual(midroll.end.audio, midroll.start.audio, JSON.stringify(midroll));
        await assertContentPlays(run.page, midroll.end.time);
        assert.deepEqual(run.failures, []);
        failed = false;
      } finally {
        await run.close(failed);
      }
    });
  });
}
