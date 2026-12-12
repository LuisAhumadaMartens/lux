import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { mkdir, readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { basename, extname, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { promisify } from "node:util";

import { contextOptions as demoContextOptions } from "../demo/profiles.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const selectedBrowser = process.env.LUX_BROWSER;
const browserName = selectedBrowser ?? "chromium";
const desktopBrowsers = new Map([
  ["chromium", { engine: "chromium" }],
  ["chrome", { engine: "chromium", channel: "chrome" }],
  ["msedge", { engine: "chromium", channel: "msedge" }],
  ["firefox", { engine: "firefox" }],
  ["webkit", { engine: "webkit" }],
]);
const android = browserName === "android-chrome";
const traceOutput = process.env.LUX_MSE_TRACE_DIR;
const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";
const skipChromium = skip || (browserName !== "chromium" && "Chromium player element test");
const skipDesktop = skip || (android && "Desktop player element test");

const types = new Map([
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".svg", "image/svg+xml"],
  [".json", "application/json"],
  [".wasm", "application/wasm"],
  [".m3u8", "application/vnd.apple.mpegurl"],
  [".mp4", "video/mp4"],
  [".m4s", "video/iso.segment"],
  [".mpd", "application/dash+xml"],
  [".ts", "video/mp2t"],
  [".webm", "video/webm"],
  [".vtt", "text/vtt"],
]);
const routes = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/engine/", bindingsDirectory],
  ["/hls/", resolve(repositoryRoot, "test/fixtures/web/hls_menu")],
  ["/switch/", resolve(repositoryRoot, "test/fixtures/web/hls_switch")],
  ["/viewport/", resolve(repositoryRoot, "test/fixtures/web/hls_two_heights")],
  ["/mse/", resolve(repositoryRoot, "test/fixtures/web/mse_conformance")],
  ["/av1.mp4", resolve(repositoryRoot, "test/fixtures/decode/av1_main.mp4")],
  ["/progressive.mp4", resolve(repositoryRoot, "test/umbra/demux/fixtures/progressive_faststart.mp4")],
  ["/unsupported.webm", resolve(repositoryRoot, "test/umbra/demux/fixtures/webm_vp8_vorbis.webm")],
  ["/captions.vtt", resolve(repositoryRoot, "test/antumbra/desktop_ui/captions/sidecar.vtt")],
  ["/tokens.css", resolve(repositoryRoot, "antumbra/generated/design-tokens.css")],
];

let browser;
let androidDevice;
let androidContext;
let reversePort;
let server;
let origin;
const run = promisify(execFile);

before(async () => {
  if (skip) {
    return;
  }
  assert.ok(android || desktopBrowsers.has(browserName), `Unsupported browser: ${browserName}`);
  server = createServer(async (request, response) => {
    const path = decodeURIComponent(request.url.split("?")[0]);
    for (const [prefix, target] of routes) {
      if (path === prefix || (prefix.endsWith("/") && path.startsWith(prefix))) {
        const file = prefix.endsWith("/") ? resolve(target, path.slice(prefix.length)) : target;
        if (prefix.endsWith("/") && !file.startsWith(target + sep)) {
          break;
        }
        try {
          const body = await readFile(file);
          const headers = { "content-type": types.get(extname(file)) ?? "application/octet-stream", "accept-ranges": "bytes" };
          const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
          if (range) {
            const first = Number(range[1]);
            const last = Math.min(range[2] === "" ? body.length - 1 : Number(range[2]), body.length - 1);
            if (first > last) {
              response.writeHead(416, { ...headers, "content-range": `bytes */${body.length}` }).end();
              return;
            }
            response.writeHead(206, { ...headers, "content-range": `bytes ${first}-${last}/${body.length}` }).end(body.subarray(first, last + 1));
          } else {
            response.writeHead(200, headers).end(body);
          }
          return;
        } catch {
          break;
        }
      }
    }
    if (path === "/") {
      response.writeHead(200, { "content-type": "text/html" }).end(
        "<!doctype html><html lang=\"en\"><head><meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\"><title>engine</title><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body><lux-player controls></lux-player></body></html>");
      return;
    }
    response.writeHead(404).end();
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  if (android) {
    const devices = await playwright._android.devices();
    if (devices.length !== 1) {
      await Promise.all(devices.map((device) => device.close()));
      assert.fail(`Expected exactly one Android device on ADB, found ${devices.length}`);
    }
    [androidDevice] = devices;
    const port = `tcp:${server.address().port}`;
    await run("adb", ["-s", androidDevice.serial(), "reverse", "--no-rebind", port, port]);
    reversePort = port;
    androidContext = await androidDevice.launchBrowser({ pkg: "com.android.chrome", viewport: null, hasTouch: true });
  } else {
    const { engine, channel } = desktopBrowsers.get(browserName);
    browser = await playwright[engine].launch({ channel });
    console.log(`${browserName} ${browser.version()}`);
  }
});

after(async () => {
  try {
    await androidContext?.close();
    await browser?.close();
  } finally {
    try {
      if (reversePort) {
        await run("adb", ["-s", androidDevice.serial(), "reverse", "--remove", reversePort]);
      }
    } finally {
      await Promise.all([
        androidDevice?.close(),
        server?.listening && new Promise((resolveClose) => {
          server.close(resolveClose);
          server.closeAllConnections();
        }),
      ]);
    }
  }
});

async function openEngine(settings, source, initScript, { width = 640, preparePage, contextOptions, tracePath } = {}) {
  const context = androidContext ?? await browser.newContext({ viewport: { width: 900, height: 600 }, ...contextOptions });
  let page;
  let tracing = false;
  const close = async (failed = false) => {
    try {
      if (tracing) {
        await context.tracing.stop(failed ? { path: tracePath } : undefined);
      }
    } finally {
      if (android) {
        await page?.close();
      } else {
        await context.close();
      }
    }
  };
  try {
    if (tracePath) {
      await context.tracing.start({ screenshots: true, snapshots: true });
      tracing = true;
    }
    page = await context.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await preparePage?.(page);
    if (initScript) {
      await page.addInitScript(initScript);
    }
    await page.goto(`${origin}/`);
    await loadFixture(page, settings, source, width);
    return { context, page, failures, close };
  } catch (error) {
    await close(true).catch((traceError) => console.error(traceError));
    throw error;
  }
}

async function loadFixture(page, settings, source, width) {
  await page.evaluate(async ({ values, src, size }) => {
    const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
    const { LuxPlayer } = await import("/web/lux.mjs");
    const { default: createModule } = await import("/engine/lux_web_bindings.mjs");
    const element = document.querySelector("lux-player");
    element.setAttribute("src", new URL(src, location.href).href);
    element.style.display = "block";
    element.style.width = `${size}px`;
    element.style.maxWidth = "100%";
    defineLuxPlayer();
    const module = await createModule();
    const player = LuxPlayer.create(module, { video: element.videoElement });
    for (const [key, value] of Object.entries(values)) {
      player.setSetting(key, value);
    }
    const errors = [];
    const playbackEvents = [];
    globalThis.fixture = { element, player, errors, playbackEvents };
    element.addEventListener("uierror", (event) => errors.push(String(event.detail.error)));
    for (const type of ["playing", "ended"]) {
      element.addEventListener(type, (event) => playbackEvents.push(event.type), { once: true });
    }
    element.player = player;
  }, { values: settings, src: source, size: width });
}

const fixture = (page, expression) => page.evaluate(`(() => { const { element, player } = globalThis.fixture; return (${expression}); })()`);

const adaptiveProbe = {
  video: { frameRate: 25, bitrate: 32072 },
  audio: { channels: "2", sampleRate: 48000, bitrate: 47441 },
};

const mseClips = selectedBrowser ? [
  {
    format: "H.264/AAC progressive MP4", source: "/progressive.mp4", height: 90, audio: true,
    probe: {
      video: { frameRate: 25, bitrate: 34848 },
      audio: { channels: "1", sampleRate: 44100, bitrate: 65009 },
    },
  },
  {
    format: "H.264/AAC HLS TS", source: "/mse/hls-ts.m3u8", height: 90, audio: true,
    sync: { videoStartsLater: 1920 / 90000, audioEndsLater: 480 / 90000 },
    probe: { ...adaptiveProbe, inputMimeType: "video/mp2t" },
  },
  { format: "H.264/AAC HLS fMP4", source: "/mse/hls-fmp4.m3u8", height: 90, audio: true, probe: adaptiveProbe },
  { format: "H.264/AAC DASH", source: "/mse/dash.mpd", height: 90, audio: true, probe: adaptiveProbe },
] : [{ format: "AV1 progressive MP4", source: "/av1.mp4", height: 96, audio: false }];

for (const clip of mseClips) {
  test(`${browserName} plays ${clip.format} through MSE from a trusted click`, { skip }, async (context) => {
    await playMseFromClick(clip, context);
  });
}

function observeMsePlayback() {
  const { prototype } = globalThis.MediaSource ?? globalThis.ManagedMediaSource;
  const addSourceBuffer = prototype.addSourceBuffer;
  globalThis.sourceBuffers = [];
  prototype.addSourceBuffer = function (type) {
    const buffer = addSourceBuffer.call(this, type);
    globalThis.sourceBuffers.push({ type, buffer });
    return buffer;
  };

  let playClick;
  globalThis.playCalls = [];
  document.addEventListener("click", (event) => {
    if (event.isTrusted && event.composedPath().some((node) => node.dataset?.control === "play_pause")) {
      playClick = event;
    }
  }, { capture: true });
  const play = HTMLMediaElement.prototype.play;
  HTMLMediaElement.prototype.play = function () {
    globalThis.playCalls.push(playClick !== undefined && playClick.eventPhase !== Event.NONE);
    return play.call(this);
  };
}

async function assertSourceSync(page, { videoStartsLater, audioEndsLater }) {
  const ranges = await page.evaluate(() => Object.fromEntries(globalThis.sourceBuffers.map(({ type, buffer }) => [
    type.split("/")[0],
    Array.from({ length: buffer.buffered.length }, (_, index) => ({ start: buffer.buffered.start(index), end: buffer.buffered.end(index) })),
  ])));
  const { video, audio } = ranges;
  assert.deepEqual([video.length, audio.length], [1, 1], JSON.stringify(ranges));
  const tolerance = 0.001;
  assert.ok(Math.abs(video[0].start - audio[0].start - videoStartsLater) < tolerance, JSON.stringify(ranges));
  assert.ok(Math.abs(audio[0].end - video[0].end - audioEndsLater) < tolerance, JSON.stringify(ranges));
}

async function assertOutputPolicy(page, source, probe, context) {
  const decisions = await page.evaluate(async ({ src, metadata }) => {
    const { CapabilitySession, SelectOutputPath } = await import("/web/output_selection.mjs");
    const { element } = globalThis.fixture;
    const streams = globalThis.sourceBuffers.map(({ type: outputMimeType }) => {
      const [kind] = outputMimeType.split("/");
      const codec = /; codecs="([^"]+)"$/.exec(outputMimeType)?.[1];
      if (!codec) {
        throw new Error(`Missing codec in SourceBuffer MIME type: ${outputMimeType}`);
      }
      return {
        id: kind,
        type: kind,
        codec,
        mimeType: metadata.inputMimeType ?? outputMimeType,
        ...(metadata.inputMimeType && { mseMimeType: outputMimeType }),
        ...metadata[kind],
        ...(kind === "video" && {
          width: element.videoElement.videoWidth,
          height: element.videoElement.videoHeight,
        }),
      };
    });
    const decisions = [];
    await SelectOutputPath({ renditions: [{ id: src, streams }] }, new CapabilitySession(), {
      log: ({ event, path, reason }) => decisions.push({ event, path, reason }),
    });
    return decisions;
  }, { src: source, metadata: probe });
  assert.deepEqual(decisions, [{ event: "web_output_selected", path: "mse", reason: "mse_supports_rendition" }]);
  context.diagnostic(JSON.stringify(decisions[0]));
}

async function playMseFromClick({ source, height, audio, sync, probe }, context) {
  let tracePath;
  if (traceOutput && !android) {
    await mkdir(traceOutput, { recursive: true });
    tracePath = resolve(traceOutput, `${browserName}-${basename(source)}.zip`);
  }
  const { page, failures, close } = await openEngine({}, source, observeMsePlayback, { tracePath });
  let passed = false;
  try {
    await page.waitForFunction(() => {
      const { element, player } = globalThis.fixture;
      const video = element.videoElement;
      return video.readyState >= HTMLMediaElement.HAVE_FUTURE_DATA || video.error || player.error;
    }, undefined, { timeout: 15000 });
    const beforeClick = await page.evaluate(() => {
      const { element, player } = globalThis.fixture;
      const video = element.videoElement;
      return { muted: video.muted, paused: video.paused, error: video.error?.message ?? player.error?.message ?? null, playCalls: globalThis.playCalls };
    });
    assert.deepEqual(beforeClick, { muted: false, paused: true, error: null, playCalls: [] });
    const play = page.getByRole("button", { name: "Play", exact: true });
    if (android) {
      await play.tap({ timeout: 15000 });
    } else {
      await play.click({ timeout: 15000 });
    }
    await page.waitForFunction(() => {
      const { element, player, playbackEvents } = globalThis.fixture;
      return (element.videoElement.ended && player.ended && playbackEvents.includes("ended")) || element.videoElement.error || player.error;
    }, undefined, { timeout: 15000 });
    const result = await page.evaluate(() => {
      const { element, player, errors, playbackEvents } = globalThis.fixture;
      const video = element.videoElement;
      const error = video.error?.message ?? player.error?.message ?? null;
      const quality = video.getVideoPlaybackQuality();
      return {
        onMediaSource: video.currentSrc.startsWith("blob:"),
        width: video.videoWidth,
        height: video.videoHeight,
        error,
        playCalledDuringClick: globalThis.playCalls[0],
        playbackEvents,
        multipleFrames: quality.totalVideoFrames - quality.droppedVideoFrames > 1,
        bufferedTracks: (error === null ? globalThis.sourceBuffers : []).map(({ type, buffer }) => ({
          kind: type.split("/")[0],
          reachedEnd: buffer.buffered.length > 0 && buffer.buffered.end(buffer.buffered.length - 1) >= 1.9,
        })).sort((left, right) => left.kind.localeCompare(right.kind)),
        errors,
      };
    });
    const tracks = audio ? ["audio", "video"] : ["video"];
    assert.deepEqual(result, {
      onMediaSource: true,
      width: 160,
      height,
      error: null,
      playCalledDuringClick: true,
      playbackEvents: ["playing", "ended"],
      multipleFrames: true,
      bufferedTracks: tracks.map((kind) => ({ kind, reachedEnd: true })),
      errors: [],
    });
    if (sync) {
      await assertSourceSync(page, sync);
    }
    if (probe && !android) {
      await assertOutputPolicy(page, source, probe, context);
    }
    assert.deepEqual(failures, []);
    passed = true;
  } finally {
    await close(!passed).catch((error) => {
      if (passed) {
        throw error;
      }
      console.error(error);
    });
  }
}

async function ready(page) {
  await page.waitForFunction(() => {
    const button = globalThis.fixture.element.shadowRoot.querySelector("[data-control=settings]");
    return button !== null && !button.hidden && !button.disabled;
  }, undefined, { timeout: 30000 });
}

async function openSettings(page) {
  await page.locator("lux-player [data-control=settings]").click();
  await page.getByRole("menu").waitFor();
}

test(`${browserName} paints the controls and captions in element fullscreen`, { skip: skipDesktop }, async () => {
  const { page, failures, close } = await openEngine({}, "/mse/hls-fmp4.m3u8");
  try {
    await ready(page);
    await page.evaluate(() => {
      const { player } = globalThis.fixture;
      const track = player.addTextTrackFromUrl(new URL("/captions.vtt", location.href).href, 1, "English captions", "en");
      try {
        track.mode = 2;
      } finally {
        track.dispose();
      }
    });
    await startPlayback(page, 0.1);
    await page.getByRole("button", { name: "Pause", exact: true }).click();
    await page.waitForFunction(() => globalThis.fixture.element.videoElement.paused);

    const fullscreen = "[data-control=fullscreen]";
    const cue = "[data-caption-cue]";
    await page.locator(`lux-player ${fullscreen}`).click();
    await page.waitForFunction(() => {
      const { element } = globalThis.fixture;
      return document.fullscreenElement === element
        && element.shadowRoot.querySelector(".root").dataset.presentation === "fullscreen";
    });
    assert.equal(await page.locator(`lux-player ${cue}`).textContent(), "WebVTT sidecar caption");
    for (const selector of [fullscreen, cue]) {
      const overlay = page.locator(`lux-player ${selector}`);
      const options = { animations: "disabled", timeout: 5000 };
      const visible = await overlay.screenshot(options);
      const transparent = await overlay.screenshot({ ...options, style: `${selector} { opacity: 0 !important; }` });
      assert.ok(!visible.equals(transparent), `${selector} must change the fullscreen screenshot`);
    }
    await page.locator(`lux-player ${fullscreen}`).click();
    await page.waitForFunction(() => document.fullscreenElement === null);
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("iPhone WebKit pseudo-fullscreen respects safe areas and restores the host page", {
  skip: skip || (browserName !== "webkit" && "WebKit iPhone emulation"),
}, async () => {
  const profile = demoContextOptions("iphone");
  const { page, failures, close } = await openEngine({}, "/mse/hls-fmp4.m3u8", () => {
    for (const property of ["fullscreenEnabled", "webkitFullscreenEnabled"]) {
      Object.defineProperty(document, property, { value: false });
    }
    HTMLVideoElement.prototype.webkitEnterFullscreen = () => {
      throw new Error("Automatic fullscreen chose the native video surface");
    };
  }, { width: 320, contextOptions: profile });
  try {
    await ready(page);
    const insets = { top: 47, right: 13, bottom: 34, left: 21 };
    await page.evaluate((insets) => {
      const { element } = globalThis.fixture;
      const sheet = element.shadowRoot.querySelector("style");
      sheet.textContent = sheet.textContent.replace(/env\(safe-area-inset-(top|right|bottom|left)\)/g,
        (_, side) => `${insets[side]}px`);
      document.body.style.cssText = "margin: 0; padding: 400px 0 1000px";
      document.documentElement.style.cssText =
        "overflow-x: clip !important; overflow-y: scroll; overscroll-behavior-y: contain !important";
      window.scrollTo(0, 280);
    }, insets);
    await page.waitForFunction(() => window.scrollY === 280);
    const frame = page.locator("lux-player .frame");
    const root = page.locator("lux-player .root");
    const fullscreen = page.locator("lux-player [data-control=fullscreen]");
    const scrollStyles = () => page.evaluate(() => {
      const { style } = document.documentElement;
      return ["overflow-x", "overflow-y", "overscroll-behavior-x", "overscroll-behavior-y"].map((property) =>
        [style.getPropertyValue(property), style.getPropertyPriority(property)]);
    });
    const inlineBox = await root.boundingBox();
    const inlineStyles = await scrollStyles();
    const { width, height } = profile.viewport;

    assert.equal(await fixture(page, "element.fullscreenMode"), "pseudo");
    await fullscreen.tap();
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".root").dataset.presentation === "fullscreen");
    assert.equal(await frame.evaluate((node) => node.matches(":modal")), true);
    assert.deepEqual(await frame.boundingBox(), { x: 0, y: 0, width, height });
    const safeBox = {
      x: insets.left, y: insets.top,
      width: width - insets.left - insets.right, height: height - insets.top - insets.bottom,
    };
    assert.deepEqual(await root.boundingBox(), safeBox);
    const button = await fullscreen.boundingBox();
    assert.ok(button.x >= safeBox.x && button.x + button.width <= safeBox.x + safeBox.width);
    assert.ok(button.y >= safeBox.y && button.y + button.height <= safeBox.y + safeBox.height);
    assert.deepEqual(await page.evaluate(() => {
      const style = getComputedStyle(document.documentElement);
      return [style.overflow, style.overscrollBehavior];
    }), ["hidden", "none"]);

    await fullscreen.tap();
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".root").dataset.presentation === "inline");
    assert.equal(await frame.evaluate((node) => node.open), false);
    assert.equal(await page.evaluate(() => window.scrollY), 280);
    assert.deepEqual(await root.boundingBox(), inlineBox);
    assert.deepEqual(await scrollStyles(), inlineStyles);
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("Chromium hands playing MSE video to picture-in-picture and restores inline controls", { skip: skipChromium }, async () => {
  const { page, failures, close } = await openEngine({}, "/switch/master.m3u8");
  try {
    await ready(page);
    await startPlayback(page, 0.1);
    assert.equal(await fixture(page, 'element.videoElement.currentSrc.startsWith("blob:")'), true);

    const root = page.locator("lux-player .root");
    const button = page.getByRole("button", { name: "Picture in picture", exact: true });
    await button.click();
    await page.waitForFunction(() => {
      const { element } = globalThis.fixture;
      return element.shadowRoot.pictureInPictureElement === element.videoElement
        && element.shadowRoot.querySelector(".root").dataset.presentation === "picture_in_picture";
    });
    assert.equal(await root.getAttribute("data-pip-suspended"), "");
    assert.equal(await root.getAttribute("data-controls"), "hidden");
    const pipTime = await fixture(page, "element.videoElement.currentTime");
    await page.waitForFunction((time) => globalThis.fixture.element.videoElement.currentTime > time, pipTime);

    await page.evaluate(() => document.exitPictureInPicture());
    await page.waitForFunction(() => {
      const { element } = globalThis.fixture;
      const root = element.shadowRoot.querySelector(".root");
      return element.shadowRoot.pictureInPictureElement === null && root.dataset.presentation === "inline"
        && !root.hasAttribute("data-pip-suspended");
    });
    await page.locator("lux-player video").hover();
    await button.waitFor({ state: "visible" });
    assert.equal(await button.getAttribute("aria-pressed"), "false");
    assert.deepEqual(await fixture(page, "[element.videoElement.paused, element.videoElement.ended, element.videoElement.error, player.error, ...globalThis.fixture.errors]"),
      [false, false, null, null]);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("the settings menu lists audio and quality, and a choice changes the track on the player", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({}, "/hls/master.m3u8");
  try {
    await ready(page);
    assert.deepEqual(await fixture(page, "element.ui !== null && globalThis.fixture.errors"), []);
    await openSettings(page);
    assert.deepEqual(await page.getByRole("menuitem").allTextContents(), ["Audio", "Quality", "Speed"]);
    assert.equal(await page.locator("lux-player [data-control=settings]").getAttribute("aria-expanded"), "true");

    await page.getByRole("menuitem", { name: "Audio" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    const audio = await page.getByRole("menuitemradio").allTextContents();
    assert.equal(audio.length, 2, JSON.stringify(audio));
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "true");
    assert.equal(await page.getByRole("menuitemradio").nth(1).getAttribute("aria-checked"), "false");
    await page.getByRole("menuitemradio").nth(1).click();
    await page.getByRole("menu").waitFor({ state: "detached" });

    await openSettings(page);
    await page.getByRole("menuitem", { name: "Audio" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menuitemradio").nth(1).getAttribute("aria-checked"), "true");
    await page.keyboard.press("Escape");
    await page.keyboard.press("Escape");

    await openSettings(page);
    await page.getByRole("menuitem", { name: "Quality" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    const quality = await page.getByRole("menuitemradio").allTextContents();
    assert.ok(quality.length >= 3, JSON.stringify(quality));
    assert.equal(quality[0], "Auto");
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio").nth(quality.length - 1).click();
    await page.getByRole("menu").waitFor({ state: "detached" });
    await openSettings(page);
    await page.getByRole("menuitem", { name: "Quality" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menuitemradio").nth(quality.length - 1).getAttribute("aria-checked"), "true");
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a click and the shared keys play, pause and seek through the machine, and the seek bar follows", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({}, "/hls/master.m3u8");
  try {
    await ready(page);
    await page.getByRole("button", { name: "Play" }).click();
    await page.getByRole("button", { name: "Pause" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), false);
    await page.waitForFunction(() => globalThis.fixture.element.videoElement.currentTime > 0.3, undefined, { timeout: 30000 });
    const width = () => page.locator("lux-player [part=seekbar-played]").evaluate((node) => Number.parseFloat(node.style.width));
    await page.waitForFunction(() => Number.parseFloat(globalThis.fixture.element.shadowRoot.querySelector("[part=seekbar-played]").style.width) > 0, undefined, { timeout: 30000 });
    assert.ok((await width()) > 0);
    assert.match(await page.locator("lux-player [part=time]").textContent(), /^0:0\d \/ 0:0[12]$/);

    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("k");
    await page.getByRole("button", { name: "Play" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), true);
    const held = await width();
    await page.evaluate(() => new Promise((resolveFrames) => requestAnimationFrame(() => requestAnimationFrame(resolveFrames))));
    assert.equal(await width(), held);
    await page.keyboard.press("Space");
    await page.getByRole("button", { name: "Pause" }).waitFor();
    await page.keyboard.press("m");
    await page.waitForFunction(() => globalThis.fixture.player.muted === true);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[data-control=mute]").getAttribute("aria-pressed") === "true");

    const box = await page.locator("lux-player [part=seekbar]").boundingBox();
    await page.mouse.click(box.x + box.width * 0.9, box.y + box.height / 2);
    await page.waitForFunction(() => globalThis.fixture.player.currentTime > 1.5, undefined, { timeout: 30000 });
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("the shared menu selects captions and speed, and c restores the selected track", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({}, "/hls/master.m3u8");
  try {
    await ready(page);
    await page.evaluate(() => {
      const { player } = globalThis.fixture;
      player.addTextTrack(1, "English captions", "en").dispose();
      const url = new URL("/captions.vtt", location.href).href;
      globalThis.fixture.captions = player.addTextTrackFromUrl(url, 1, "French captions", "fr");
    });

    assert.equal(await page.getByRole("button", { name: "Captions" }).count(), 0);
    assert.equal(await page.getByRole("button", { name: "Speed" }).count(), 0);
    const settings = page.locator("lux-player [data-control=settings]");
    await openSettings(page);
    await page.getByRole("menuitem", { name: "Captions" }).click();
    const off = page.getByRole("menuitemradio", { name: "Off" });
    await off.waitFor();
    assert.equal(await off.getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "French captions" }).click();
    await page.getByRole("menu").waitFor({ state: "detached" });
    await page.waitForFunction(() => globalThis.fixture.captions.mode === 2);
    const cue = page.locator("lux-player [data-caption-cue]");
    await cue.waitFor({ state: "attached", timeout: 5000 });
    assert.equal(await cue.textContent(), "WebVTT sidecar caption");

    await settings.focus();
    await page.keyboard.press("c");
    await page.waitForFunction(() => globalThis.fixture.captions.mode === 0);
    await cue.waitFor({ state: "detached", timeout: 5000 });
    await page.keyboard.press("Shift+C");
    await page.waitForFunction(() => globalThis.fixture.captions.mode === 2);
    await cue.waitFor({ state: "attached", timeout: 5000 });

    await openSettings(page);
    await page.getByRole("menuitem", { name: "Speed" }).click();
    const normal = page.getByRole("menuitemradio", { name: "Normal" });
    await normal.waitFor();
    assert.equal(await normal.getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio", { name: "1.5×" }).press("Space");
    await page.getByRole("menu").waitFor({ state: "detached" });
    await page.waitForFunction(() => globalThis.fixture.player.playbackRate === 1.5);
    await page.evaluate(() => globalThis.fixture.captions.dispose());
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test(`${browserName} operates the settings menu with keyboard shortcuts disabled`, { skip: skipDesktop }, async () => {
  const { page, failures, close } = await openEngine({
    "ui.keyboard_shortcuts.enabled": false,
    "ui.spatial_navigation": "off",
  }, "/hls/master.m3u8");
  try {
    page.setDefaultTimeout(5000);
    await ready(page);
    const settings = page.getByRole("button", { name: "Settings" });
    const waitForFocus = (control) => control.and(page.locator(":focus")).waitFor({ timeout: 3000 });
    await settings.focus();
    await page.keyboard.press("Enter");
    const rootMenu = page.getByRole("menu", { name: "Settings" });
    const speed = rootMenu.getByRole("menuitem", { name: "Speed" });
    await speed.waitFor();
    await page.keyboard.press("ArrowUp");
    await waitForFocus(speed);
    await page.keyboard.press("ArrowRight");
    const speedMenu = page.getByRole("menu", { name: "Speed" });
    const slowest = speedMenu.getByRole("menuitemradio", { name: "0.5×", exact: true });
    await slowest.waitFor({ timeout: 3000 });
    await waitForFocus(slowest);
    await page.keyboard.press("ArrowDown");
    const slower = speedMenu.getByRole("menuitemradio", { name: "0.75×", exact: true });
    await waitForFocus(slower);
    await page.keyboard.press("Space");
    await speedMenu.waitFor({ state: "detached" });
    assert.equal(await fixture(page, "player.playbackRate"), 0.75);
    await waitForFocus(settings);

    await page.keyboard.press("Enter");
    await rootMenu.waitFor();
    await page.keyboard.press("ArrowUp");
    await waitForFocus(speed);
    await page.keyboard.press("Enter");
    await speedMenu.waitFor();
    await page.keyboard.press("Escape");
    await rootMenu.waitFor();
    await waitForFocus(speed);
    await page.keyboard.press("Escape");
    await rootMenu.waitFor({ state: "detached" });
    await waitForFocus(settings);
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test(`${browserName} dismisses settings menus when tabbing to another control`, { skip: skipDesktop }, async () => {
  const { page, failures, close } = await openEngine({
    "ui.keyboard_shortcuts.enabled": false,
    "ui.pip.enabled": false,
    "ui.spatial_navigation": "off",
  }, "/hls/master.m3u8");
  try {
    await ready(page);
    await page.evaluate(() => {
      const { element } = globalThis.fixture;
      for (const position of ["before", "after"]) {
        const input = document.createElement("input");
        input.id = `${position}-player`;
        element[position](input);
      }
    });
    const settings = page.getByRole("button", { name: "Settings" });
    const menu = page.getByRole("menu");
    const panel = page.locator("lux-player [part=menu]");
    const focus = page.locator(":focus");
    const expectFocused = (control) => control.and(focus).waitFor({ timeout: 3000 });
    const settleFocus = () => page.evaluate(() =>
      new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done))));
    const focusTarget = () => page.evaluate(() => {
      const active = globalThis.fixture.element.shadowRoot.activeElement ?? document.activeElement;
      return active.dataset.control ?? active.dataset.chrome ?? active.getAttribute("part") ?? active.getAttribute("id") ?? active.localName;
    });
    const nativeDestination = async (key) => {
      await settings.focus();
      await settleFocus();
      await page.keyboard.press(key);
      await settleFocus();
      const target = await focusTarget();
      assert.ok(target && target !== "settings", `${key} did not move focus from Settings`);
      return target;
    };
    const openSettings = async () => {
      await settings.focus();
      await page.keyboard.press("Enter");
      await expectFocused(menu.getByRole("menuitem").first());
    };

    const next = await nativeDestination("Tab");
    const previous = await nativeDestination("Shift+Tab");
    await openSettings();
    await page.keyboard.press("Tab");
    await panel.waitFor({ state: "hidden", timeout: 3000 });
    await settleFocus();
    assert.equal(await focusTarget(), next);
    assert.equal(await settings.getAttribute("aria-expanded"), "false");

    await openSettings();
    await page.keyboard.press("ArrowUp");
    await expectFocused(menu.getByRole("menuitem", { name: "Speed" }));
    await page.keyboard.press("Enter");
    await expectFocused(menu.getByRole("menuitemradio", { name: "0.5×", exact: true }));
    await page.keyboard.press("Shift+Tab");
    await panel.waitFor({ state: "hidden", timeout: 3000 });
    await settleFocus();
    assert.equal(await focusTarget(), previous);
    assert.equal(await settings.getAttribute("aria-expanded"), "false");

    await openSettings();
    await settings.evaluate((button) => {
      button.getRootNode().activeElement.dispatchEvent(new KeyboardEvent("keydown", {
        key: "Tab", bubbles: true, composed: true,
      }));
      button.click();
    });
    await expectFocused(menu.getByRole("menuitem").first());
    assert.equal(await settings.getAttribute("aria-expanded"), "true");
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("on the tv layout every control is reachable with the arrow keys and Enter alone", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({ "ui.spatial_navigation": "on" }, "/hls/master.m3u8");
  try {
    await ready(page);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.root').getAttribute('data-layout')"), "tv");
    const active = () => page.evaluate(() => globalThis.fixture.element.shadowRoot.activeElement?.getAttribute("data-control") ?? null);
    await page.locator("lux-player [part=root]").focus();
    const reached = new Set();
    const walk = async (key) => {
      await page.keyboard.press(key);
      await page.evaluate(() => new Promise((resolveFrame) => requestAnimationFrame(() => resolveFrame())));
      const name = await active();
      if (name !== null) {
        reached.add(name);
      }
      return name;
    };
    await walk("ArrowRight");
    for (let step = 0; step < 6; step += 1) {
      await walk("ArrowRight");
    }
    for (let step = 0; step < 3; step += 1) {
      await walk("ArrowUp");
      await walk("ArrowDown");
      await walk("ArrowLeft");
    }
    for (const name of ["play_pause", "mute", "volume", "settings", "fullscreen", "seek_bar"]) {
      assert.ok(reached.has(name), `${name} was not reached: ${[...reached].join(", ")}`);
    }
    for (let step = 0; step < 8 && (await active()) !== "play_pause"; step += 1) {
      await page.keyboard.press("ArrowLeft");
    }
    assert.equal(await active(), "play_pause");
    await page.keyboard.press("Enter");
    await page.getByRole("button", { name: "Pause" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test(`${browserName} keeps TV remote focus visible in a compact settings menu`, { skip: skipDesktop }, async () => {
  const { page, failures, close } = await openEngine({
    "ui.keyboard_shortcuts.enabled": false,
    "ui.spatial_navigation": "on",
  }, "/hls/master.m3u8", undefined, { width: 500 });
  try {
    await page.evaluate(() => { document.documentElement.dataset.luxDensity = "tv"; });
    await ready(page);
    const root = page.locator("lux-player [part=root]");
    const clippedControls = () => root.evaluate((playerRoot) => {
      const playerBounds = playerRoot.getBoundingClientRect();
      const controls = [...playerRoot.querySelectorAll("[part=controls] :is(button, input, [part=time])")];
      return controls.filter((control) => {
        const bounds = control.getBoundingClientRect();
        return bounds.width > 0 && bounds.height > 0 && (
          bounds.left < playerBounds.left || bounds.right > playerBounds.right ||
          bounds.top < playerBounds.top || bounds.bottom > playerBounds.bottom
        );
      }).map((control) => ({
        name: control.getAttribute("aria-label") ?? control.getAttribute("part"),
        control: control.getBoundingClientRect().toJSON(),
        player: playerBounds.toJSON(),
      }));
    });
    assert.deepEqual(await clippedControls(), [], "The TV toolbar clips visible controls at 500px");
    const settings = page.getByRole("button", { name: "Settings" });
    const focus = page.locator(":focus");
    const waitForFocus = (control) => control.and(focus).waitFor({ timeout: 3000 });
    const panel = page.locator("lux-player [part=menu]");
    const rootMenu = page.getByRole("menu", { name: "Settings" });
    const speed = rootMenu.getByRole("menuitem", { name: "Speed" });
    const speedMenu = page.getByRole("menu", { name: "Speed" });
    const slowest = speedMenu.getByRole("menuitemradio", { name: "0.5×", exact: true });
    const fastest = speedMenu.getByRole("menuitemradio", { name: "2×", exact: true });
    const assertVisibleInPlayer = async (control) => {
      await waitForFocus(control);
      const bounds = await control.boundingBox();
      const menuBounds = await panel.boundingBox();
      const playerBounds = await root.boundingBox();
      assert.ok(menuBounds.y >= playerBounds.y && menuBounds.y + menuBounds.height <= playerBounds.y + playerBounds.height,
        `Settings menu extends outside the player: ${JSON.stringify({ menuBounds, playerBounds })}`);
      assert.ok(bounds.y >= menuBounds.y && bounds.y + bounds.height <= menuBounds.y + menuBounds.height,
        `Focused settings item is clipped: ${JSON.stringify({ bounds, menuBounds })}`);
    };

    await root.focus();
    for (let step = 0; step < 8 && await settings.and(focus).count() === 0; step += 1) {
      await page.keyboard.press("ArrowRight");
      await page.evaluate(() => new Promise((resolveFrame) => requestAnimationFrame(resolveFrame)));
    }
    await waitForFocus(settings);
    await page.keyboard.press("Enter");
    await waitForFocus(rootMenu.getByRole("menuitem").first());
    await page.keyboard.press("ArrowUp");
    await waitForFocus(speed);
    await page.keyboard.press("Enter");
    await assertVisibleInPlayer(slowest);
    await page.keyboard.press("ArrowUp");
    await assertVisibleInPlayer(fastest);
    await page.keyboard.press("ArrowDown");
    await assertVisibleInPlayer(slowest);
    await page.keyboard.press("ArrowLeft");
    await waitForFocus(speed);
    await page.keyboard.press("ArrowRight");
    await waitForFocus(slowest);
    await page.locator("lux-player").evaluate((node) => { node.style.width = "140px"; });
    assert.deepEqual(await clippedControls(), [], "The TV toolbar clips visible controls at 140px");
    const menuBounds = await panel.boundingBox();
    const playerBounds = await root.boundingBox();
    assert.ok(menuBounds.x >= playerBounds.x && menuBounds.x + menuBounds.width <= playerBounds.x + playerBounds.width,
      `Settings menu extends across the player edge: ${JSON.stringify({ menuBounds, playerBounds })}`);
    await page.keyboard.press("ArrowUp");
    await waitForFocus(fastest);
    await page.keyboard.press("Enter");
    await panel.waitFor({ state: "hidden", timeout: 3000 });
    await waitForFocus(settings);
    assert.equal(await fixture(page, "player.playbackRate"), 2);
    assert.deepEqual(await root.evaluate((node) => [node.scrollLeft, node.scrollTop]), [0, 0]);
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("phone touch targets stay inside the player and operate the playback controls", { skip: skipChromium }, async () => {
  const { context, page, failures, close } = await openEngine({}, "/switch/master.m3u8", undefined, {
    contextOptions: { viewport: { width: 360, height: 800 }, isMobile: true, hasTouch: true, reducedMotion: "reduce" },
  });
  try {
    page.setDefaultTimeout(10000);
    await page.evaluate(() => { document.documentElement.dataset.luxDensity = "phone"; });
    await ready(page);
    const root = page.locator("lux-player [part=root]");
    assert.equal(await root.getAttribute("data-layout"), "mobile");
    const rootBox = await root.boundingBox();
    const controlsBox = await page.locator("lux-player [part=controls]").boundingBox();
    assert.ok(controlsBox.y > rootBox.y, JSON.stringify({ controlsBox, rootBox }));
    const fullscreen = page.getByRole("button", { name: "Full screen" });
    const settings = page.getByRole("button", { name: "Settings" });
    const stats = page.getByRole("button", { name: "Statistics" });
    const mute = page.getByRole("button", { name: "Mute" });
    const play = page.getByRole("button", { name: "Play", exact: true });
    const volume = page.getByRole("slider", { name: "Volume" });
    const seek = page.locator("lux-player [part=seekbar]");
    for (const control of [play, seek, mute, volume, settings, stats, fullscreen]) {
      const box = await control.boundingBox();
      assert.ok(box && box.width >= 48 && box.height >= 48, `Undersized touch target: ${JSON.stringify(box)}`);
      assert.ok(box.x >= rootBox.x && box.x + box.width <= rootBox.x + rootBox.width &&
        box.y >= rootBox.y && box.y + box.height <= rootBox.y + rootBox.height,
        `Touch target outside the player: ${JSON.stringify(box)}`);
    }

    await play.tap();
    await page.waitForFunction(() => globalThis.fixture.element.videoElement.currentTime > 0.1);
    await page.getByRole("button", { name: "Pause", exact: true }).tap();
    await play.waitFor();
    assert.equal(await fixture(page, "player.paused"), true);
    const surface = page.locator("lux-player [part=surface]");
    const surfacePoint = { x: 12, y: (controlsBox.y - rootBox.y) / 2 };
    await surface.tap({ position: surfacePoint });
    await play.waitFor({ state: "hidden" });
    await surface.tap({ position: surfacePoint });
    await play.waitFor();
    assert.equal(await fixture(page, "player.paused"), true);

    const seekBox = await seek.boundingBox();
    await seek.tap({ position: { x: Math.floor(seekBox.width * 0.75), y: seekBox.height / 2 } });
    await page.waitForFunction(() => {
      const { element, player } = globalThis.fixture;
      return Math.abs(element.videoElement.currentTime / player.duration - 0.75) < 0.04;
    });
    await mute.tap();
    assert.equal(await fixture(page, "player.muted"), true);
    await mute.tap();
    assert.equal(await fixture(page, "player.muted"), false);
    const volumeBox = await volume.boundingBox();
    await volume.tap({ position: { x: Math.floor(volumeBox.width / 2), y: volumeBox.height / 2 } });
    await page.waitForFunction(() => Math.abs(globalThis.fixture.player.volume - 0.5) < 0.1);
    await stats.tap();
    await page.locator("lux-player [part=stats]").waitFor();
    await stats.tap();
    await page.locator("lux-player [part=stats]").waitFor({ state: "hidden" });

    await page.evaluate(() => {
      const { player } = globalThis.fixture;
      globalThis.fixture.captions = player.addTextTrack(1, "English captions", "en");
    });
    const menu = page.getByRole("menu");
    const openGroup = async (name) => {
      await settings.tap();
      await menu.getByRole("menuitem", { name }).tap();
      await page.getByRole("menu", { name, exact: true }).waitFor();
    };
    for (const name of ["Audio", "Quality"]) {
      await openGroup(name);
      const choice = menu.getByRole("menuitemradio").last();
      assert.equal(await choice.getAttribute("aria-checked"), "false");
      await choice.tap();
      await menu.waitFor({ state: "detached" });
      await openGroup(name);
      assert.equal(await choice.getAttribute("aria-checked"), "true");
      await page.getByRole("button", { name, exact: true }).tap();
      await surface.tap({ position: surfacePoint });
      await menu.waitFor({ state: "detached" });
    }
    await openGroup("Captions");
    await menu.getByRole("menuitemradio", { name: "English captions" }).tap();
    await menu.waitFor({ state: "detached" });
    assert.equal(await fixture(page, "globalThis.fixture.captions.mode"), 2);
    await openGroup("Speed");
    const menuPanel = page.locator("lux-player [part=menu]");
    const panelBox = await menuPanel.boundingBox();
    assert.ok(panelBox.y >= rootBox.y && panelBox.y + panelBox.height <= rootBox.y + rootBox.height);
    const fastest = menu.getByRole("menuitemradio", { name: "2×", exact: true });
    const initialBox = await fastest.boundingBox();
    const panelBottom = panelBox.y + panelBox.height;
    assert.ok(initialBox.y >= panelBottom);
    const distance = await menuPanel.evaluate((node) => node.scrollHeight - node.clientHeight);
    const cdp = await context.newCDPSession(page);
    try {
      await cdp.send("Input.synthesizeScrollGesture", {
        x: Math.floor(panelBox.x + panelBox.width / 2),
        y: Math.floor(panelBottom - 24),
        yDistance: -distance,
        gestureSourceType: "touch",
        preventFling: true,
      });
    } finally {
      await cdp.detach();
    }
    const choiceBox = await fastest.boundingBox();
    const tapY = choiceBox.y + choiceBox.height / 2;
    assert.ok(tapY > panelBox.y && tapY < panelBottom, JSON.stringify({ choiceBox, panelBox }));
    await page.touchscreen.tap(choiceBox.x + choiceBox.width / 2, tapY);
    await menu.waitFor({ state: "detached" });
    assert.equal(await fixture(page, "player.playbackRate"), 2);

    await openGroup("Speed");
    await page.keyboard.press("ArrowUp");
    await page.waitForFunction(() => {
      const { shadowRoot } = globalThis.fixture.element;
      const item = shadowRoot.activeElement;
      if (!item?.matches('[role="menuitemradio"][data-highlighted]') || item.textContent !== "2×") {
        return false;
      }
      const panel = shadowRoot.querySelector("[part=menu]").getBoundingClientRect();
      const bounds = item.getBoundingClientRect();
      return bounds.top >= panel.top && bounds.bottom <= panel.bottom;
    });
    await page.keyboard.press("Enter");
    await menu.waitFor({ state: "detached" });
    assert.deepEqual(await root.evaluate((node) => [node.scrollLeft, node.scrollTop]), [0, 0]);
    await fullscreen.tap();
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element);
    assert.deepEqual(await fixture(page, "globalThis.fixture.errors"), []);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});

test("a decode failure shows the error panel with the catalogue string", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({}, "/unsupported.webm");
  try {
    const panel = page.locator("lux-player [part=error]");
    await panel.waitFor({ state: "visible", timeout: 30000 });
    assert.match(await panel.innerText(), /Playback error\s+(Network error|Decoder error|Playback stopped\.) (Error )?\d{4}\./);
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a stall shorter than the spinner delay shows no spinner", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({ "ui.spinner.delay_ms": 60000 }, "/hls/master.m3u8");
  try {
    const seen = await page.evaluate(() => new Promise((resolveSeen) => {
      const root = globalThis.fixture.element.shadowRoot.querySelector(".root");
      const phases = new Set();
      let spinnerShown = false;
      const poll = () => {
        phases.add(root.getAttribute("data-phase"));
        spinnerShown ||= !globalThis.fixture.element.shadowRoot.querySelector("[part=spinner]").hidden;
        if (phases.has("paused") || phases.has("error")) {
          resolveSeen({ phases: [...phases], spinnerShown });
        } else {
          requestAnimationFrame(poll);
        }
      };
      poll();
    }));
    assert.ok(seen.phases.includes("loading"), JSON.stringify(seen));
    assert.equal(seen.spinnerShown, false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

async function chooseSetting(page, group, label) {
  await openSettings(page);
  await page.getByRole("menuitem", { name: group }).click();
  await page.getByRole("menuitemradio").first().waitFor();
  await page.getByRole("menuitemradio", { name: label, exact: true }).click();
  await page.getByRole("menu").waitFor({ state: "detached" });
}

function observeTimeline() {
  const video = globalThis.fixture.element.videoElement;
  const timeline = { waiting: 0, regressions: [], widths: [], choices: [], last: 0 };
  globalThis.timeline = timeline;
  video.addEventListener("waiting", () => {
    timeline.waiting += 1;
  });
  document.addEventListener("click", (event) => {
    if (event.composedPath().some((node) => node.getAttribute?.("role") === "menuitemradio")) {
      timeline.choices.push(video.currentTime);
    }
  }, { capture: true });
  const sample = () => {
    const time = video.currentTime;
    if (time + 0.001 < timeline.last) {
      timeline.regressions.push({ from: timeline.last, to: time });
    }
    timeline.last = time;
    requestAnimationFrame(sample);
  };
  const sampleFrame = (_now, { mediaTime, width }) => {
    if (timeline.widths.at(-1)?.width !== width) {
      timeline.widths.push({ at: mediaTime, width });
    }
    video.requestVideoFrameCallback(sampleFrame);
  };
  sample();
  video.requestVideoFrameCallback(sampleFrame);
}

function measureTone() {
  const video = globalThis.fixture.element.videoElement;
  const context = new AudioContext();
  const analyser = context.createAnalyser();
  analyser.fftSize = 8192;
  context.createMediaElementSource(video).connect(analyser);
  analyser.connect(context.destination);
  const bins = new Float32Array(analyser.frequencyBinCount);
  const heard = [];
  globalThis.tone = {
    heard,
    resume: () => context.resume(),
    peak() {
      analyser.getFloatFrequencyData(bins);
      let best = 0;
      for (let index = 1; index < bins.length; index += 1) {
        if (bins[index] > bins[best]) {
          best = index;
        }
      }
      return bins[best] > -70 ? Math.round((best * context.sampleRate) / analyser.fftSize) : 0;
    },
  };
  const listen = () => {
    const frequency = globalThis.tone.peak();
    if (frequency !== 0 && Math.abs(frequency - (heard.at(-1)?.frequency ?? 0)) > 25) {
      heard.push({ at: video.currentTime, frequency });
    }
    requestAnimationFrame(listen);
  };
  listen();
}

async function startPlayback(page, until) {
  await page.getByRole("button", { name: "Play", exact: true }).click();
  await page.waitForFunction((time) => globalThis.fixture.element.videoElement.currentTime > time, until, { timeout: 30000 });
}

async function settled(page, seconds) {
  await page.waitForFunction((time) => globalThis.fixture.element.videoElement.currentTime > time, await fixture(page, `element.videoElement.currentTime + ${seconds}`), { timeout: 30000 });
  return page.evaluate(() => {
    const { element, player, errors } = globalThis.fixture;
    return { ...globalThis.timeline, paused: element.videoElement.paused, ended: element.videoElement.ended, error: element.videoElement.error?.message ?? player.error?.message ?? null, errors };
  });
}

function assertUninterrupted(result) {
  assert.deepEqual({ waiting: result.waiting, regressions: result.regressions, paused: result.paused, ended: result.ended, error: result.error, errors: result.errors },
    { waiting: 0, regressions: [], paused: false, ended: false, error: null, errors: [] }, JSON.stringify(result));
}

test("a quality choice while playing reaches the picture within three seconds of media time", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({ "abr.enabled": false }, "/switch/master.m3u8");
  try {
    await ready(page);
    await startPlayback(page, 2.5);
    await page.evaluate(observeTimeline);
    assert.equal(await fixture(page, "element.videoElement.videoWidth"), 160);
    await chooseSetting(page, "Quality", "180p");
    await page.waitForFunction(() => globalThis.timeline.widths.at(-1)?.width === 320, undefined, { timeout: 30000 });
    const result = await settled(page, 1);
    assert.equal(result.choices.length, 1, JSON.stringify(result));
    assert.deepEqual(result.widths.map(({ width }) => width), [160, 320], JSON.stringify(result.widths));
    const statistics = await fixture(page, "({ switches: Number(player.getStatistics().renditionSwitchCount), bitrate: Number(player.getStatistics().averagePlaybackBitrateKbps) })");
    assert.ok(statistics.switches >= 1, JSON.stringify(statistics));
    assert.ok(statistics.bitrate > 0, JSON.stringify(statistics));
    const [choiceTime] = result.choices;
    const switchTime = result.widths[1].at;
    const elapsed = switchTime - choiceTime;
    assert.ok(elapsed > 0 && elapsed <= 3, `the picture changed ${elapsed} s after the choice (${choiceTime} s to frame at ${switchTime} s)`);
    assertUninterrupted(result);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("an audio language choice while playing is heard within two seconds and the video keeps playing", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({ "abr.enabled": false }, "/switch/master.m3u8");
  try {
    await ready(page);
    await startPlayback(page, 1);
    await page.evaluate(measureTone);
    await page.evaluate(() => globalThis.tone.resume());
    await page.waitForFunction(() => Math.abs(globalThis.tone.peak() - 440) < 25, undefined, { timeout: 30000 });
    await page.evaluate(observeTimeline);
    await chooseSetting(page, "Audio", "Espanol");
    await page.waitForFunction(() => globalThis.tone.heard.some(({ frequency }) => Math.abs(frequency - 660) < 25), undefined, { timeout: 30000 });
    const result = await settled(page, 1);
    const heard = await page.evaluate(() => globalThis.tone.heard);
    const spanish = heard.find(({ frequency }) => Math.abs(frequency - 660) < 25);
    assert.equal(result.choices.length, 1, JSON.stringify(result));
    const elapsed = spanish.at - result.choices[0];
    assert.ok(elapsed > 0 && elapsed <= 2, `the new language was heard ${elapsed} s of media time after the choice: ${JSON.stringify(heard)}`);
    assert.ok(Math.abs((await page.evaluate(() => globalThis.tone.peak())) - 660) < 25);
    assert.deepEqual(result.widths.map(({ width }) => width), [160], JSON.stringify(result.widths));
    assertUninterrupted(result);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a small element shows its size and the cap it puts on the quality in the statistics panel", { skip: skipChromium }, async () => {
  const { context, page, failures } = await openEngine({}, "/switch/master.m3u8", undefined, { width: 160 });
  try {
    await ready(page);
    await page.getByRole("button", { name: "Statistics" }).click();
    await startPlayback(page, 2.5);
    await page.waitForFunction(() => /Capped at/.test(globalThis.fixture.element.shadowRoot.querySelector("[part=stats]").innerText), undefined, { timeout: 30000 });
    const stats = await page.locator("lux-player [part=stats]").innerText();
    assert.match(stats, /Display\s+160×\d+/, stats);
    assert.match(stats, /Capped at\s+90p \(display\)/, stats);
    assert.equal(await fixture(page, "element.videoElement.videoWidth"), 160);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("automatic quality stays within the display box and rises when the element is enlarged", { skip: skipChromium }, async () => {
  const requests = [];
  const resize = Promise.withResolvers();
  const preparePage = async (page) => {
    await page.route("**/viewport/video_*/seg_*.m4s", async (route) => {
      const path = new URL(route.request().url()).pathname;
      const [, rendition, index] = /^\/viewport\/video_(low|high)\/seg_(\d+)\.m4s$/.exec(path);
      const segment = Number(index);
      requests.push({ rendition, segment });
      if (segment === 3) {
        await resize.promise;
      }
      await route.continue();
    });
  };
  const { context, page, failures } = await openEngine({
    "abr.default_bandwidth_bps": 200000,
    "abr.switch_buffer_ms": 2500,
  }, "/viewport/master.m3u8", undefined, { width: 320, preparePage });
  try {
    await ready(page);
    await page.evaluate(observeTimeline);
    await startPlayback(page, 2.1);
    await page.waitForFunction(() => globalThis.timeline.widths.at(-1)?.width === 320);
    assert.ok(requests.some(({ rendition, segment }) => rendition === "low" && segment >= 2), JSON.stringify(requests));
    assert.ok(requests.every(({ rendition, segment }) => rendition === "low" || segment === 0), JSON.stringify(requests));
    assert.equal(await fixture(page, "element.videoElement.videoHeight"), 180);
    assert.deepEqual(await fixture(page, "[element.videoElement.clientWidth, element.videoElement.clientHeight]"), [320, 180]);
    const { renditionCapHeight, renditionCapReason } = await fixture(page, "player.getStatistics()");
    assert.equal(renditionCapHeight, 180);
    assert.equal(renditionCapReason, "display");

    await page.locator("lux-player").evaluate((element) => { element.style.width = "640px"; });
    await page.waitForFunction(() => globalThis.fixture.player.getStatistics().displayWidth === 640);
    resize.resolve();
    await page.waitForFunction(() => globalThis.timeline.widths.at(-1)?.width === 640, undefined, { timeout: 15000 });
    assert.deepEqual(await page.evaluate(() => globalThis.timeline.widths.map(({ width }) => width)), [320, 640]);
    assert.ok(requests.some(({ rendition, segment }) => rendition === "high" && segment > 0), JSON.stringify(requests));
    assert.equal(await fixture(page, "element.videoElement.videoHeight"), 360);
    assert.deepEqual(await fixture(page, "[player.error, element.videoElement.error, ...globalThis.fixture.errors]"), [null, null]);
    assert.deepEqual(failures, []);
  } finally {
    resize.resolve();
    await context.close();
  }
});

test("Chrome on Android locks landscape and keeps the controls visible in element fullscreen", {
  skip: skip || (!android && "Android Chrome player element test"),
}, async () => {
  const { page, failures, close } = await openEngine({
    "ui.fullscreen.lock_orientation": "landscape",
    "ui.controls.auto_hide_ms": 60000,
  }, "/switch/master.m3u8");
  try {
    await ready(page);
    assert.match(await page.evaluate(() => screen.orientation.type), /^portrait/);
    await page.getByRole("button", { name: "Play", exact: true }).tap({ timeout: 15000 });
    await page.waitForFunction(() => globalThis.fixture.playbackEvents.includes("playing"), undefined, { timeout: 15000 });

    const fullscreen = page.locator("lux-player [data-control=fullscreen]");
    await fullscreen.tap({ timeout: 15000 });
    await page.waitForFunction(() => document.fullscreenElement === globalThis.fixture.element &&
      screen.orientation.type.startsWith("landscape"), undefined, { timeout: 15000 });
    const playPause = page.locator('lux-player .root[data-controls="visible"] [data-control=play_pause]');
    await playPause.tap({ timeout: 15000 });
    await page.waitForFunction(() => globalThis.fixture.element.videoElement.paused, undefined, { timeout: 15000 });

    await fullscreen.tap({ timeout: 15000 });
    await page.waitForFunction(() => document.fullscreenElement === null &&
      screen.orientation.type.startsWith("portrait"), undefined, { timeout: 15000 });
    assert.deepEqual(await fixture(page, "[player.error, element.videoElement.error, ...globalThis.fixture.errors]"), [null, null]);
    assert.deepEqual(failures, []);
  } finally {
    await close();
  }
});
