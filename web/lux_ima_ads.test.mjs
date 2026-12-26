import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

import {
  IMA_ADS_CAPABILITIES, IMA_DEBUG_SDK_URL, IMA_SDK_URL, LuxImaAds, LuxImaError, loadImaSdk,
} from "./lux_ima_ads.mjs";

const here = dirname(fileURLToPath(import.meta.url));

const AdEventType = {
  CONTENT_PAUSE_REQUESTED: "contentPauseRequested",
  CONTENT_RESUME_REQUESTED: "contentResumeRequested",
  LOADED: "loaded",
  STARTED: "started",
  AD_PROGRESS: "adProgress",
  FIRST_QUARTILE: "firstQuartile",
  MIDPOINT: "midpoint",
  THIRD_QUARTILE: "thirdQuartile",
  COMPLETE: "complete",
  CLICK: "click",
  SKIPPABLE_STATE_CHANGED: "skippableStateChanged",
  SKIPPED: "skipped",
  ALL_ADS_COMPLETED: "allAdsCompleted",
  PAUSED: "paused",
  RESUMED: "resumed",
  VOLUME_CHANGED: "volumeChanged",
  VOLUME_MUTED: "volumeMuted",
  AD_BUFFERING: "adBuffering",
};

function createAd(overrides = {}) {
  return {
    getAdId: () => "ad-1",
    getCreativeId: () => "creative-1",
    getDuration: () => 30,
    getSkipTimeOffset: () => 5,
    isSkippable: () => true,
    getAdPodInfo: () => ({ getAdPosition: () => 2, getTotalAds: () => 3 }),
    ...overrides,
  };
}

function createApi({ cuePoints = [0, 120, -1], failManager = false } = {}) {
  const api = {
    settingsCalls: [],
    containers: [],
    loaders: [],
    requests: [],
    contexts: [],
    settings: {
      setPlayerType: (value) => api.settingsCalls.push(["type", value]),
      setPlayerVersion: (value) => api.settingsCalls.push(["version", value]),
      setLocale: (value) => api.settingsCalls.push(["locale", value]),
      setPpid: (value) => api.settingsCalls.push(["ppid", value]),
      setVpaidMode: (value) => api.settingsCalls.push(["vpaid", value]),
      setNumRedirects: (value) => api.settingsCalls.push(["redirects", value]),
      setDisableCustomPlaybackForIOS10Plus: (value) => api.settingsCalls.push(["ownElement", value]),
    },
    ImaSdkSettings: { VpaidMode: { DISABLED: 0, ENABLED: 1, INSECURE: 2 } },
    ViewMode: { NORMAL: "normal", FULLSCREEN: "fullscreen" },
    OmidVerificationVendor: { GOOGLE: 9, OTHER: 1 },
    OmidAccessMode: { LIMITED: "limited-mode", CREATIVE: "creative-mode", FULL: "full-mode" },
    AdEvent: { Type: AdEventType },
    AdErrorEvent: { Type: { AD_ERROR: "adError" } },
    AdsManagerLoadedEvent: { Type: { ADS_MANAGER_LOADED: "adsManagerLoaded" } },
    AdsRenderingSettings: class {},
    AdsRequest: class {
      setAdWillAutoPlay(value) { this.autoPlay = value; }
      setAdWillPlayMuted(value) { this.muted = value; }
      setContinuousPlayback(value) { this.continuous = value; }
    },
    AdDisplayContainer: class {
      constructor(container, video) {
        this.container = container;
        this.video = video;
        this.initialised = 0;
        this.destroyed = 0;
        api.containers.push(this);
      }
      initialize() { this.initialised += 1; }
      destroy() { this.destroyed += 1; }
    },
    AdsLoader: class {
      constructor(container) {
        this.container = container;
        this.listeners = [];
        this.completed = 0;
        this.destroyed = 0;
        api.loaders.push(this);
      }
      addEventListener(type, listener) { this.listeners.push({ type, listener }); }
      removeEventListener(type, listener) {
        this.listeners = this.listeners.filter((entry) => entry.type !== type || entry.listener !== listener);
      }
      requestAds(request, context) {
        api.requests.push(request);
        api.contexts.push(context);
      }
      contentComplete() { this.completed += 1; }
      destroy() { this.destroyed += 1; }
      emit(type, event) {
        for (const entry of [...this.listeners]) {
          if (entry.type === type) {
            entry.listener(event);
          }
        }
      }
      deliver() {
        const manager = new api.AdsManager(cuePoints);
        if (failManager) {
          this.emit("adsManagerLoaded", { getAdsManager: () => { throw new Error("no manager"); } });
          return null;
        }
        this.emit("adsManagerLoaded", {
          getAdsManager: (playback, settings) => {
            manager.playback = playback;
            manager.settings = settings;
            return manager;
          },
        });
        return manager;
      }
      fail(error) { this.emit("adError", { getError: () => error }); }
    },
    AdsManager: class {
      constructor(cues) {
        this.cues = cues;
        this.listeners = [];
        this.calls = [];
        this.volume = 1;
        this.skippable = false;
      }
      addEventListener(type, listener) { this.listeners.push({ type, listener }); }
      removeEventListener(type, listener) {
        this.listeners = this.listeners.filter((entry) => entry.type !== type || entry.listener !== listener);
      }
      getCuePoints() { return this.cues; }
      getVolume() { return this.volume; }
      getAdSkippableState() { return this.skippable; }
      init(...args) { this.calls.push(["init", ...args]); if (this.initError) { throw this.initError; } }
      start() { this.calls.push(["start"]); }
      pause() { this.calls.push(["pause"]); }
      resume() { this.calls.push(["resume"]); }
      skip() { this.calls.push(["skip"]); }
      focus() { this.calls.push(["focus"]); }
      setVolume(volume) { this.calls.push(["volume", volume]); }
      resize(...args) { this.calls.push(["resize", ...args]); }
      destroy() { this.calls.push(["destroy"]); }
      emit(type, event = {}) {
        for (const entry of [...this.listeners]) {
          if (entry.type === type) {
            entry.listener({ type, ...event });
          }
        }
      }
    },
  };
  return api;
}

function createAds(options = {}, apiOptions = {}) {
  const api = createApi(apiOptions);
  const video = { currentTime: 12, duration: 600, clientWidth: 640, clientHeight: 360 };
  const container = { clientWidth: 800, clientHeight: 450 };
  const ads = new LuxImaAds({ api, videoElement: video, adContainer: container, ...options });
  const events = [];
  for (const type of [
    "adsloaded", "adbreakstart", "adbreakend", "adstart", "adprogress", "adquartile", "adclick",
    "adskippablestatechange", "adskip", "adcomplete", "alladscompleted", "adpause", "adresume", "admute",
    "adunmute", "adbuffering", "aderror",
  ]) {
    ads.addEventListener(type, (event) => events.push(event.detail));
  }
  return { api, ads, video, container, events, loader: api.loaders[0] };
}

async function loadAds(setup = createAds(), description = { adTagUrl: "https://ads.example/vmap.xml" }) {
  const pending = setup.ads.requestAds(description);
  const manager = setup.loader.deliver();
  await pending;
  return { ...setup, manager };
}

test("reports the capabilities that keep Lux from sending beacons itself", () => {
  const { ads } = createAds();
  assert.equal(ads.capabilities, IMA_ADS_CAPABILITIES);
  assert.equal(ads.capabilities.firesOwnBeacons, true);
  assert.equal(ads.capabilities.rendersOwnUi, true);
  assert.equal(ads.capabilities.needsContentVideoElement, true);
  assert.equal(Object.isFrozen(IMA_ADS_CAPABILITIES), true);
});

test("applies the locale, identifier and player type before creating the loader", () => {
  const { api, container, video } = createAds({ locale: "es", ppid: "viewer-7", playerVersion: "0.1.0" });
  assert.deepEqual(api.settingsCalls,
    [["type", "lux"], ["version", "0.1.0"], ["locale", "es"], ["ppid", "viewer-7"], ["ownElement", true]]);
  assert.equal(api.containers[0].container, container);
  assert.equal(api.containers[0].video, video);
  assert.equal(api.loaders[0].container, api.containers[0]);
  const plain = createAds();
  assert.deepEqual(plain.api.settingsCalls, [["type", "lux"], ["ownElement", true]]);
});

test("applies the VPAID mode, the redirect limit and opted-in custom playback", () => {
  for (const [vpaidMode, expected] of [["disabled", 0], ["enabled", 1], ["insecure", 2]]) {
    const { api } = createAds({ vpaidMode, maxRedirects: 7, customPlayback: true });
    assert.deepEqual(api.settingsCalls,
      [["type", "lux"], ["vpaid", expected], ["redirects", 7], ["ownElement", false]]);
  }
  const unknown = createAds({ vpaidMode: "sometimes", maxRedirects: 2.5 });
  assert.deepEqual(unknown.api.settingsCalls, [["type", "lux"], ["ownElement", true]]);
});

test("puts back the page-wide SDK values it replaced, and leaves values it never replaced", () => {
  const api = createApi();
  const page = { Ppid: null, VpaidMode: 0, NumRedirects: 2 };
  for (const name of Object.keys(page)) {
    api.settings[`get${name}`] = () => page[name];
    api.settings[`set${name}`] = (value) => {
      page[name] = value;
    };
  }
  const build = (options) => {
    new LuxImaAds({ api, adContainer: {}, contentPlayback: {}, ...options }).destroy();
    return { ...page };
  };
  assert.deepEqual(build({}), { Ppid: null, VpaidMode: 0, NumRedirects: 2 });
  assert.deepEqual(build({ ppid: "viewer-7", vpaidMode: "insecure", maxRedirects: 9 }),
    { Ppid: "viewer-7", VpaidMode: 2, NumRedirects: 9 });
  assert.deepEqual(build({ ppid: "viewer-8", vpaidMode: "enabled", maxRedirects: 3 }),
    { Ppid: "viewer-8", VpaidMode: 1, NumRedirects: 3 });
  assert.deepEqual(build({}), { Ppid: "", VpaidMode: 0, NumRedirects: 2 });
});

test("refuses to build without the SDK, a container or a playhead", () => {
  const api = createApi();
  assert.throws(() => new LuxImaAds({ api: {}, adContainer: {} }), (error) => error.stage === "create");
  assert.throws(() => new LuxImaAds({ api, videoElement: {} }), /ad container/);
  assert.throws(() => new LuxImaAds({ api, adContainer: {} }), /playhead/);
});

test("initialises the display container once, on request", () => {
  const { ads, api } = createAds();
  ads.initialize();
  ads.initialize();
  assert.equal(api.containers[0].initialised, 1);
});

test("requests ads with the slot size, tag and request options", async () => {
  const setup = createAds();
  const pending = setup.ads.requestAds({
    adTagUrl: "https://ads.example/vmap.xml",
    adWillAutoPlay: true,
    adWillPlayMuted: false,
    continuousPlayback: true,
    vastLoadTimeoutMs: 8000,
  });
  const [request] = setup.api.requests;
  assert.equal(request.adTagUrl, "https://ads.example/vmap.xml");
  assert.equal(request.linearAdSlotWidth, 800);
  assert.equal(request.linearAdSlotHeight, 450);
  assert.equal(request.nonLinearAdSlotWidth, 800);
  assert.equal(request.nonLinearAdSlotHeight, 450);
  assert.equal(request.autoPlay, true);
  assert.equal(request.muted, false);
  assert.equal(request.continuous, true);
  assert.equal(request.vastLoadTimeout, 8000);
  setup.loader.deliver();
  assert.deepEqual(await pending, { cuePoints: [-1, 0, 120] });
});

test("sends the Open Measurement access mode as rules keyed by the OTHER vendor", async () => {
  for (const [mode, expected] of [["limited", "limited-mode"], ["creative", "full-mode"], ["full", "full-mode"]]) {
    const setup = createAds();
    const pending = setup.ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml", omidAccessMode: mode });
    assert.deepEqual(setup.api.requests[0].omidAccessModeRules, { 1: expected });
    setup.loader.deliver();
    await pending;
  }
});

test("leaves the access mode rules unset when none is requested or the SDK lacks the enums", async () => {
  const plain = createAds();
  const pendingPlain = plain.ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml" });
  assert.equal(plain.api.requests[0].omidAccessModeRules, undefined);
  plain.loader.deliver();
  await pendingPlain;
  const unknown = createAds();
  const pendingUnknown = unknown.ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml", omidAccessMode: "domain" });
  assert.equal(unknown.api.requests[0].omidAccessModeRules, undefined);
  unknown.loader.deliver();
  await pendingUnknown;
  const bare = createAds();
  delete bare.api.OmidAccessMode;
  const pendingBare = bare.ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml", omidAccessMode: "full" });
  assert.equal(bare.api.requests[0].omidAccessModeRules, undefined);
  bare.loader.deliver();
  await pendingBare;
});

test("fit resizes the manager to the container once per size and view mode", async () => {
  const setup = await loadAds();
  assert.equal(setup.ads.fit(), false);
  setup.ads.start();
  assert.equal(setup.ads.fit(), false);
  setup.container.clientWidth = 1280;
  setup.container.clientHeight = 620;
  assert.equal(setup.ads.fit(), true);
  assert.equal(setup.ads.fit(), false);
  assert.equal(setup.ads.fit({ fullscreen: true }), true);
  assert.deepEqual(setup.manager.calls.filter(([name]) => name === "resize"), [
    ["resize", 1280, 620, "normal"],
    ["resize", 1280, 620, "fullscreen"],
  ]);
  setup.container.clientWidth = 0;
  assert.equal(setup.ads.fit(), false);
});

test("fit does nothing without a manager and after an explicit resize to the same size", async () => {
  const bare = createAds();
  assert.equal(bare.ads.fit(), false);
  const setup = await loadAds();
  setup.ads.start();
  setup.ads.resize(400, 300);
  setup.container.clientWidth = 400;
  setup.container.clientHeight = 300;
  assert.equal(setup.ads.fit(), false);
  assert.deepEqual(setup.manager.calls.filter(([name]) => name === "resize"), [["resize", 400, 300, "normal"]]);
});

test("uses explicit slot sizes and accepts an inline ads response", async () => {
  const setup = createAds();
  const pending = setup.ads.requestAds({ adsResponse: "<VAST/>", width: 300, height: 250, nonLinearHeight: 90 });
  const [request] = setup.api.requests;
  assert.equal(request.adsResponse, "<VAST/>");
  assert.equal(request.adTagUrl, undefined);
  assert.equal(request.linearAdSlotWidth, 300);
  assert.equal(request.nonLinearAdSlotHeight, 90);
  setup.loader.deliver();
  await pending;
});

test("rejects a request with neither a tag nor a response, and issues no SDK call", async () => {
  const { ads, api } = createAds();
  await assert.rejects(ads.requestAds({}), (error) => error instanceof LuxImaError && error.stage === "request");
  assert.equal(api.requests.length, 0);
});

test("passes IMA a live content playhead and the rendering settings", async () => {
  const setup = await loadAds(createAds({ renderingSettings: { loadVideoTimeout: 9000 } }));
  assert.equal(setup.manager.playback.currentTime, 12);
  assert.equal(setup.manager.playback.duration, 600);
  setup.video.currentTime = 40;
  assert.equal(setup.manager.playback.currentTime, 40);
  assert.equal(setup.manager.settings.loadVideoTimeout, 9000);
  const custom = { currentTime: 3, duration: 90 };
  const other = await loadAds(createAds({ contentPlayback: custom }));
  assert.equal(other.manager.playback.duration, 90);
  custom.currentTime = 4;
  assert.equal(other.manager.playback.currentTime, 4);
});

test("exposes cue points and turns them into seek-bar markers", async () => {
  const setup = await loadAds();
  assert.deepEqual(setup.ads.cuePoints, [-1, 0, 120]);
  assert.deepEqual(setup.ads.cueMarkers, [0, 120, 600]);
  assert.deepEqual(setup.events[0], { type: "adsloaded", cuePoints: [-1, 0, 120] });
  setup.video.duration = Number.NaN;
  assert.deepEqual(setup.ads.cueMarkers, [0, 120]);
});

test("starts the manager with the requested slot and reports a start failure as aderror", async () => {
  const setup = await loadAds();
  assert.equal(setup.ads.start(), true);
  assert.deepEqual(setup.manager.calls, [["init", 800, 450, "normal"], ["start"]]);
  const failing = await loadAds();
  failing.manager.initError = new Error("bad VAST");
  assert.equal(failing.ads.start({ width: 10, height: 20, viewMode: "fullscreen" }), false);
  assert.deepEqual(failing.manager.calls[0], ["init", 10, 20, "fullscreen"]);
  assert.deepEqual(failing.events.at(-1), { type: "aderror", providerCode: "", message: "bad VAST" });
  assert.throws(() => createAds().ads.start(), (error) => error.stage === "playback");
});

test("maps the pause and resume requests to break events with a stable break id", async () => {
  const { manager, events, ads } = await loadAds();
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  assert.equal(ads.adBreakActive, true);
  manager.emit(AdEventType.CONTENT_RESUME_REQUESTED);
  manager.emit(AdEventType.CONTENT_RESUME_REQUESTED);
  assert.equal(ads.adBreakActive, false);
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  const breaks = events.filter((event) => event.type.startsWith("adbreak"));
  assert.deepEqual(breaks, [
    { type: "adbreakstart", breakId: "ima-break-1" },
    { type: "adbreakend", breakId: "ima-break-1" },
    { type: "adbreakstart", breakId: "ima-break-2" },
  ]);
});

test("focus moves into the SDK UI only while a break is active", async () => {
  const { manager, ads } = await loadAds();
  const requests = () => manager.calls.filter(([name]) => name === "focus").length;
  assert.equal(ads.focus(), false);
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  assert.equal(ads.focus(), true);
  assert.equal(requests(), 1);
  manager.emit(AdEventType.CONTENT_RESUME_REQUESTED);
  assert.equal(ads.focus(), false);
  assert.equal(requests(), 1);
  assert.equal(createAds().ads.focus(), false);
});

test("the ad frame takes focus first and the SDK is asked again while the frame keeps it", async (context) => {
  context.mock.timers.enable({ apis: ["setTimeout"] });
  const steps = [];
  const root = { activeElement: null };
  const frame = {
    getRootNode: () => root,
    focus: (options) => {
      steps.push(["frame", options]);
      root.activeElement = frame;
    },
  };
  const { manager, ads, container } = await loadAds();
  container.querySelector = (selector) => (selector === "iframe" ? frame : null);
  manager.focus = () => steps.push(["sdk"]);
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  assert.equal(ads.focus(), true);
  assert.deepEqual(steps, [["frame", { preventScroll: true }], ["sdk"]]);
  context.mock.timers.tick(50);
  assert.equal(steps.length, 3);
  context.mock.timers.tick(200);
  assert.equal(steps.length, 4);

  ads.focus();
  root.activeElement = null;
  context.mock.timers.tick(250);
  assert.equal(steps.length, 6);

  ads.focus();
  manager.emit(AdEventType.CONTENT_RESUME_REQUESTED);
  context.mock.timers.tick(250);
  assert.equal(steps.length, 8);
});

test("maps an ad's lifecycle with pod metadata, quartiles and progress", async () => {
  const { manager, events } = await loadAds();
  const ad = createAd();
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  manager.emit(AdEventType.LOADED, { getAd: () => ad });
  manager.emit(AdEventType.STARTED, { getAd: () => ad });
  manager.emit(AdEventType.AD_PROGRESS, { getAdData: () => ({ currentTime: 7.5, duration: 30 }) });
  manager.emit(AdEventType.FIRST_QUARTILE);
  manager.emit(AdEventType.MIDPOINT);
  manager.emit(AdEventType.THIRD_QUARTILE);
  manager.emit(AdEventType.COMPLETE, { getAd: () => ad });
  manager.emit(AdEventType.ALL_ADS_COMPLETED);
  const [, start, progress, first, mid, third, complete, all] = events.slice(1);
  const common = {
    breakId: "ima-break-1", adId: "ad-1", creativeId: "creative-1", podPosition: 1, podSize: 3,
    skippable: true, duration: 30, skipOffset: 5,
  };
  assert.deepEqual(start, { type: "adstart", ...common });
  assert.deepEqual(progress, { type: "adprogress", ...common, currentTime: 7.5 });
  assert.deepEqual([first.quartile, mid.quartile, third.quartile], [1, 2, 3]);
  assert.equal(first.type, "adquartile");
  assert.equal(complete.type, "adcomplete");
  assert.equal(all.type, "alladscompleted");
});

test("reports unknown durations and offsets as NaN and a missing pod as position zero of one", async () => {
  const { manager, events } = await loadAds();
  const ad = createAd({
    getDuration: () => -1, getSkipTimeOffset: () => -1, isSkippable: () => false, getAdPodInfo: () => undefined,
  });
  manager.emit(AdEventType.STARTED, { getAd: () => ad });
  const start = events.at(-1);
  assert.equal(Number.isNaN(start.duration), true);
  assert.equal(Number.isNaN(start.skipOffset), true);
  assert.equal(start.podPosition, 0);
  assert.equal(start.podSize, 1);
  assert.equal(start.skippable, false);
});

test("maps skip state, skip, click, pause, resume and buffering", async () => {
  const { manager, events } = await loadAds();
  const ad = createAd();
  manager.emit(AdEventType.STARTED, { getAd: () => ad });
  manager.skippable = true;
  manager.emit(AdEventType.SKIPPABLE_STATE_CHANGED);
  manager.emit(AdEventType.CLICK, { getAdData: () => ({ clickThroughUrl: "https://brand.example/" }) });
  manager.emit(AdEventType.PAUSED);
  manager.emit(AdEventType.RESUMED);
  manager.emit(AdEventType.AD_BUFFERING);
  manager.emit(AdEventType.SKIPPED);
  const types = events.slice(2).map((event) => event.type);
  assert.deepEqual(types, [
    "adskippablestatechange", "adclick", "adpause", "adresume", "adbuffering", "adskip",
  ]);
  assert.equal(events[2].skippable, true);
  assert.equal(events[3].clickThroughUrl, "https://brand.example/");
});

test("reports mute and unmute from IMA's volume events", async () => {
  const { manager, events } = await loadAds();
  manager.emit(AdEventType.VOLUME_CHANGED);
  manager.volume = 0;
  manager.emit(AdEventType.VOLUME_MUTED);
  manager.emit(AdEventType.VOLUME_CHANGED);
  manager.volume = 0.6;
  manager.emit(AdEventType.VOLUME_CHANGED);
  manager.emit(AdEventType.VOLUME_CHANGED);
  assert.deepEqual(events.slice(1).map((event) => event.type), ["admute", "adunmute"]);
});

test("forwards playback controls and content completion to IMA", async () => {
  const { ads, manager, loader } = await loadAds();
  ads.pause();
  ads.resume();
  ads.skip();
  ads.setVolume(0.3);
  ads.resize(1280, 720);
  ads.resize(640, 360, "fullscreen");
  ads.contentComplete();
  assert.deepEqual(manager.calls, [
    ["pause"], ["resume"], ["skip"], ["volume", 0.3], ["resize", 1280, 720, "normal"],
    ["resize", 640, 360, "fullscreen"],
  ]);
  assert.equal(loader.completed, 1);
});

test("a failed ad request rejects with the provider's code and emits one aderror", async () => {
  const { ads, loader, events } = createAds();
  const pending = ads.requestAds({ adTagUrl: "https://ads.example/broken" });
  loader.fail({ getVastErrorCode: () => 303, getErrorCode: () => 1009, getMessage: () => "No ads" });
  await assert.rejects(pending, (error) => error.stage === "request" && error.providerCode === "303");
  assert.deepEqual(events, [{ type: "aderror", providerCode: "303", message: "No ads" }]);
  const second = createAds();
  const again = second.ads.requestAds({ adTagUrl: "https://ads.example/broken" });
  second.loader.fail({ getErrorCode: () => 1005, getMessage: () => "" });
  await assert.rejects(again, (error) => error.providerCode === "1005");
});

test("an error during a break ends the break so content resumes", async () => {
  const { manager, events, ads } = await loadAds();
  manager.emit(AdEventType.CONTENT_PAUSE_REQUESTED);
  manager.emit("adError", { getError: () => ({ getErrorCode: () => 400, getMessage: () => "Playback failed" }) });
  manager.emit(AdEventType.CONTENT_RESUME_REQUESTED);
  assert.equal(ads.adBreakActive, false);
  assert.deepEqual(events.slice(1).map((event) => event.type), ["adbreakstart", "aderror", "adbreakend"]);
});

test("a manager that cannot be created rejects the request and reports aderror", async () => {
  const { ads, events, loader } = createAds({}, { failManager: true });
  const pending = ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml" });
  loader.deliver();
  await assert.rejects(pending, /no manager/);
  assert.deepEqual(events, [{ type: "aderror", providerCode: "", message: "no manager" }]);
});

test("a newer request replaces the previous manager and rejects the older request", async () => {
  const setup = await loadAds();
  const first = setup.manager;
  const older = setup.ads.requestAds({ adTagUrl: "https://ads.example/first" });
  const newer = setup.ads.requestAds({ adTagUrl: "https://ads.example/second" });
  await assert.rejects(older, /newer ad request/);
  assert.equal(first.calls.at(-1)[0], "destroy");
  assert.equal(first.listeners.length, 0);
  setup.loader.deliver();
  await newer;
});

test("destroy removes every listener and releases every SDK object once", async () => {
  const setup = await loadAds();
  const pending = setup.ads.requestAds({ adTagUrl: "https://ads.example/pending" });
  setup.ads.destroy();
  setup.ads.destroy();
  await assert.rejects(pending, /destroyed/);
  assert.equal(setup.manager.listeners.length, 0);
  assert.equal(setup.manager.calls.filter(([name]) => name === "destroy").length, 1);
  assert.equal(setup.loader.listeners.length, 0);
  assert.equal(setup.loader.destroyed, 1);
  assert.equal(setup.api.containers[0].destroyed, 1);
  assert.deepEqual(setup.ads.cuePoints, []);
  assert.equal(setup.ads.adBreakActive, false);
  await assert.rejects(setup.ads.requestAds({ adTagUrl: "https://ads.example/late" }), /destroyed/);
  assert.throws(() => setup.ads.initialize(), /destroyed/);
  setup.ads.contentComplete();
  setup.ads.pause();
});

test("creating and destroying many providers leaves no listeners or containers behind", async () => {
  const api = createApi();
  for (let index = 0; index < 50; index += 1) {
    const ads = new LuxImaAds({ api, videoElement: {}, adContainer: {} });
    const pending = ads.requestAds({ adTagUrl: "https://ads.example/vmap.xml" });
    api.loaders[index].deliver();
    await pending;
    ads.destroy();
  }
  assert.equal(api.loaders.every((loader) => loader.listeners.length === 0 && loader.destroyed === 1), true);
  assert.equal(api.containers.every((container) => container.destroyed === 1), true);
});

function fakeDocument() {
  const scripts = [];
  return {
    scripts,
    head: { append: (script) => scripts.push(script) },
    createElement: () => ({ remove() { this.removed = true; } }),
  };
}

const slotProvider = (api, sdkSlot, options = {}) => new LuxImaAds({
  api, videoElement: {}, adContainer: {}, sdkSlot, ...options,
});

const answer = (context, manager) => ({
  getUserRequestContext: () => context,
  getAdsManager: manager,
});

test("providers that share an SDK slot build one display container and one loader", async () => {
  const api = createApi();
  const sdkSlot = {};
  for (let load = 0; load < 3; load += 1) {
    const ads = slotProvider(api, sdkSlot);
    ads.initialize();
    const pending = ads.requestAds({ adTagUrl: "https://ads.example/vast" });
    api.loaders[0].deliver();
    await pending;
    ads.destroy();
    assert.equal(api.loaders[0].completed, load + 1);
    assert.equal(api.loaders[0].listeners.length, 0);
  }
  assert.equal(api.loaders.length, 1);
  assert.equal(api.containers.length, 1);
  assert.equal(api.containers[0].initialised, 3);
  assert.equal(api.loaders[0].destroyed, 0);
  assert.equal(api.containers[0].destroyed, 0);
  sdkSlot.release();
  sdkSlot.release();
  assert.equal(api.loaders[0].destroyed, 1);
  assert.equal(api.containers[0].destroyed, 1);
});

test("a failed loader reset releases the shared SDK objects", () => {
  const api = createApi();
  const sdkSlot = {};
  const first = slotProvider(api, sdkSlot);
  api.loaders[0].contentComplete = () => { throw new Error("reset failed"); };
  first.destroy();
  assert.equal(first.adsLoader, null);
  assert.equal(api.loaders[0].destroyed, 1);
  assert.equal(api.containers[0].destroyed, 1);
  const second = slotProvider(api, sdkSlot);
  assert.equal(second.adsLoader, api.loaders[1]);
  second.destroy();
  sdkSlot.release();
});

test("a late answer to an earlier provider's request never reaches the next provider", async () => {
  const api = createApi();
  const sdkSlot = {};
  const first = slotProvider(api, sdkSlot);
  const abandoned = first.requestAds({ adTagUrl: "https://ads.example/first" });
  first.destroy();
  await assert.rejects(abandoned, /destroyed/);
  const second = slotProvider(api, sdkSlot);
  const errors = [];
  second.addEventListener("aderror", (event) => errors.push(event.detail.message));
  const pending = second.requestAds({ adTagUrl: "https://ads.example/second" });
  const [stale, current] = api.contexts;
  assert.notEqual(stale, current);
  let staleManagers = 0;
  api.loaders[0].emit("adsManagerLoaded", answer(stale, () => {
    staleManagers += 1;
  }));
  api.loaders[0].emit("adError", { getUserRequestContext: () => stale, getError: () => ({ getMessage: () => "late" }) });
  assert.equal(staleManagers, 0);
  assert.deepEqual(errors, []);
  assert.equal(second.adsManager, null);
  const manager = new api.AdsManager([0]);
  api.loaders[0].emit("adsManagerLoaded", answer(current, () => manager));
  assert.deepEqual(await pending, { cuePoints: [0] });
  assert.equal(second.adsManager, manager);
});

test("an error that carries no request context reaches the current provider", async () => {
  const api = createApi();
  const ads = slotProvider(api, {});
  const pending = ads.requestAds({ adTagUrl: "https://ads.example/vast" });
  api.loaders[0].emit("adError", { getUserRequestContext: () => null, getError: () => ({ getMessage: () => "broken" }) });
  await assert.rejects(pending, /broken/);
});

test("changed SDK settings or another SDK replace the shared loader", () => {
  const api = createApi();
  const sdkSlot = {};
  slotProvider(api, sdkSlot, { locale: "es" }).destroy();
  slotProvider(api, sdkSlot, { locale: "fr" }).destroy();
  assert.equal(api.loaders.length, 2);
  assert.equal(api.loaders[0].destroyed, 1);
  assert.equal(api.containers[0].destroyed, 1);
  assert.equal(api.loaders[1].destroyed, 0);
  const other = createApi();
  slotProvider(other, sdkSlot, { locale: "fr" }).destroy();
  assert.equal(api.loaders[1].destroyed, 1);
  assert.equal(other.loaders.length, 1);
  assert.equal(other.loaders[0].destroyed, 0);
});

test("loads the SDK once from Google's URL and resolves google.ima", async () => {
  const doc = fakeDocument();
  const scope = { setTimeout, clearTimeout };
  const first = loadImaSdk({ document: doc, scope });
  const second = loadImaSdk({ document: doc, scope });
  assert.equal(first, second);
  assert.equal(doc.scripts.length, 1);
  assert.equal(doc.scripts[0].src, IMA_SDK_URL);
  assert.equal(doc.scripts[0].async, true);
  const ima = createApi();
  scope.google = { ima };
  doc.scripts[0].onload();
  assert.equal(await first, ima);
  assert.equal(await loadImaSdk({ document: doc, scope }), ima);
  assert.equal(doc.scripts.length, 1);
});

test("the debug flag loads the debug build and keeps it separate from the normal one", async () => {
  const doc = fakeDocument();
  const scope = { setTimeout, clearTimeout };
  const debug = loadImaSdk({ document: doc, scope, debug: true });
  const plain = loadImaSdk({ document: doc, scope });
  assert.notEqual(debug, plain);
  assert.deepEqual(doc.scripts.map((script) => script.src), [IMA_DEBUG_SDK_URL, IMA_SDK_URL]);
  const ima = createApi();
  scope.google = { ima };
  doc.scripts[0].onload();
  doc.scripts[1].onload();
  assert.equal(await debug, ima);
  assert.equal(await plain, ima);
  const custom = fakeDocument();
  const customScope = { setTimeout, clearTimeout };
  const mirrored = loadImaSdk({ document: custom, scope: customScope, url: "https://mirror.example/ima3.js" });
  assert.equal(custom.scripts[0].src, "https://mirror.example/ima3.js");
  customScope.google = { ima };
  custom.scripts[0].onload();
  assert.equal(await mirrored, ima);
});

test("a blocked SDK becomes a load error and a later call retries", async () => {
  const doc = fakeDocument();
  const scope = { setTimeout, clearTimeout };
  const failed = loadImaSdk({ document: doc, scope });
  doc.scripts[0].onerror();
  await assert.rejects(failed, (error) => error instanceof LuxImaError && error.stage === "load");
  assert.equal(doc.scripts[0].removed, true);
  await assert.rejects(loadImaSdk({ document: doc, scope, timeoutMs: 1 }), /did not load/);
  assert.equal(doc.scripts.length, 2);
});

test("an SDK that never loads times out and one that loads without google.ima is an error", async () => {
  await assert.rejects(
    loadImaSdk({ document: fakeDocument(), scope: { setTimeout, clearTimeout }, timeoutMs: 5 }),
    /did not load within 5 ms/,
  );
  const doc = fakeDocument();
  const empty = loadImaSdk({ document: doc, scope: { setTimeout, clearTimeout } });
  doc.scripts[0].onload();
  await assert.rejects(empty, /without google\.ima/);
  await assert.rejects(loadImaSdk({ document: null, scope: { setTimeout, clearTimeout } }), /No document/);
});

test("importing lux or its UI neither includes nor loads the IMA ads provider", () => {
  const visited = new Set();
  const pending = ["lux.mjs", "lux_player_element.mjs"];
  while (pending.length) {
    const file = pending.pop();
    if (visited.has(file)) {
      continue;
    }
    visited.add(file);
    const source = readFileSync(join(here, file), "utf8");
    assert.doesNotMatch(source, /imasdk\.googleapis\.com|lux_ima_ads|ima_sdk_loader|google\.ima/, file);
    for (const match of source.matchAll(/(?:from|import\()\s*["']\.\/([^"']+\.mjs)["']/g)) {
      pending.push(match[1]);
    }
  }
  assert.ok(visited.size > 2);
  assert.ok(!visited.has("lux_ima_ads.mjs"));
});
