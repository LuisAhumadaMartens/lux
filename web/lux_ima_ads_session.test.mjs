import assert from "node:assert/strict";
import { test } from "node:test";

import { attachImaAds } from "./lux_ima_ads.mjs";
import { createImaAdsSession, IMA_SKIP_CODES } from "./lux_ima_ads_session.mjs";
import { committedOutputFor, observeOutputCommit, reportOutputCommit } from "./output_commit.mjs";

class FakeAds extends EventTarget {
  constructor(options) {
    super();
    this.options = options;
    this.calls = [];
    this.cuePoints = [0, 30];
    this.cueMarkers = [0, 30];
    FakeAds.instances.push(this);
  }

  initialize() {
    this.calls.push("initialize");
  }

  requestAds(description) {
    this.calls.push("request");
    this.description = description;
    const mode = FakeAds.requestMode;
    if (mode === "reject") {
      this.emit("aderror", { providerCode: "1009", message: "no fill" });
      return Promise.reject(Object.assign(new Error("no fill"), { providerCode: "1009" }));
    }
    if (mode === "hold") {
      return new Promise((resolve) => {
        this.resolveRequest = () => {
          this.emit("adsloaded", { cuePoints: [0] });
          resolve({ cuePoints: [0] });
        };
      });
    }
    this.emit("adsloaded", { cuePoints: this.cuePoints });
    return Promise.resolve({ cuePoints: this.cuePoints });
  }

  start() {
    this.calls.push("start");
    return true;
  }

  fit(options) {
    this.fits = [...(this.fits ?? []), options];
    return FakeAds.fitResult;
  }

  destroy() {
    this.calls.push("destroy");
  }

  emit(type, detail = {}) {
    this.dispatchEvent(new CustomEvent(type, { detail: { type, ...detail } }));
  }
}
FakeAds.instances = [];
FakeAds.requestMode = "resolve";
FakeAds.fitResult = true;

function createHarness({
  settings = {}, autoplay = false, muted = false, committed = null, loadOutcome = "resolve", requestMode = "resolve",
  scope = { navigator: {} }, layoutProbe, probeResults = [], observers = [],
} = {}) {
  FakeAds.instances = [];
  FakeAds.requestMode = requestMode;
  FakeAds.fitResult = true;
  const calls = { load: [], bridges: [], destroyedBridges: 0, probes: [] };
  let release = null;
  const deps = {
    loadImaSdk: (options) => {
      calls.load.push(options);
      if (loadOutcome === "reject") {
        return Promise.reject(Object.assign(new Error("blocked"), { providerCode: "" }));
      }
      if (loadOutcome === "hold") {
        return new Promise((resolve) => {
          release = () => resolve({ sdk: true });
        });
      }
      return Promise.resolve({ sdk: true });
    },
    LuxImaAds: FakeAds,
    probeAdLayering: (options) => {
      calls.probes.push(options);
      return probeResults.shift() ?? { clear: true, obstructions: [], samples: 4, rect: { x: 0, y: 0, width: 1, height: 1 } };
    },
    bridgeImaAds: (options) => {
      calls.bridges.push(options);
      return { destroy: () => { calls.destroyedBridges += 1; } };
    },
  };
  const target = new EventTarget();
  const player = Object.assign(target, {
    committedOutput: committed,
    autoplay,
    muted,
    paused: true,
    getSetting: (key) => settings[key],
  });
  const attributes = new Set();
  const adContainer = {
    toggleAttribute: (name, force) => (force ? attributes.add(name) : attributes.delete(name)),
    active: () => attributes.has("data-active"),
  };
  const gestureTarget = new EventTarget();
  const element = Object.assign(new EventTarget(), { player, videoElement: { video: true }, adContainer, cueMarkers: [] });
  element.fire = (type, detail) => element.dispatchEvent(new CustomEvent(type, { detail }));
  const session = createImaAdsSession(deps, {
    element,
    adTagUrl: "https://ads.example/vast",
    gestureTarget,
    scope,
    layoutProbe,
    ResizeObserver: class {
      constructor(callback) {
        this.callback = callback;
        this.observed = [];
        this.disconnected = 0;
        observers.push(this);
      }

      observe(target) { this.observed.push(target); }

      disconnect() { this.disconnected += 1; }
    },
  });
  const events = [];
  for (const type of ["aderror", "statechange", "adsloaded", "omidaccess", "adlayoutviolation"]) {
    session.addEventListener(type, (event) => events.push([type, event.detail]));
  }
  return {
    session, player, element, calls, events, gestureTarget, adContainer, observers,
    commit: (path) => {
      player.committedOutput = path;
      player.dispatchEvent(new CustomEvent("outputcommitted", { detail: { type: "outputcommitted", path } }));
    },
    play: () => {
      player.paused = false;
      player.dispatchEvent(new Event("play"));
    },
    release: () => release(),
    tap: () => gestureTarget.dispatchEvent(new Event("pointerup")),
    errors: () => events.filter(([type]) => type === "aderror").map(([, detail]) => detail),
    states: () => events.filter(([type]) => type === "statechange").map(([, detail]) => detail.state),
  };
}

const emitted = (harness, type) => harness.events.filter(([name]) => name === type).map(([, detail]) => detail);

const settle = () => new Promise((resolve) => setImmediate(resolve));

test("nothing loads until the MSE output commits", async () => {
  const harness = createHarness();
  await settle();
  assert.equal(harness.session.state, "waiting");
  assert.equal(harness.calls.load.length, 0);
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 1);
  assert.equal(harness.session.state, "ready");
});

test("an output that committed before attaching loads at once", async () => {
  const harness = createHarness({ committed: "mse" });
  await settle();
  assert.equal(harness.calls.load.length, 1);
  assert.equal(harness.session.state, "ready");
});

test("disabled ads load no SDK, report no aderror and leave content alone", async () => {
  const paths = [
    (harness) => harness.commit("mse"),
    (harness) => harness.commit("webcodecs"),
    (harness) => harness.player.dispatchEvent(new Event("loadedmetadata")),
    (harness) => harness.play(),
  ];
  for (const reach of paths) {
    const harness = createHarness({ settings: { "ads.enabled": false } });
    assert.equal(harness.session.state, "waiting");
    reach(harness);
    harness.tap();
    harness.play();
    await settle();
    assert.equal(harness.session.state, "skipped");
    assert.equal(harness.calls.load.length, 0);
    assert.equal(FakeAds.instances.length, 0);
    assert.deepEqual(harness.errors(), []);
    assert.equal(harness.adContainer.active(), false);
  }
});

test("disabled ads load no SDK for an output that committed before attaching", async () => {
  const harness = createHarness({ settings: { "ads.enabled": false }, committed: "mse", autoplay: true });
  await settle();
  assert.equal(harness.session.state, "skipped");
  assert.equal(harness.calls.load.length, 0);
  assert.deepEqual(harness.errors(), []);
});

test("ads.enabled takes effect on the next load in both directions", async () => {
  const settings = { "ads.enabled": false };
  const harness = createHarness({ settings });
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 0);
  settings["ads.enabled"] = true;
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 0);
  harness.player.committedOutput = null;
  harness.player.dispatchEvent(new Event("emptied"));
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 1);
  assert.equal(harness.session.state, "ready");
  settings["ads.enabled"] = false;
  harness.player.committedOutput = null;
  harness.player.dispatchEvent(new Event("emptied"));
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 1);
  assert.equal(FakeAds.instances[0].calls.at(-1), "destroy");
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors(), []);
});

test("every load shares one SDK slot, which only destroy releases", async () => {
  for (const requestMode of ["resolve", "reject"]) {
    const harness = createHarness({ requestMode });
    harness.commit("mse");
    await settle();
    let releases = 0;
    FakeAds.instances[0].options.sdkSlot.release = () => {
      releases += 1;
    };
    harness.player.committedOutput = null;
    harness.player.dispatchEvent(new Event("emptied"));
    harness.commit("mse");
    await settle();
    assert.equal(FakeAds.instances.length, 2);
    assert.equal(FakeAds.instances[0].options.sdkSlot, FakeAds.instances[1].options.sdkSlot);
    assert.equal(releases, 0);
    harness.session.destroy();
    harness.session.destroy();
    assert.equal(releases, 1);
  }
});

test("a WebCodecs commitment skips the SDK, reports one aderror and leaves content alone", async () => {
  const harness = createHarness();
  harness.commit("webcodecs");
  harness.commit("webcodecs");
  await settle();
  assert.equal(harness.calls.load.length, 0);
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors().map((error) => error.providerCode), [IMA_SKIP_CODES.webcodecs]);
});

test("content that never commits to MSE is skipped once metadata loads", async () => {
  const harness = createHarness();
  harness.player.dispatchEvent(new Event("loadedmetadata"));
  harness.player.dispatchEvent(new Event("playing"));
  await settle();
  assert.equal(harness.calls.load.length, 0);
  assert.equal(harness.errors().length, 1);
  assert.equal(harness.session.state, "skipped");
});

test("metadata after an MSE commitment does not skip", async () => {
  const harness = createHarness();
  harness.commit("mse");
  harness.player.dispatchEvent(new Event("loadedmetadata"));
  await settle();
  assert.equal(harness.session.state, "ready");
  assert.equal(harness.errors().length, 0);
});

test("settings reach the SDK loader and the provider", async () => {
  const harness = createHarness({
    settings: {
      "ads.ima.locale": "es", "ads.ima.ppid": "ppid-1", "ads.ima.debug.enabled": true, "ads.ima.sdk_load_timeout_ms": 8000,
    },
  });
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load[0].debug, true);
  assert.equal(harness.calls.load[0].timeoutMs, 8000);
  const [ads] = FakeAds.instances;
  assert.equal(ads.options.locale, "es");
  assert.equal(ads.options.ppid, "ppid-1");
  assert.equal(ads.options.contentPlayback, harness.player);
  assert.deepEqual(ads.options.videoElement, { video: true });
});

test("unset IMA settings give the browser language and the documented defaults", async () => {
  const harness = createHarness({ scope: { navigator: { language: "es-ES" } } });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  assert.equal(ads.options.locale, "es-ES");
  assert.equal(ads.options.ppid, "");
  assert.equal(ads.options.vpaidMode, undefined);
  assert.equal(ads.options.maxRedirects, undefined);
  assert.equal(ads.options.customPlayback, false);
});

test("the VPAID, redirect and custom playback settings reach the provider inside their ranges", async () => {
  const cases = [
    [{ "ads.ima.vpaid_mode": "disabled", "ads.ima.max_redirects": 7, "ads.ima.custom_playback.enabled": true },
      ["disabled", 7, true]],
    [{ "ads.ima.vpaid_mode": "insecure", "ads.ima.max_redirects": 0 }, ["insecure", 1, false]],
    [{ "ads.ima.vpaid_mode": "sometimes", "ads.ima.max_redirects": 99, "ads.ima.custom_playback.enabled": "yes" },
      [undefined, 10, false]],
    [{ "ads.ima.vpaid_mode": "enabled", "ads.ima.max_redirects": 4 }, [undefined, undefined, false]],
  ];
  for (const [settings, expected] of cases) {
    const harness = createHarness({ settings, scope: {} });
    harness.commit("mse");
    await settle();
    const [ads] = FakeAds.instances;
    assert.deepEqual([ads.options.vpaidMode, ads.options.maxRedirects, ads.options.customPlayback], expected);
    assert.equal(ads.options.locale, "");
  }
});

test("the load timeout is clamped to its range and defaults to 5000 ms", async () => {
  for (const [value, expected] of [[undefined, 5000], [10, 1000], [999999, 30000], ["x", 5000]]) {
    const harness = createHarness({ settings: { "ads.ima.sdk_load_timeout_ms": value } });
    harness.commit("mse");
    await settle();
    assert.equal(harness.calls.load[0].timeoutMs, expected);
  }
});

test("a blocked SDK reports one aderror and content is untouched", async () => {
  const harness = createHarness({ loadOutcome: "reject" });
  harness.commit("mse");
  await settle();
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors().map((error) => error.providerCode), [IMA_SKIP_CODES.sdk]);
  assert.equal(FakeAds.instances.length, 0);
});

test("a rejected ad request reports the provider code once and destroys the provider", async () => {
  const harness = createHarness({ requestMode: "reject" });
  harness.commit("mse");
  await settle();
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors().map((error) => error.providerCode), ["1009"]);
  assert.equal(FakeAds.instances[0].calls.at(-1), "destroy");
});

test("a tap initialises the container and Play starts the pre-roll", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  harness.tap();
  assert.deepEqual(ads.calls, ["request", "initialize"]);
  harness.play();
  assert.deepEqual(ads.calls, ["request", "initialize", "start"]);
  assert.equal(harness.session.state, "playing");
  harness.play();
  assert.equal(ads.calls.filter((call) => call === "start").length, 1);
  assert.deepEqual(harness.element.cueMarkers, [0, 30]);
});

test("Play without an earlier tap still initialises before starting", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  harness.play();
  assert.deepEqual(FakeAds.instances[0].calls, ["request", "initialize", "start"]);
});

test("a tap while the request is pending initialises and Play after the manager loads starts", async () => {
  const harness = createHarness({ requestMode: "hold" });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  harness.tap();
  assert.deepEqual(ads.calls, ["request", "initialize"]);
  ads.resolveRequest();
  await settle();
  assert.equal(harness.session.state, "ready");
  harness.play();
  assert.deepEqual(ads.calls, ["request", "initialize", "start"]);
});

test("Play before the SDK has loaded honours Play, skips the pre-roll and reports one aderror", async () => {
  const harness = createHarness({ loadOutcome: "hold" });
  harness.commit("mse");
  await settle();
  assert.equal(harness.session.state, "loading");
  harness.play();
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors().map((error) => error.providerCode), [IMA_SKIP_CODES.firstTap]);
  harness.release();
  await settle();
  assert.equal(FakeAds.instances.length, 0);
  assert.equal(harness.errors().length, 1);
});

test("Play before the output commits, as with preload none, skips the pre-roll", async () => {
  const harness = createHarness();
  harness.play();
  assert.equal(harness.session.state, "skipped");
  assert.deepEqual(harness.errors().map((error) => error.providerCode), [IMA_SKIP_CODES.firstTap]);
  harness.commit("mse");
  await settle();
  assert.equal(harness.calls.load.length, 0);
});

test("Play while the ad request is pending skips the pre-roll and destroys the provider", async () => {
  const harness = createHarness({ requestMode: "hold" });
  harness.commit("mse");
  await settle();
  harness.play();
  assert.equal(harness.session.state, "skipped");
  assert.equal(FakeAds.instances[0].calls.at(-1), "destroy");
  assert.equal(harness.calls.destroyedBridges, 1);
  assert.equal(harness.errors().length, 1);
});

test("autoplay initialises without a tap and starts once playback begins", async () => {
  const harness = createHarness({ autoplay: true, muted: true });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  assert.deepEqual(ads.calls.slice(0, 2), ["initialize", "request"]);
  assert.equal(ads.description.adWillAutoPlay, true);
  assert.equal(ads.description.adWillPlayMuted, true);
  harness.play();
  assert.ok(ads.calls.includes("start"));
});

test("autoplay that starts while the ad request is pending keeps the pre-roll", async () => {
  const harness = createHarness({ autoplay: true, requestMode: "hold" });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  harness.play();
  assert.equal(harness.session.state, "requesting");
  ads.resolveRequest();
  await settle();
  assert.equal(harness.session.state, "playing");
  assert.ok(ads.calls.includes("start"));
  assert.equal(harness.errors().length, 0);
});

test("autoplay that starts before the SDK loads keeps the ads", async () => {
  const harness = createHarness({ autoplay: true, loadOutcome: "hold" });
  harness.commit("mse");
  await settle();
  harness.play();
  assert.equal(harness.session.state, "loading");
  harness.release();
  await settle();
  assert.ok(FakeAds.instances[0].calls.includes("start"));
  assert.equal(harness.errors().length, 0);
});

test("a recent user activation initialises the container when the manager is built", async () => {
  FakeAds.instances = [];
  const harness = createHarness();
  harness.session.destroy();
  const session = createImaAdsSession({
    loadImaSdk: () => Promise.resolve({}),
    LuxImaAds: FakeAds,
    bridgeImaAds: () => ({ destroy() {} }),
  }, {
    player: Object.assign(new EventTarget(), { committedOutput: "mse", autoplay: false, muted: false, paused: true }),
    adContainer: harness.adContainer,
    adTagUrl: "https://ads.example/vast",
    scope: { navigator: { userActivation: { isActive: true } } },
  });
  await settle();
  assert.deepEqual(FakeAds.instances.at(-1).calls.slice(0, 2), ["initialize", "request"]);
  session.destroy();
});

test("provider events are forwarded and the container takes pointer events during a break", async () => {
  const harness = createHarness();
  const seen = [];
  harness.session.addEventListener("adstart", (event) => seen.push(event.detail.adId));
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  ads.emit("adbreakstart", { breakId: "b" });
  assert.equal(harness.adContainer.active(), true);
  ads.emit("adstart", { adId: "ad-9" });
  ads.emit("adbreakend", { breakId: "b" });
  assert.equal(harness.adContainer.active(), false);
  assert.deepEqual(seen, ["ad-9"]);
});

test("a provider error mid-playback is forwarded and does not end the session", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  ads.emit("adbreakstart", {});
  ads.emit("aderror", { providerCode: "900", message: "late" });
  assert.equal(harness.adContainer.active(), false);
  assert.deepEqual(harness.errors().map((error) => error.providerCode), ["900"]);
  assert.equal(harness.session.state, "ready");
});

test("a new source resets the session for the next load", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  const [first] = FakeAds.instances;
  harness.player.committedOutput = null;
  harness.player.dispatchEvent(new Event("emptied"));
  assert.equal(harness.session.state, "waiting");
  assert.ok(first.calls.includes("destroy"));
  assert.equal(harness.calls.destroyedBridges, 1);
  assert.deepEqual(harness.element.cueMarkers, []);
  harness.commit("mse");
  await settle();
  assert.equal(FakeAds.instances.length, 2);
  assert.equal(harness.session.state, "ready");
});

test("a skipped load may report again on the next source", async () => {
  const harness = createHarness();
  harness.commit("webcodecs");
  harness.player.committedOutput = null;
  harness.player.dispatchEvent(new Event("emptied"));
  harness.commit("webcodecs");
  assert.equal(harness.errors().length, 2);
});

test("destroy removes every listener, tears the provider down and ignores late loads", async () => {
  const harness = createHarness({ loadOutcome: "hold" });
  harness.commit("mse");
  await settle();
  harness.session.destroy();
  harness.session.destroy();
  assert.equal(harness.session.state, "destroyed");
  harness.release();
  await settle();
  assert.equal(FakeAds.instances.length, 0);
  harness.commit("webcodecs");
  harness.play();
  assert.equal(harness.errors().length, 0);
  assert.equal(harness.session.state, "destroyed");
});

test("destroy after the provider exists destroys the provider and the bridge", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  harness.session.destroy();
  assert.ok(FakeAds.instances[0].calls.includes("destroy"));
  assert.equal(harness.calls.destroyedBridges, 1);
  harness.tap();
  assert.deepEqual(FakeAds.instances[0].calls.filter((call) => call === "initialize"), []);
});

test("an ad tag or ad response, a player and a container are required", () => {
  const deps = { loadImaSdk() {}, LuxImaAds: FakeAds, bridgeImaAds() {} };
  const player = new EventTarget();
  assert.throws(() => createImaAdsSession(deps, { adContainer: {}, adTagUrl: "u" }), /needs a player/);
  assert.throws(() => createImaAdsSession(deps, { player, adTagUrl: "u" }), /needs an ad container/);
  assert.throws(() => createImaAdsSession(deps, { player, adContainer: {} }), /needs an adTagUrl/);
});

test("the output commitment registry tracks, notifies and resets", () => {
  const element = {};
  const seen = [];
  const stop = observeOutputCommit(element, (path) => seen.push(path));
  assert.equal(committedOutputFor(element), null);
  reportOutputCommit(element, "mse");
  reportOutputCommit(element, "mse");
  assert.equal(committedOutputFor(element), "mse");
  reportOutputCommit(element, null);
  reportOutputCommit(element, "webcodecs");
  stop();
  reportOutputCommit(element, "mse");
  assert.deepEqual(seen, ["mse", null, "webcodecs"]);
  assert.equal(committedOutputFor(null), null);
  reportOutputCommit(null, "mse");
  assert.equal(typeof observeOutputCommit(null, () => {}), "function");
});

function createFakeIma() {
  const log = [];
  class Manager {
    constructor() {
      this.listeners = new Map();
    }

    addEventListener(type, listener) {
      this.listeners.set(type, listener);
    }

    removeEventListener(type) {
      this.listeners.delete(type);
    }

    getCuePoints() {
      return [0, -1];
    }

    init() {
      log.push("init");
    }

    start() {
      log.push("start");
      this.listeners.get("contentPauseRequested")?.({ type: "contentPauseRequested" });
    }

    setVolume(volume) {
      log.push(`manager.volume:${volume}`);
    }

    destroy() {
      log.push("manager.destroy");
    }
  }
  class Loader {
    constructor() {
      this.listeners = new Map();
    }

    addEventListener(type, listener) {
      this.listeners.set(type, listener);
    }

    removeEventListener(type) {
      this.listeners.delete(type);
    }

    requestAds() {
      log.push("requestAds");
      this.listeners.get("adsManagerLoaded")({ getAdsManager: () => new Manager() });
    }

    contentComplete() {
      log.push("contentComplete");
    }

    destroy() {
      log.push("loader.destroy");
    }
  }
  const api = {
    settings: {},
    ViewMode: { NORMAL: "normal" },
    AdsManagerLoadedEvent: { Type: { ADS_MANAGER_LOADED: "adsManagerLoaded" } },
    AdErrorEvent: { Type: { AD_ERROR: "adError" } },
    AdEvent: { Type: { CONTENT_PAUSE_REQUESTED: "contentPauseRequested", CONTENT_RESUME_REQUESTED: "contentResumeRequested" } },
    AdsRequest: class {},
    AdDisplayContainer: class {
      initialize() {
        log.push("initialize");
      }

      destroy() {
        log.push("container.destroy");
      }
    },
    AdsLoader: Loader,
  };
  return { api, log };
}

test("attachImaAds drives the real provider and bridge from commitment to pre-roll", async () => {
  const { api, log } = createFakeIma();
  const calls = [];
  const target = new EventTarget();
  const player = Object.assign(target, {
    committedOutput: null,
    autoplay: false,
    muted: false,
    paused: true,
    ended: false,
    currentTime: 0,
    duration: 100,
    getSetting: () => undefined,
    play: () => { calls.push("play"); return Promise.resolve(); },
    pause: () => calls.push("pause"),
    setClientSideAdBreaks: (breaks) => { calls.push(["set", breaks.map((entry) => entry.contentStart)]); return true; },
    reportClientSideAdBreak: (id) => { calls.push(["report", id]); return true; },
    endClientSideAdBreak: () => calls.push("end"),
  });
  const container = { toggleAttribute() {}, clientWidth: 640, clientHeight: 360 };
  const session = attachImaAds({
    player, adContainer: container, videoElement: null, adTagUrl: "https://ads.example/vast", scope: { google: { ima: api } },
  });
  assert.equal(session.state, "waiting");
  player.committedOutput = "mse";
  player.dispatchEvent(new CustomEvent("outputcommitted", { detail: { type: "outputcommitted", path: "mse" } }));
  await settle();
  assert.equal(session.state, "ready");
  assert.deepEqual(calls[0], ["set", [0, Number.POSITIVE_INFINITY]]);
  player.dispatchEvent(new Event("play"));
  assert.equal(session.state, "playing");
  assert.deepEqual(log.filter((entry) => ["initialize", "requestAds", "init", "start"].includes(entry)), ["requestAds", "initialize", "init", "start"]);
  const preRoll = session.bridge.breaks.find((entry) => entry.contentStart === 0);
  assert.deepEqual(calls.at(-1), ["report", preRoll.id]);
  assert.equal(session.bridge.activeBreakId, preRoll.id);
  assert.ok(log.indexOf("manager.volume:1") >= 0 && log.indexOf("manager.volume:1") < log.indexOf("start"));
  session.destroy();
  assert.ok(log.includes("manager.destroy"));
  assert.ok(log.includes("loader.destroy"));
});

test("the OMID access mode setting reaches the ad request and is reported once", async () => {
  const harness = createHarness({ settings: { "ads.ima.omid_access_mode": "full" } });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  assert.equal(ads.description.omidAccessMode, "full");
  assert.deepEqual(emitted(harness, "omidaccess"), [{ type: "omidaccess", requested: "full", applied: "full", reason: "" }]);
});

test("the OMID access mode defaults to limited and ignores values outside the enumeration", async () => {
  for (const value of [undefined, "domain", 4]) {
    const harness = createHarness({ settings: { "ads.ima.omid_access_mode": value } });
    harness.commit("mse");
    await settle();
    assert.equal(FakeAds.instances[0].description.omidAccessMode, "limited");
    assert.equal(emitted(harness, "omidaccess")[0].reason, "");
  }
});

test("creative access needs an iframe and otherwise falls back to limited", async () => {
  const unframed = {};
  unframed.self = unframed;
  unframed.top = unframed;
  unframed.navigator = {};
  const alone = createHarness({ settings: { "ads.ima.omid_access_mode": "creative" }, scope: unframed });
  alone.commit("mse");
  await settle();
  assert.equal(FakeAds.instances[0].description.omidAccessMode, "limited");
  assert.deepEqual(emitted(alone, "omidaccess"), [
    { type: "omidaccess", requested: "creative", applied: "limited", reason: "not_in_iframe" },
  ]);
  const framed = { self: {}, top: {}, navigator: {} };
  const inside = createHarness({ settings: { "ads.ima.omid_access_mode": "creative" }, scope: framed });
  inside.commit("mse");
  await settle();
  assert.equal(FakeAds.instances[0].description.omidAccessMode, "creative");
  assert.equal(emitted(inside, "omidaccess")[0].reason, "");
});

test("a cross-origin top window still counts as an iframe", async () => {
  const scope = { navigator: {}, self: {} };
  Object.defineProperty(scope, "top", { get() { throw new Error("blocked"); } });
  const harness = createHarness({ settings: { "ads.ima.omid_access_mode": "creative" }, scope });
  harness.commit("mse");
  await settle();
  assert.equal(FakeAds.instances[0].description.omidAccessMode, "creative");
});

test("the ad container is observed and every size change refits the provider", async () => {
  const observers = [];
  const harness = createHarness({ observers });
  harness.commit("mse");
  await settle();
  assert.equal(observers.length, 1);
  assert.deepEqual(observers[0].observed, [harness.adContainer]);
  observers[0].callback();
  observers[0].callback();
  assert.deepEqual(FakeAds.instances[0].fits, [{ fullscreen: false }, { fullscreen: false }]);
});

test("the fullscreen hook refits with the fullscreen view mode and returning inline restores it", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  const presentation = (name) => harness.element.fire("presentationresize", { presentation: name });
  presentation("fullscreen");
  presentation("inline");
  presentation("picture_in_picture");
  assert.deepEqual(FakeAds.instances[0].fits, [{ fullscreen: true }, { fullscreen: false }, { fullscreen: false }]);
});

test("a provider that never reaches a manager is not refit and the observer goes with the session", async () => {
  const observers = [];
  const harness = createHarness({ observers, loadOutcome: "hold" });
  harness.commit("mse");
  assert.equal(observers.length, 0);
  harness.release();
  await settle();
  assert.equal(observers.length, 1);
  harness.session.destroy();
  assert.equal(observers[0].disconnected, 1);
});

test("the layout probe is off by default and runs nothing", async () => {
  const harness = createHarness();
  harness.commit("mse");
  await settle();
  FakeAds.instances[0].emit("adbreakstart", { breakId: "b" });
  FakeAds.instances[0].emit("adstart");
  assert.equal(harness.calls.probes.length, 0);
});

test("the layout probe samples the container at break start, ad start and after a refit", async () => {
  const observers = [];
  const harness = createHarness({ layoutProbe: { steps: 3 }, observers });
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  ads.emit("adbreakstart", { breakId: "b" });
  ads.emit("adstart");
  observers[0].callback();
  FakeAds.fitResult = false;
  observers[0].callback();
  assert.equal(harness.calls.probes.length, 3);
  assert.deepEqual(harness.calls.probes.map((call) => call.steps), [3, 3, 3]);
  assert.equal(harness.calls.probes[0].container, harness.adContainer);
  assert.deepEqual(emitted(harness, "adlayoutviolation"), []);
});

test("an obstruction found by the probe becomes one adlayoutviolation naming the trigger", async () => {
  const obstruction = { kind: "hit", part: "controls", x: 10, y: 20 };
  const harness = createHarness({
    layoutProbe: true,
    probeResults: [{ clear: false, obstructions: [obstruction], samples: 16, rect: { x: 0, y: 0, width: 640, height: 360 } }],
  });
  harness.commit("mse");
  await settle();
  FakeAds.instances[0].emit("adstart");
  FakeAds.instances[0].emit("adstart");
  const [violation] = emitted(harness, "adlayoutviolation");
  assert.equal(emitted(harness, "adlayoutviolation").length, 1);
  assert.equal(violation.trigger, "adstart");
  assert.deepEqual(violation.obstructions, [obstruction]);
  assert.equal(violation.samples, 16);
  assert.equal(harness.calls.probes[0].steps, undefined);
});

async function uiHarness(options) {
  const harness = createHarness(options);
  const reports = [];
  harness.element.reportAdEvent = (event) => reports.push(event);
  harness.commit("mse");
  await settle();
  const [ads] = FakeAds.instances;
  ads.capabilities = { rendersOwnUi: true, ownsSkipControl: true };
  ads.pause = () => ads.calls.push("pause");
  ads.resume = () => ads.calls.push("resume");
  ads.skip = () => ads.calls.push("skip");
  ads.setVolume = (volume) => ads.calls.push(`volume:${volume}`);
  return { ...harness, ads, reports, types: () => reports.map((report) => report.type) };
}

const uiEffect = (harness, kind) => harness.element.fire("uieffect", { kind });

test("a linear break reports its ad events to the player UI", async () => {
  const harness = await uiHarness();
  const { ads } = harness;
  ads.emit("adbreakstart", { breakId: "b" });
  ads.emit("adstart", { podPosition: 0, podSize: 2, skipOffset: 5, skippable: true });
  ads.emit("adprogress", { currentTime: 1.5 });
  ads.emit("adskippablestatechange", { skippable: true });
  ads.emit("adpause");
  ads.emit("adresume");
  ads.emit("adquartile", { quartile: 1 });
  ads.emit("adbreakend", { breakId: "b" });
  assert.deepEqual(harness.types(), [
    "adbreakstart", "adstart", "adprogress", "adskippablestatechange", "adpause", "adresume", "adbreakend",
  ]);
  const start = harness.reports[1];
  assert.equal(start.podSize, 2);
  assert.equal(start.skipOffset, 5);
  assert.equal(start.providerRendersUi, true);
  assert.equal(start.providerOwnsSkip, true);
  assert.equal(harness.reports[2].currentTime, 1.5);
  harness.session.destroy();
});

test("an overlay creative outside a break never enters ad mode", async () => {
  const harness = await uiHarness();
  harness.ads.emit("adstart", { adId: "overlay" });
  harness.ads.emit("adprogress", { currentTime: 1 });
  harness.ads.emit("adbreakend");
  assert.deepEqual(harness.types(), []);
  harness.session.destroy();
});

test("UI ad effects drive the provider only during a break", async () => {
  const harness = await uiHarness();
  const { ads } = harness;
  uiEffect(harness, 7);
  assert.equal(ads.calls.includes("pause"), false);
  ads.emit("adbreakstart");
  uiEffect(harness, 7);
  uiEffect(harness, 8);
  uiEffect(harness, 4);
  uiEffect(harness, 0);
  assert.deepEqual(ads.calls.filter((call) => ["pause", "resume", "skip"].includes(call)), ["pause", "resume", "skip"]);
  ads.emit("adbreakend");
  uiEffect(harness, 7);
  assert.equal(ads.calls.filter((call) => call === "pause").length, 1);
  harness.session.destroy();
});

async function focusHarness() {
  const harness = await uiHarness();
  const focus = { handed: [], returned: 0, moved: 0, accepts: true };
  harness.ads.focus = () => {
    focus.moved += 1;
    return true;
  };
  harness.element.handFocusToAd = (move, { requested }) => {
    focus.handed.push(requested);
    return focus.accepts && move();
  };
  harness.element.returnFocusFromAd = () => {
    focus.returned += 1;
  };
  const request = () => {
    const event = new CustomEvent("adfocusrequest", { cancelable: true });
    harness.element.dispatchEvent(event);
    return event.defaultPrevented;
  };
  const skippable = (value = true) => harness.ads.emit("adskippablestatechange", { skippable: value });
  return { ...harness, focus, request, skippable };
}

test("focus moves to the SDK UI once when an ad becomes skippable and returns afterwards", async () => {
  const { ads, focus, session, skippable } = await focusHarness();
  ads.emit("adbreakstart");
  ads.emit("adstart");
  skippable(false);
  assert.deepEqual(focus.handed, []);
  skippable();
  skippable();
  assert.deepEqual(focus.handed, [false]);
  assert.equal(focus.moved, 1);
  for (const type of ["adskip", "adcomplete", "adbreakend"]) {
    const before = focus.returned;
    ads.emit(type);
    assert.equal(focus.returned, before + 1, type);
  }
  ads.emit("adbreakstart");
  ads.emit("adstart");
  skippable();
  ads.emit("adstart");
  skippable();
  assert.deepEqual(focus.handed, [false, false, false]);
  session.destroy();
});

test("an ad can be asked for focus during a break", async () => {
  const { ads, focus, session, request, skippable } = await focusHarness();
  assert.equal(session.focusAd(), false);
  assert.equal(request(), false);
  ads.emit("adbreakstart");
  ads.emit("adstart");
  assert.equal(request(), false);
  assert.equal(session.focusAd(), true);
  assert.deepEqual(focus.handed, [true]);
  skippable();
  assert.equal(request(), true);
  assert.deepEqual(focus.handed, [true, false, true]);
  focus.accepts = false;
  assert.equal(request(), false);
  ads.emit("adbreakend");
  assert.equal(session.focusAd(), false);
  assert.equal(request(), false);
  session.destroy();
});

test("an element without focus hand-off moves focus only on request", async () => {
  const { ads, session } = await uiHarness();
  let moved = 0;
  ads.focus = () => {
    moved += 1;
    return true;
  };
  ads.emit("adbreakstart");
  ads.emit("adstart");
  ads.emit("adskippablestatechange", { skippable: true });
  assert.equal(moved, 0);
  assert.equal(session.focusAd(), true);
  assert.equal(moved, 1);
  session.destroy();
});

test("mute and volume reach the creative, from its start", async () => {
  const harness = await uiHarness({ muted: true });
  const { ads, player } = harness;
  player.volume = 0.5;
  const volumes = () => ads.calls.filter((call) => call.startsWith("volume:"));
  player.dispatchEvent(new Event("volumechange"));
  assert.deepEqual(volumes(), []);
  ads.emit("adbreakstart");
  ads.emit("adstart");
  player.muted = false;
  player.dispatchEvent(new Event("volumechange"));
  player.muted = true;
  player.dispatchEvent(new Event("volumechange"));
  assert.deepEqual(volumes(), ["volume:0", "volume:0.5", "volume:0"]);
  harness.session.destroy();
});

for (const [name, leave] of [
  ["a new source", (harness) => harness.player.dispatchEvent(new Event("emptied"))],
  ["destroy", (harness) => harness.session.destroy()],
  ["a provider error that ends the break", (harness) => {
    harness.ads.emit("aderror", { providerCode: "900", message: "late" });
    harness.ads.emit("adbreakend");
  }],
]) {
  test(`${name} during a break leaves ad mode once`, async () => {
    const harness = await uiHarness();
    harness.ads.emit("adbreakstart");
    leave(harness);
    assert.deepEqual(harness.types(), ["adbreakstart", "adbreakend"]);
    harness.session.destroy();
    assert.deepEqual(harness.types(), ["adbreakstart", "adbreakend"]);
  });
}
