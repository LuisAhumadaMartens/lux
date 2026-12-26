import { loadImaScript } from "./ima_sdk_loader.mjs";

import { bridgeImaAds } from "./lux_ima_ads_bridge.mjs";
import { probeAdLayering } from "./ima_layering_probe.mjs";
import { createImaAdsSession } from "./lux_ima_ads_session.mjs";

export { bridgeImaAds, imaClientSideBreaks } from "./lux_ima_ads_bridge.mjs";
export { IMA_SKIP_CODES } from "./lux_ima_ads_session.mjs";
export { probeAdLayering } from "./ima_layering_probe.mjs";

export const IMA_SDK_URL = "https://imasdk.googleapis.com/js/sdkloader/ima3.js";
export const IMA_DEBUG_SDK_URL = "https://imasdk.googleapis.com/js/sdkloader/ima3_debug.js";

const DEFAULT_TIMEOUT_MS = 5000;
const PLAYER_TYPE = "lux";
const FOCUS_RETRY_DELAYS_MS = Object.freeze([50, 250]);

export const IMA_ADS_CAPABILITIES = Object.freeze({
  rendersOwnUi: true,
  ownsSkipControl: true,
  firesOwnBeacons: true,
  supportsPreloading: false,
  needsContentVideoElement: true,
});

export class LuxImaError extends Error {
  constructor(stage, message, providerCode = "") {
    super(message);
    this.name = "LuxImaError";
    this.stage = stage;
    this.providerCode = providerCode;
  }
}

function imaNamespace(scope) {
  const ima = scope?.google?.ima;
  return typeof ima?.AdsLoader === "function" && typeof ima?.AdDisplayContainer === "function" ? ima : undefined;
}

export function loadImaSdk({
  document: doc = globalThis.document,
  scope = globalThis,
  url,
  debug = false,
  timeoutMs = DEFAULT_TIMEOUT_MS,
} = {}) {
  return loadImaScript({
    document: doc,
    scope,
    url: url ?? (debug ? IMA_DEBUG_SDK_URL : IMA_SDK_URL),
    timeoutMs,
    label: "IMA SDK",
    namespacePath: "google.ima",
    find: imaNamespace,
    fail: (message) => new LuxImaError("load", message),
  });
}

const QUARTILES = new Map([
  ["FIRST_QUARTILE", 1],
  ["MIDPOINT", 2],
  ["THIRD_QUARTILE", 3],
]);

const SIMPLE_EVENTS = new Map([
  ["STARTED", "adstart"],
  ["CLICK", "adclick"],
  ["SKIPPED", "adskip"],
  ["COMPLETE", "adcomplete"],
  ["ALL_ADS_COMPLETED", "alladscompleted"],
  ["PAUSED", "adpause"],
  ["RESUMED", "adresume"],
  ["VOLUME_MUTED", "admute"],
  ["AD_BUFFERING", "adbuffering"],
]);

const SUBSCRIBED_EVENTS = [
  "CONTENT_PAUSE_REQUESTED", "CONTENT_RESUME_REQUESTED", "LOADED", "AD_PROGRESS", "SKIPPABLE_STATE_CHANGED",
  "VOLUME_CHANGED", ...QUARTILES.keys(), ...SIMPLE_EVENTS.keys(),
];

const REQUEST_FIELDS = ["adTagUrl", "adsResponse"];

const OMID_MODES = new Map([
  ["limited", "LIMITED"],
  ["creative", "FULL"],
  ["full", "FULL"],
]);

const VPAID_MODES = new Map([
  ["disabled", "DISABLED"],
  ["enabled", "ENABLED"],
  ["insecure", "INSECURE"],
]);

const replacedSettings = new WeakMap();

function overrideSetting(settings, name, value) {
  const replaced = replacedSettings.get(settings) ?? new Map();
  replacedSettings.set(settings, replaced);
  if (value !== undefined) {
    if (!replaced.has(name)) {
      replaced.set(name, settings[`get${name}`]?.() ?? "");
    }
    settings[`set${name}`]?.(value);
  } else if (replaced.has(name)) {
    settings[`set${name}`]?.(replaced.get(name));
    replaced.delete(name);
  }
}

function applySdkSettings(api, { locale, ppid, playerVersion, vpaidMode, maxRedirects, customPlayback }) {
  const settings = api.settings;
  if (!settings) {
    return;
  }
  settings.setPlayerType?.(PLAYER_TYPE);
  if (playerVersion) {
    settings.setPlayerVersion?.(playerVersion);
  }
  if (locale) {
    settings.setLocale?.(locale);
  }
  overrideSetting(settings, "Ppid", ppid || undefined);
  overrideSetting(settings, "VpaidMode", api.ImaSdkSettings?.VpaidMode?.[VPAID_MODES.get(vpaidMode)]);
  overrideSetting(settings, "NumRedirects", Number.isInteger(maxRedirects) ? maxRedirects : undefined);
  settings.setDisableCustomPlaybackForIOS10Plus?.(!customPlayback);
}

function omidAccessModeRules(api, mode) {
  const name = OMID_MODES.get(mode);
  const vendor = api.OmidVerificationVendor?.OTHER;
  const value = name === undefined ? undefined : api.OmidAccessMode?.[name];
  if (vendor === undefined || value === undefined) {
    return undefined;
  }
  return { [vendor]: value };
}

function lendSdkObjects(slot, api, key, create) {
  if (slot.loader && (slot.api !== api || slot.key !== key)) {
    slot.release();
  }
  if (!slot.loader) {
    const { displayContainer, loader } = create();
    Object.assign(slot, {
      api,
      key,
      displayContainer,
      loader,
      release() {
        slot.loader?.destroy?.();
        slot.displayContainer?.destroy?.();
        slot.loader = null;
        slot.displayContainer = null;
      },
    });
  }
  return slot;
}

function positiveSeconds(value) {
  return Number.isFinite(value) && value >= 0 ? value : Number.NaN;
}

function text(value) {
  return typeof value === "string" ? value : "";
}

function adSlot(element, fallback, property) {
  const size = element?.[property] || fallback?.[property];
  return Number.isFinite(size) && size > 0 ? size : 0;
}

function fitKey(width, height, mode) {
  return `${width}x${height}:${String(mode)}`;
}

function copyFields(target, source) {
  for (const [field, value] of Object.entries(source ?? {})) {
    target[field] = value;
  }
}

export class LuxImaAds extends EventTarget {
  #api;
  #videoElement;
  #adContainer;
  #displayContainer;
  #loader;
  #slot;
  #ownsSlot;
  #context = null;
  #manager = null;
  #playback;
  #renderingSettings;
  #listeners;
  #managerListener;
  #managerErrorListener;
  #pending = null;
  #cuePoints = [];
  #breakCounter = 0;
  #breakId = "";
  #adBreakActive = false;
  #initialized = false;
  #muted = false;
  #ad = null;
  #fitted = "";

  constructor({
    api,
    videoElement,
    adContainer,
    contentPlayback = videoElement,
    locale = "",
    ppid = "",
    playerVersion = "",
    renderingSettings = {},
    vpaidMode,
    maxRedirects,
    customPlayback = false,
    sdkSlot = null,
  }) {
    super();
    if (!api || typeof api.AdsLoader !== "function" || typeof api.AdDisplayContainer !== "function") {
      throw new LuxImaError("create", "The IMA SDK is not loaded");
    }
    if (!adContainer) {
      throw new LuxImaError("create", "An ad container element is required");
    }
    if (!contentPlayback) {
      throw new LuxImaError("create", "A content playhead source is required");
    }
    this.#api = api;
    this.#videoElement = videoElement ?? null;
    this.#adContainer = adContainer;
    this.#renderingSettings = renderingSettings;
    this.#playback = {
      get currentTime() {
        return contentPlayback.currentTime;
      },
      get duration() {
        return contentPlayback.duration;
      },
    };
    const sdkSettings = { locale, ppid, playerVersion, vpaidMode, maxRedirects, customPlayback };
    applySdkSettings(api, sdkSettings);
    const create = () => {
      const displayContainer = new api.AdDisplayContainer(adContainer, videoElement ?? undefined);
      return { displayContainer, loader: new api.AdsLoader(displayContainer) };
    };
    this.#ownsSlot = sdkSlot === null;
    this.#slot = lendSdkObjects(sdkSlot ?? {}, api, JSON.stringify(sdkSettings), create);
    this.#displayContainer = this.#slot.displayContainer;
    this.#loader = this.#slot.loader;
    this.#listeners = {
      loaded: (event) => this.#answersThisProvider(event) && this.#onManagerLoaded(event),
      error: (event) => this.#answersThisProvider(event) && this.#onAdError(event),
    };
    this.#loader.addEventListener(api.AdsManagerLoadedEvent.Type.ADS_MANAGER_LOADED, this.#listeners.loaded, false);
    this.#loader.addEventListener(api.AdErrorEvent.Type.AD_ERROR, this.#listeners.error, false);
    this.#managerListener = (event) => this.#onAdEvent(event);
    this.#managerErrorListener = (event) => this.#onAdError(event);
  }

  get capabilities() {
    return IMA_ADS_CAPABILITIES;
  }

  get adsManager() {
    return this.#manager;
  }

  get adsLoader() {
    return this.#loader;
  }

  get adBreakActive() {
    return this.#adBreakActive;
  }

  get cuePoints() {
    return [...this.#cuePoints];
  }

  get cueMarkers() {
    const duration = Number(this.#playback.duration);
    const markers = new Set();
    for (const cue of this.#cuePoints) {
      if (cue >= 0) {
        markers.add(cue);
      } else if (Number.isFinite(duration) && duration > 0) {
        markers.add(duration);
      }
    }
    return [...markers].sort((a, b) => a - b);
  }

  initialize() {
    if (!this.#loader) {
      throw new LuxImaError("create", "The ads provider has been destroyed");
    }
    if (!this.#initialized) {
      this.#displayContainer.initialize();
      this.#initialized = true;
    }
  }

  requestAds(description) {
    if (!this.#loader) {
      return Promise.reject(new LuxImaError("request", "The ads provider has been destroyed"));
    }
    if (!text(description?.adTagUrl) && !text(description?.adsResponse)) {
      return Promise.reject(new LuxImaError("request", "An ad request needs an adTagUrl or an adsResponse"));
    }
    this.#discardManager();
    this.#pending?.reject(new LuxImaError("request", "A newer ad request replaced this one"));
    const request = new this.#api.AdsRequest();
    for (const field of REQUEST_FIELDS) {
      if (description[field]) {
        request[field] = description[field];
      }
    }
    const width = description.width ?? adSlot(this.#adContainer, this.#videoElement, "clientWidth");
    const height = description.height ?? adSlot(this.#adContainer, this.#videoElement, "clientHeight");
    request.linearAdSlotWidth = width;
    request.linearAdSlotHeight = height;
    request.nonLinearAdSlotWidth = width;
    request.nonLinearAdSlotHeight = description.nonLinearHeight ?? height;
    if (description.adWillAutoPlay !== undefined) {
      request.setAdWillAutoPlay?.(description.adWillAutoPlay);
    }
    if (description.adWillPlayMuted !== undefined) {
      request.setAdWillPlayMuted?.(description.adWillPlayMuted);
    }
    if (description.continuousPlayback !== undefined) {
      request.setContinuousPlayback?.(description.continuousPlayback);
    }
    if (description.vastLoadTimeoutMs !== undefined) {
      request.vastLoadTimeout = description.vastLoadTimeoutMs;
    }
    const rules = omidAccessModeRules(this.#api, description.omidAccessMode);
    if (rules !== undefined) {
      request.omidAccessModeRules = rules;
    }
    return new Promise((resolve, reject) => {
      this.#pending = { resolve, reject, width, height };
      try {
        this.#context = {};
        this.#loader.requestAds(request, this.#context);
      } catch (error) {
        this.#pending = null;
        reject(new LuxImaError("request", error?.message || "The IMA SDK refused the ad request"));
      }
    });
  }

  start({ width, height, viewMode } = {}) {
    const manager = this.#manager;
    if (!manager) {
      throw new LuxImaError("playback", "No ads are loaded");
    }
    try {
      const initWidth = width ?? this.#pending?.width ?? adSlot(this.#adContainer, this.#videoElement, "clientWidth");
      const initHeight = height ?? this.#pending?.height ?? adSlot(this.#adContainer, this.#videoElement, "clientHeight");
      const initMode = viewMode ?? this.#api.ViewMode?.NORMAL;
      manager.init(initWidth, initHeight, initMode);
      this.#fitted = fitKey(initWidth, initHeight, initMode);
      manager.start();
      return true;
    } catch (error) {
      this.#fail(new LuxImaError("playback", error?.message || "The ads manager failed to start"));
      return false;
    }
  }

  contentComplete() {
    this.#loader?.contentComplete();
  }

  pause() {
    this.#manager?.pause();
  }

  resume() {
    this.#manager?.resume();
  }

  skip() {
    this.#manager?.skip();
  }

  focus() {
    const manager = this.#manager;
    if (!this.#adBreakActive || typeof manager?.focus !== "function") {
      return false;
    }
    const frame = this.#adContainer.querySelector?.("iframe") ?? null;
    frame?.focus({ preventScroll: true });
    manager.focus();
    if (frame !== null) {
      for (const delay of FOCUS_RETRY_DELAYS_MS) {
        setTimeout(() => {
          if (this.#adBreakActive && this.#manager === manager && frame.getRootNode().activeElement === frame) {
            manager.focus();
          }
        }, delay);
      }
    }
    return true;
  }

  setVolume(volume) {
    this.#manager?.setVolume(volume);
  }

  resize(width, height, viewMode) {
    const mode = viewMode ?? this.#api.ViewMode?.NORMAL;
    this.#fitted = fitKey(width, height, mode);
    this.#manager?.resize(width, height, mode);
  }

  fit({ fullscreen = false } = {}) {
    const manager = this.#manager;
    if (!manager || this.#fitted === "") {
      return false;
    }
    const width = adSlot(this.#adContainer, null, "clientWidth");
    const height = adSlot(this.#adContainer, null, "clientHeight");
    const mode = fullscreen ? this.#api.ViewMode?.FULLSCREEN : this.#api.ViewMode?.NORMAL;
    const key = fitKey(width, height, mode);
    if (width === 0 || height === 0 || key === this.#fitted) {
      return false;
    }
    this.#fitted = key;
    manager.resize(width, height, mode);
    return true;
  }

  destroy() {
    if (!this.#loader) {
      return;
    }
    this.#discardManager();
    this.#pending?.reject(new LuxImaError("request", "The ads provider has been destroyed"));
    this.#pending = null;
    this.#loader.removeEventListener?.(this.#api.AdsManagerLoadedEvent.Type.ADS_MANAGER_LOADED, this.#listeners.loaded, false);
    this.#loader.removeEventListener?.(this.#api.AdErrorEvent.Type.AD_ERROR, this.#listeners.error, false);
    if (this.#ownsSlot) {
      this.#slot.release();
    } else {
      try {
        this.#loader.contentComplete();
      } catch {
        this.#slot.release();
      }
    }
    this.#loader = null;
    this.#displayContainer = null;
    this.#cuePoints = [];
    this.#adBreakActive = false;
  }

  #discardManager() {
    const manager = this.#manager;
    this.#manager = null;
    this.#ad = null;
    this.#fitted = "";
    this.#adBreakActive = false;
    this.#cuePoints = [];
    if (!manager) {
      return;
    }
    const types = this.#api.AdEvent.Type;
    for (const name of SUBSCRIBED_EVENTS) {
      manager.removeEventListener?.(types[name], this.#managerListener);
    }
    manager.removeEventListener?.(this.#api.AdErrorEvent.Type.AD_ERROR, this.#managerErrorListener);
    manager.destroy?.();
  }

  #answersThisProvider(event) {
    const context = event.getUserRequestContext?.();
    return !context || context === this.#context;
  }

  #onManagerLoaded(event) {
    const pending = this.#pending;
    this.#pending = null;
    this.#discardManager();
    let manager;
    try {
      let settings;
      if (typeof this.#api.AdsRenderingSettings === "function") {
        settings = new this.#api.AdsRenderingSettings();
        copyFields(settings, this.#renderingSettings);
      }
      manager = event.getAdsManager(this.#playback, settings);
    } catch (error) {
      const failure = new LuxImaError("request", error?.message || "The IMA SDK returned no ads manager");
      pending?.reject(failure);
      this.#emit("aderror", { providerCode: "", message: failure.message });
      return;
    }
    this.#manager = manager;
    const types = this.#api.AdEvent.Type;
    for (const name of SUBSCRIBED_EVENTS) {
      manager.addEventListener(types[name], this.#managerListener);
    }
    manager.addEventListener(this.#api.AdErrorEvent.Type.AD_ERROR, this.#managerErrorListener);
    const cues = manager.getCuePoints?.() ?? [];
    this.#cuePoints = Array.from(cues, Number).filter(Number.isFinite).sort((a, b) => a - b);
    this.#emit("adsloaded", { cuePoints: this.cuePoints });
    pending?.resolve({ cuePoints: this.cuePoints });
  }

  #onAdError(event) {
    const error = event.getError?.();
    const providerCode = String(error?.getVastErrorCode?.() || error?.getErrorCode?.() || "");
    const failure = new LuxImaError("request", error?.getMessage?.() || "The IMA ad request failed", providerCode);
    const pending = this.#pending;
    this.#pending = null;
    pending?.reject(failure);
    this.#fail(failure);
  }

  #fail(failure) {
    this.#emit("aderror", { providerCode: failure.providerCode, message: failure.message });
    if (this.#adBreakActive) {
      this.#endBreak();
    }
  }

  #breakDetail() {
    return { breakId: this.#breakId };
  }

  #adDetail(ad) {
    const podInfo = ad?.getAdPodInfo?.();
    const position = podInfo?.getAdPosition?.();
    return {
      ...this.#breakDetail(),
      adId: text(ad?.getAdId?.()),
      creativeId: text(ad?.getCreativeId?.()),
      podPosition: Number.isFinite(position) ? Math.max(position - 1, 0) : 0,
      podSize: podInfo?.getTotalAds?.() ?? 1,
      skippable: ad?.isSkippable?.() === true,
      duration: positiveSeconds(ad?.getDuration?.()),
      skipOffset: positiveSeconds(ad?.getSkipTimeOffset?.()),
    };
  }

  #endBreak() {
    this.#adBreakActive = false;
    this.#emit("adbreakend", this.#breakDetail());
  }

  #onAdEvent(event) {
    const types = this.#api.AdEvent.Type;
    const ad = event.getAd?.() ?? this.#ad;
    switch (event.type) {
      case types.CONTENT_PAUSE_REQUESTED:
        this.#breakCounter += 1;
        this.#breakId = `ima-break-${this.#breakCounter}`;
        this.#adBreakActive = true;
        this.#emit("adbreakstart", this.#breakDetail());
        return;
      case types.CONTENT_RESUME_REQUESTED:
        if (this.#adBreakActive) {
          this.#endBreak();
        }
        return;
      case types.LOADED:
        this.#ad = event.getAd?.() ?? null;
        return;
      case types.AD_PROGRESS: {
        const data = event.getAdData?.() ?? {};
        this.#emit("adprogress", {
          ...this.#adDetail(ad),
          currentTime: positiveSeconds(data.currentTime),
          duration: positiveSeconds(data.duration ?? ad?.getDuration?.()),
        });
        return;
      }
      case types.SKIPPABLE_STATE_CHANGED:
        this.#emit("adskippablestatechange", {
          ...this.#adDetail(ad),
          skippable: this.#manager?.getAdSkippableState?.() === true,
        });
        return;
      case types.VOLUME_CHANGED:
        if (this.#muted && (this.#manager?.getVolume?.() ?? 0) > 0) {
          this.#muted = false;
          this.#emit("adunmute", this.#adDetail(ad));
        }
        return;
      default:
        break;
    }
    for (const [name, quartile] of QUARTILES) {
      if (event.type === types[name]) {
        this.#emit("adquartile", { ...this.#adDetail(ad), quartile });
        return;
      }
    }
    for (const [name, type] of SIMPLE_EVENTS) {
      if (event.type === types[name]) {
        this.#onSimpleEvent(type, event, ad);
        return;
      }
    }
  }

  #onSimpleEvent(type, event, ad) {
    const detail = this.#adDetail(ad);
    if (type === "admute") {
      this.#muted = true;
    }
    if (type === "adstart") {
      this.#ad = ad;
    }
    if (type === "adclick") {
      detail.clickThroughUrl = text(event.getAdData?.()?.clickThroughUrl);
    }
    this.#emit(type, detail);
  }

  #emit(type, detail) {
    this.dispatchEvent(new CustomEvent(type, { detail: { type, ...detail } }));
  }
}

export function attachImaAds(options) {
  return createImaAdsSession({ loadImaSdk, LuxImaAds, bridgeImaAds, probeAdLayering }, options);
}
