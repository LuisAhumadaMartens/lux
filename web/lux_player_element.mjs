import { CaptionLayer } from "./caption_layer.mjs";
import { LuxCaptions } from "./lux_captions.mjs";
import { LuxUi, LuxUiEffect, luxUiSectionNames } from "./lux_ui.mjs";
import { PresentationController } from "./presentation.mjs";
import { formatClock, resolveUiLocale, uiDirection, uiString } from "./ui_format.mjs";

export const FORWARDED_EVENTS = Object.freeze([
  "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled", "loadedmetadata",
  "loadeddata", "canplay", "canplaythrough", "playing", "waiting", "seeking", "seeked", "ended",
  "durationchange", "timeupdate", "play", "pause", "ratechange", "resize", "volumechange", "warning",
]);

export const PLAYBACK_RATES = Object.freeze([0.5, 0.75, 1, 1.25, 1.5, 2]);

export const DEFAULT_LABELS = Object.freeze({
  captions: "Captions",
  captionsOff: "Off",
  speed: "Speed",
  stats: "Statistics",
  stateLabel: "State",
  position: "Position",
  droppedFrames: "Dropped frames",
  bitrate: "Bitrate (kbit/s)",
  switches: "Rendition switches",
  display: "Display",
  cappedAt: "Capped at",
  capDisplay: "display",
  capDecode: "decode",
  capSetting: "setting",
  player: "Media player",
  pictureInPicture: "Picture in picture",
  rotateHint: "Rotate your device to landscape for the full picture",
});

const SETTING_DEFAULTS = Object.freeze({
  "ui.keyboard_shortcuts.enabled": true,
  "ui.spatial_navigation": "auto",
  "ui.fullscreen.mode": "auto",
  "ui.fullscreen.lock_orientation": "none",
  "ui.pip.enabled": true,
  "ui.pip.auto_enter": false,
});

const ICON_FILES = Object.freeze({
  "icon.play": "play.svg",
  "icon.pause": "pause.svg",
  "icon.volume_on": "volume_on.svg",
  "icon.volume_off": "volume_off.svg",
  "icon.volume_low": "volume_low.svg",
  "icon.mute": "volume_off.svg",
  "icon.fullscreen_enter": "fullscreen_enter.svg",
  "icon.fullscreen": "fullscreen_enter.svg",
  "icon.fullscreen_exit": "fullscreen_exit.svg",
  "icon.settings": "settings.svg",
  "icon.skip_ad": "skip_ad.svg",
  "icon.error": "error.svg",
  "icon.dot": "dot.svg",
  "icon.seek": "seek.svg",
  "icon.volume": "volume_on.svg",
  "icon.seek_back": "seek_back.svg",
  "icon.seek_forward": "seek_forward.svg",
  "icon.pip": "pip.svg",
  "icon.captions": "captions.svg",
  "icon.spinner": "spinner.svg",
});

const CHROME_ICONS = Object.freeze({
  captions: "icon.captions",
  stats: "icon.settings",
  pictureInPicture: "icon.pip",
});

const PRESENTATION_NAMES = Object.freeze({
  inline: "INLINE",
  fullscreen: "FULLSCREEN",
  picture_in_picture: "PICTURE_IN_PICTURE",
});

export function iconUrl(name) {
  const file = ICON_FILES[name] ?? ICON_FILES[`icon.${name}`];
  if (file === undefined) {
    throw new RangeError(`Unknown icon ${name}`);
  }
  return new URL(`./generated/icons/${file}`, import.meta.url).href;
}

const PART_NAMES = Object.freeze({
  play_pause: "play-button",
  mute: "mute-button",
  volume: "volume",
  seek_bar: "seek",
  settings: "settings-button",
  fullscreen: "fullscreen-button",
  skip_ad: "skip-ad-button",
});

const ARROW_DIRECTIONS = Object.freeze({ ArrowUp: 0, ArrowDown: 1, ArrowLeft: 2, ArrowRight: 3 });
const SCRUB_THRESHOLD_PX = 3;
const ACTIVITY_INTERVAL_MS = 100;
const SEEK_PAGE_STEPS = 6;

const STYLE = `
:host {
  display: block;
  position: relative;
  contain: content;
  color: var(--lux-color-text-primary);
  font-family: var(--lux-typography-font_family-ui);
  font-size: var(--lux-typography-font_size-body);
  line-height: var(--lux-typography-line_height-compact);
  background: var(--lux-color-surface-base);
}
:host([hidden]) {
  display: none;
}
.frame {
  display: block;
  position: static;
  inset: auto;
  width: 100%;
  height: 100%;
  max-width: none;
  max-height: none;
  margin: 0;
  padding: 0;
  border: 0;
  color: inherit;
  background: transparent;
  overflow: visible;
}
.frame[data-fullscreen="pseudo"] {
  position: fixed;
  inset: 0;
  width: 100vw;
  height: 100vh;
  height: 100dvh;
  box-sizing: border-box;
  padding: env(safe-area-inset-top) env(safe-area-inset-right) env(safe-area-inset-bottom) env(safe-area-inset-left);
  background: var(--lux-color-surface-base);
  overflow: hidden;
}
.frame::backdrop {
  background: var(--lux-color-surface-base);
}
.frame[data-fullscreen="pseudo"] .root {
  aspect-ratio: auto;
  height: 100%;
}
.rotate-hint {
  position: absolute;
  left: 50%;
  top: var(--lux-spacing-large);
  transform: translateX(-50%);
  max-width: calc(100% - var(--lux-spacing-large) * 2);
  padding: var(--lux-spacing-small) var(--lux-spacing-medium);
  border-radius: var(--lux-radius-medium);
  background: var(--lux-color-surface-scrim);
  text-align: center;
  z-index: var(--lux-layer-controls);
  pointer-events: none;
}
.root {
  position: relative;
  width: 100%;
  height: 100%;
  min-height: calc(var(--lux-target-minimum) * 4);
  aspect-ratio: 16 / 9;
  overflow: hidden;
  outline: none;
  touch-action: manipulation;
}
.root:focus-visible {
  outline: var(--lux-spacing-tight) solid var(--lux-player-focus-ring);
  outline-offset: calc(var(--lux-spacing-tight) * -1);
}
.surface {
  position: absolute;
  inset: 0;
  z-index: var(--lux-layer-video_surface);
}
video, canvas, .poster {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
  object-fit: contain;
}
.captions {
  position: absolute;
  inset: 0;
  z-index: var(--lux-layer-captions);
  pointer-events: none;
}
.overlay {
  position: absolute;
  inset: 0;
  z-index: var(--lux-layer-controls);
  pointer-events: none;
}
.overlay ::slotted(*) {
  pointer-events: auto;
}
.spinner {
  position: absolute;
  top: 50%;
  left: 50%;
  width: var(--lux-spacing-extra_large);
  height: var(--lux-spacing-extra_large);
  margin: calc(var(--lux-spacing-large) * -1) 0 0 calc(var(--lux-spacing-large) * -1);
  background: var(--lux-player-button-foreground);
  mask: var(--lux-icon) center / contain no-repeat;
  z-index: var(--lux-layer-controls);
}
[hidden] {
  display: none !important;
}
.error {
  position: absolute;
  inset: 0;
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  gap: var(--lux-spacing-small);
  padding: var(--lux-spacing-large);
  text-align: center;
  background: var(--lux-color-surface-scrim);
  z-index: var(--lux-layer-controls);
}
.error-title {
  font-size: var(--lux-typography-font_size-title);
  font-weight: var(--lux-typography-font_weight-bold);
}
.controls {
  position: absolute;
  left: 0;
  right: 0;
  bottom: 0;
  z-index: var(--lux-layer-controls);
  display: flex;
  flex-direction: column;
  gap: var(--lux-spacing-small);
  padding: var(--lux-spacing-medium);
  background: var(--lux-color-surface-scrim);
  opacity: 1;
  visibility: visible;
  transition: opacity var(--lux-motion-duration-medium) var(--lux-motion-easing-standard);
}
.root[data-pip-suspended] .captions {
  display: none;
}
.root[data-controls="hidden"] .controls {
  opacity: 0;
  visibility: hidden;
  transition: opacity var(--lux-motion-duration-medium) var(--lux-motion-easing-standard),
    visibility 0s linear var(--lux-motion-duration-medium);
}
@media (prefers-reduced-motion: reduce) {
  .controls, .root[data-controls="hidden"] .controls {
    transition: none;
  }
}
.bar {
  display: flex;
  align-items: center;
  gap: var(--lux-spacing-small);
}
.leading, .trailing, .custom, .progress {
  display: flex;
  align-items: center;
  gap: var(--lux-spacing-small);
}
.progress {
  display: block;
}
.spacer {
  flex: 1;
}
.ad-band {
  position: absolute;
  top: var(--lux-spacing-medium);
  right: var(--lux-spacing-medium);
  z-index: var(--lux-layer-controls);
  display: flex;
  gap: var(--lux-spacing-medium);
  padding: var(--lux-spacing-small) var(--lux-spacing-medium);
  border-radius: var(--lux-radius-medium);
  background: var(--lux-color-surface-scrim);
  pointer-events: none;
}
button {
  position: relative;
  min-width: var(--lux-target-minimum);
  min-height: var(--lux-target-minimum);
  padding: 0 var(--lux-spacing-small);
  display: inline-flex;
  align-items: center;
  justify-content: center;
  gap: var(--lux-spacing-tight);
  border: 0;
  border-radius: var(--lux-player-button-radius);
  color: var(--lux-player-button-foreground);
  background: var(--lux-player-button-background);
  font: inherit;
  cursor: pointer;
}
button:hover {
  color: var(--lux-player-button-foreground-hover);
  background: var(--lux-player-button-background-hover);
}
button:active, button[aria-pressed="true"], button[aria-expanded="true"] {
  color: var(--lux-player-button-foreground-pressed);
  background: var(--lux-player-button-background-pressed);
}
button:disabled {
  color: var(--lux-player-button-foreground-disabled);
  background: var(--lux-player-button-background-disabled);
  opacity: var(--lux-opacity-disabled);
  cursor: default;
}
button:focus-visible, input:focus-visible {
  outline: var(--lux-spacing-tight) solid var(--lux-player-focus-ring);
  outline-offset: var(--lux-spacing-tight);
}
.icon {
  display: inline-block;
  width: var(--lux-spacing-large);
  height: var(--lux-spacing-large);
  background: currentcolor;
  mask: var(--lux-icon) center / contain no-repeat;
}
.time {
  min-width: calc(var(--lux-target-minimum) * 2);
  font-variant-numeric: tabular-nums;
  color: var(--lux-color-text-secondary);
}
.seekbar {
  position: relative;
  height: var(--lux-target-minimum);
  display: flex;
  align-items: center;
  touch-action: none;
  cursor: pointer;
}
.seekbar input[type="range"] {
  pointer-events: none;
}
.track {
  position: absolute;
  left: 0;
  right: 0;
  height: var(--lux-spacing-small);
  border-radius: var(--lux-radius-pill);
  background: var(--lux-player-seekbar-track);
  overflow: hidden;
}
.buffered, .played, .marker {
  position: absolute;
  top: 0;
  bottom: 0;
}
.buffered {
  background: var(--lux-color-text-disabled);
}
.played {
  left: 0;
  background: var(--lux-player-seekbar-played);
}
.marker {
  width: var(--lux-spacing-tight);
  background: var(--lux-color-text-primary);
}
input[type="range"] {
  position: relative;
  width: 100%;
  height: var(--lux-target-minimum);
  margin: 0;
  padding: 0;
  background: transparent;
  appearance: none;
  accent-color: var(--lux-player-seekbar-played);
  cursor: pointer;
}
input[type="range"]::-webkit-slider-runnable-track {
  background: transparent;
}
input[type="range"]::-moz-range-track {
  background: transparent;
}
.volume {
  width: calc(var(--lux-target-minimum) * 2);
}
.menu, .chrome-menu {
  position: absolute;
  right: var(--lux-spacing-medium);
  bottom: calc(var(--lux-target-minimum) * 2 + var(--lux-spacing-large));
  z-index: var(--lux-layer-controls);
  min-width: calc(var(--lux-target-minimum) * 3);
  margin: 0;
  padding: var(--lux-spacing-small);
  list-style: none;
  border-radius: var(--lux-radius-medium);
  background: var(--lux-color-surface-overlay);
  box-shadow: var(--lux-elevation-panel);
}
.menu ul {
  margin: 0;
  padding: 0;
  list-style: none;
}
.menu-back {
  width: 100%;
  justify-content: flex-start;
  margin-bottom: var(--lux-spacing-tight);
  background: transparent;
}
.menu [role^="menuitem"], .chrome-menu [role^="menuitem"] {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: var(--lux-spacing-medium);
  min-height: var(--lux-target-minimum);
  padding: 0 var(--lux-spacing-medium);
  border-radius: var(--lux-radius-small);
  cursor: pointer;
}
.menu [role^="menuitem"]:hover, .chrome-menu [role^="menuitem"]:hover, .menu [data-highlighted] {
  background: var(--lux-color-control-hover);
}
.menu [role^="menuitem"]:focus-visible, .chrome-menu [role^="menuitem"]:focus-visible {
  outline: var(--lux-spacing-tight) solid var(--lux-player-focus-ring);
  outline-offset: calc(var(--lux-spacing-tight) * -1);
}
.menu [aria-checked="true"], .chrome-menu [aria-checked="true"] {
  font-weight: var(--lux-typography-font_weight-bold);
}
.menu [aria-haspopup="menu"]::after {
  content: "\\203A";
}
.stats {
  position: absolute;
  top: var(--lux-spacing-medium);
  left: var(--lux-spacing-medium);
  z-index: var(--lux-layer-controls);
  margin: 0;
  padding: var(--lux-spacing-small) var(--lux-spacing-medium);
  display: grid;
  grid-template-columns: auto auto;
  gap: var(--lux-spacing-tight) var(--lux-spacing-medium);
  border-radius: var(--lux-radius-medium);
  background: var(--lux-color-surface-scrim);
  font-size: var(--lux-typography-font_size-caption);
  pointer-events: none;
}
.stats dt {
  color: var(--lux-color-text-secondary);
}
.stats dd {
  margin: 0;
  font-variant-numeric: tabular-nums;
}
.sr-only {
  position: absolute;
  width: 1px;
  height: 1px;
  margin: -1px;
  overflow: hidden;
  clip-path: inset(50%);
  white-space: nowrap;
}
`;
function element(tag, properties = {}, children = []) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(properties)) {
    if (name === "class") {
      node.className = value;
    } else if (name === "part") {
      node.setAttribute("part", value);
    } else if (name === "text") {
      node.textContent = value;
    } else {
      node.setAttribute(name, value);
    }
  }
  node.append(...children);
  return node;
}

function iconNode() {
  return element("span", { class: "icon", "aria-hidden": "true" });
}

function setIcon(node, token) {
  const file = ICON_FILES[token];
  if (file === undefined) {
    node.hidden = true;
    node.style.removeProperty("--lux-icon");
    return false;
  }
  node.hidden = false;
  node.style.setProperty("--lux-icon", `url("${iconUrl(token)}")`);
  return true;
}

const CAPTION_KINDS = new Set([0, 1, "subtitles", "captions"]);
const MODE_SHOWING = 2;
const MODE_DISABLED = 0;

function isShowing(track) {
  return track.mode === MODE_SHOWING || track.mode === "showing";
}

function setTrackMode(track, showing) {
  if (typeof track.mode === "string") {
    track.mode = showing ? "showing" : "disabled";
  } else {
    track.mode = showing ? MODE_SHOWING : MODE_DISABLED;
  }
}

function errorCategory(code) {
  const group = Math.floor(Number(code) / 1000);
  return group === 1 ? "network" : group === 4 ? "decode" : "other";
}

function clamp(value, low, high) {
  return Math.min(Math.max(value, low), high);
}

function percent(value, total) {
  return total > 0 ? clamp((value / total) * 100, 0, 100) : 0;
}

function defaultUiFactory(player, options) {
  return LuxUi.create(player, options);
}

function defaultCaptionsFactory(player) {
  return LuxCaptions.create(player);
}

export class LuxPlayerElement extends HTMLElement {
  static observedAttributes = ["src", "autoplay", "muted", "controls", "poster", "lang"];

  #player = null;
  #fault = null;
  #listeners = [];
  #ui = null;
  #uiFactory = defaultUiFactory;
  #captionsFactory = defaultCaptionsFactory;
  #captionLayer = null;
  #uiRtl = false;
  #layout = "desktop";
  #sections = {};
  #root = null;
  #parts = {};
  #controlNodes = new Map();
  #connected = false;
  #cueMarkers = [];
  #statsExtras = {};
  #labels = { ...DEFAULT_LABELS };
  #statsOn = false;
  #chromeMenu = null;
  #announced = 0;
  #playheadFrame = null;
  #pointer = null;
  #lastActivity = Number.NEGATIVE_INFINITY;
  #frame = null;
  #presentationController = null;
  #menuKey = "";
  #menuHighlight = -1;
  #menuWasOpen = false;
  #frameListener = (event) => this.#applyFrame(event.detail);
  #effectListener = (event) => this.#onEffect(event.detail);
  #tick = () => {
    this.#playheadFrame = null;
    this.#paintSeek();
    this.#syncPlayheadLoop();
  };

  constructor() {
    super();
    this.#build();
  }

  connectedCallback() {
    this.#connected = true;
    this.#presentationController.refresh();
    this.#applyLanguage();
    this.#syncPlayheadLoop();
    this.#render();
  }

  disconnectedCallback() {
    this.#connected = false;
    this.#presentationController.release();
    this.#syncPlayheadLoop();
    this.#syncCaptions();
  }

  attributeChangedCallback(name, previous, value) {
    if (previous === value) {
      return;
    }
    if (name === "src") {
      this.#applySource();
    } else if (name === "autoplay") {
      this.#applyFlag("autoplay", this.hasAttribute("autoplay"));
    } else if (name === "muted") {
      this.#applyFlag("muted", this.hasAttribute("muted"));
    } else if (name === "lang") {
      this.#applyLanguage();
      if (this.#ui !== null && this.#uiRtl !== (uiDirection(this.#locale()) === "rtl")) {
        this.#recreateUi();
      }
    } else if (name === "poster") {
      this.#updatePoster();
    }
    this.#render();
  }

  get player() {
    return this.#player;
  }

  set player(value) {
    this.attachPlayer(value);
  }

  get uiFactory() {
    return this.#uiFactory;
  }

  set uiFactory(value) {
    this.#uiFactory = typeof value === "function" ? value : defaultUiFactory;
    if (this.#player !== null) {
      this.#recreateUi();
    }
  }

  get captionsFactory() {
    return this.#captionsFactory;
  }

  set captionsFactory(value) {
    this.#captionsFactory = typeof value === "function" ? value : defaultCaptionsFactory;
    if (this.#player !== null && this.#ui !== null) {
      this.#disposeCaptionLayer();
      this.#createCaptionLayer();
      this.#render();
    }
  }

  get captionLayer() {
    return this.#captionLayer;
  }

  get fullscreenMode() {
    return this.#presentationController.fullscreenMode;
  }

  requestFullscreen(options) {
    return this.#presentationController.enterFullscreen(options);
  }

  exitFullscreen() {
    return this.#presentationController.exitFullscreen();
  }

  get ui() {
    return this.#ui;
  }

  get videoElement() {
    return this.#parts.video;
  }

  get canvasElement() {
    return this.#parts.canvas;
  }

  get src() {
    return this.getAttribute("src") ?? "";
  }

  set src(value) {
    this.setAttribute("src", String(value));
  }

  get poster() {
    return this.getAttribute("poster") ?? "";
  }

  set poster(value) {
    this.setAttribute("poster", String(value));
  }

  get controls() {
    return this.hasAttribute("controls");
  }

  set controls(value) {
    this.toggleAttribute("controls", Boolean(value));
  }

  get autoplay() {
    return this.hasAttribute("autoplay");
  }

  set autoplay(value) {
    this.toggleAttribute("autoplay", Boolean(value));
  }

  get muted() {
    return this.#player === null ? this.hasAttribute("muted") : this.#player.muted;
  }

  set muted(value) {
    this.toggleAttribute("muted", Boolean(value));
    this.#applyFlag("muted", Boolean(value));
  }

  get paused() {
    return this.#player === null ? true : this.#player.paused;
  }

  get currentTime() {
    return this.#player === null ? 0 : this.#player.currentTime;
  }

  set currentTime(value) {
    if (this.#player !== null) {
      this.#player.currentTime = value;
    }
  }

  get duration() {
    return this.#player === null ? Number.NaN : this.#player.duration;
  }

  get volume() {
    return this.#player === null ? 1 : this.#player.volume;
  }

  set volume(value) {
    if (this.#player !== null) {
      this.#player.volume = value;
    }
  }

  get cueMarkers() {
    return this.#cueMarkers;
  }

  set cueMarkers(value) {
    this.#cueMarkers = Array.isArray(value) ? value.filter((time) => Number.isFinite(time) && time >= 0) : [];
    this.#renderMarkers();
  }

  get statsExtras() {
    return this.#statsExtras;
  }

  set statsExtras(value) {
    this.#statsExtras = value !== null && typeof value === "object" ? { ...value } : {};
    this.#renderStats();
  }

  get labels() {
    return this.#labels;
  }

  set labels(value) {
    this.#labels = { ...DEFAULT_LABELS, ...(value ?? {}) };
    this.#render();
  }

  get statsVisible() {
    return this.#statsOn;
  }

  set statsVisible(value) {
    this.#statsOn = Boolean(value);
    this.#renderStats();
    this.#renderChrome();
  }

  play() {
    return this.#player === null ? Promise.reject(new DOMException("No player is attached", "InvalidStateError")) : this.#player.play();
  }

  pause() {
    this.#player?.pause();
  }

  attachPlayer(player) {
    if (player === this.#player) {
      return;
    }
    this.detachPlayer();
    if (player === null || player === undefined) {
      return;
    }
    this.#player = player;
    for (const type of FORWARDED_EVENTS) {
      const listener = (event) => {
        this.dispatchEvent(new CustomEvent(type, { detail: event.detail }));
        this.#onPlayerEvent(type, event);
      };
      player.addEventListener(type, listener);
      this.#listeners.push([type, listener]);
    }
    if (this.hasAttribute("autoplay")) {
      this.#applyFlag("autoplay", true);
    }
    if (this.hasAttribute("muted")) {
      this.#applyFlag("muted", true);
    }
    this.#createUi();
    this.#applySource();
    this.#render();
  }

  detachPlayer() {
    if (this.#player !== null) {
      for (const [type, listener] of this.#listeners) {
        this.#player.removeEventListener(type, listener);
      }
    }
    this.#disposeUi();
    this.#listeners = [];
    this.#player = null;
    this.#fault = null;
    this.#chromeMenu = null;
    this.#render();
  }

  showControls() {
    this.#send("SHOW_CONTROLS");
  }

  #setting(key) {
    if (this.#player !== null && typeof this.#player.getSetting === "function") {
      try {
        const value = this.#player.getSetting(key);
        if (value !== undefined && value !== null) {
          return value;
        }
      } catch {
        return SETTING_DEFAULTS[key];
      }
    }
    return SETTING_DEFAULTS[key];
  }

  #locale() {
    return resolveUiLocale(this.getAttribute("lang") ?? globalThis.navigator?.language ?? "en");
  }

  #text(key, args = {}) {
    try {
      return uiString(key, args, this.#locale());
    } catch {
      return key;
    }
  }

  #applyLanguage() {
    if (this.#root !== null) {
      this.#root.setAttribute("dir", uiDirection(this.#locale()));
    }
  }

  #applySource() {
    if (this.#player === null) {
      return;
    }
    const source = this.getAttribute("src");
    if (source !== null && source !== "" && this.#player.src !== source) {
      this.#player.src = source;
    }
  }

  #applyFlag(name, value) {
    if (this.#player !== null && this.#player[name] !== value) {
      this.#player[name] = value;
    }
  }

  #updatePoster() {
    const poster = this.getAttribute("poster");
    const image = this.#parts.poster;
    if (poster === null || poster === "") {
      image.removeAttribute("src");
      image.hidden = true;
    } else {
      image.src = poster;
      image.hidden = this.#posterHidden();
    }
  }

  #posterHidden() {
    const phase = this.#sections.modes?.phase;
    return this.poster === "" || (phase !== undefined && phase !== "idle" && phase !== "loading");
  }

  #resolveLayout() {
    const mode = this.#setting("ui.spatial_navigation");
    const matches = (query) => globalThis.matchMedia?.(query).matches === true;
    if (mode === "on") {
      return "tv";
    }
    if (matches("(pointer: coarse)")) {
      return "mobile";
    }
    if (mode !== "off" && matches("(any-pointer: none)")) {
      return "tv";
    }
    return "desktop";
  }

  #createUi() {
    if (this.#player === null || this.#ui !== null) {
      return;
    }
    const layout = this.#resolveLayout();
    const rtl = uiDirection(this.#locale()) === "rtl";
    let ui;
    try {
      ui = this.#uiFactory(this.#player, { layout, rtl });
    } catch (error) {
      this.#reportUiError(error);
      return;
    }
    this.#ui = ui;
    this.#layout = layout;
    this.#uiRtl = rtl;
    this.#sections = {};
    this.#announced = 0;
    ui.addEventListener("frame", this.#frameListener);
    ui.addEventListener("effect", this.#effectListener);
    this.#presentationController.attach();
    this.#root.setAttribute("data-layout", layout);
    this.#createCaptionLayer();
    this.#applyFrame(ui.takeFrame());
  }

  #createCaptionLayer() {
    if (this.#player === null || this.#captionLayer !== null) {
      return;
    }
    let source;
    try {
      source = this.#captionsFactory(this.#player);
    } catch {
      return;
    }
    if (source === null || source === undefined) {
      return;
    }
    this.#captionLayer = new CaptionLayer(this.#parts.captions, { source });
    this.#syncCaptions();
  }

  #disposeCaptionLayer() {
    const layer = this.#captionLayer;
    if (layer === null) {
      return;
    }
    this.#captionLayer = null;
    layer.dispose();
  }

  #syncCaptions() {
    const layer = this.#captionLayer;
    if (layer === null) {
      return;
    }
    const modes = this.#sections.modes;
    const suspended = modes !== undefined && modes.pip.suspended;
    const showing = this.#connected && !suspended && this.#textTracks().some(isShowing);
    layer.setShowing(showing);
    if (!showing) {
      return;
    }
    const chrome = modes !== undefined && modes.chrome_visible && !this.#parts.controls.hidden;
    const top = chrome
      ? this.#parts.controls.getBoundingClientRect().top - this.#parts.captions.getBoundingClientRect().top
      : null;
    layer.setControlsTop(top);
  }

  #disposeUi() {
    const ui = this.#ui;
    if (ui === null) {
      return;
    }
    this.#ui = null;
    this.#disposeCaptionLayer();
    ui.removeEventListener("frame", this.#frameListener);
    ui.removeEventListener("effect", this.#effectListener);
    this.#presentationController.detach();
    if (this.#playheadFrame !== null) {
      globalThis.cancelAnimationFrame?.(this.#playheadFrame);
      this.#playheadFrame = null;
    }
    this.#pointer = null;
    try {
      ui.dispose();
    } catch {
      this.#sections = {};
    }
    this.#sections = {};
    for (const entry of this.#controlNodes.values()) {
      entry.node.remove();
    }
    this.#controlNodes.clear();
    this.#menuKey = "";
    this.#menuHighlight = -1;
    this.#menuWasOpen = false;
    this.#root.removeAttribute("data-layout");
    this.#root.removeAttribute("data-phase");
    this.#root.removeAttribute("data-pip-suspended");
    this.#root.setAttribute("data-controls", "visible");
    this.#renderModes();
    this.#renderMenu();
  }

  #recreateUi() {
    this.#disposeUi();
    this.#createUi();
    this.#render();
  }

  #reportUiError(error) {
    this.dispatchEvent(new CustomEvent("uierror", { detail: { error } }));
  }

  #send(kind, options) {
    const ui = this.#ui;
    if (ui === null) {
      return;
    }
    try {
      ui.dispatch(kind, options);
    } catch (error) {
      this.#reportUiError(error);
    }
  }

  #sendKey(event) {
    const ui = this.#ui;
    if (ui === null) {
      return false;
    }
    try {
      return ui.dispatchKey(event) === true;
    } catch (error) {
      this.#reportUiError(error);
      return false;
    }
  }

  #build() {
    const shadow = this.attachShadow({ mode: "open" });
    const sheet = element("style", { text: STYLE });
    const video = element("video", { part: "video", playsinline: "", "webkit-playsinline": "", disablepictureinpicture: "" });
    video.playsInline = true;
    video.controls = false;
    const canvas = element("canvas", { part: "canvas", hidden: "" });
    const poster = element("img", { part: "poster", class: "poster", alt: "", hidden: "" });
    const surface = element("div", { part: "surface", class: "surface" }, [video, canvas, poster]);
    const captions = element("div", { part: "captions", class: "captions" }, [element("slot", { name: "captions" })]);
    const overlay = element("div", { part: "overlay", class: "overlay" }, [element("slot", { name: "overlay" })]);
    const spinnerIcon = element("div", { part: "spinner", class: "spinner", role: "status", hidden: "" });
    setIcon(spinnerIcon, "icon.spinner");
    const errorTitle = element("div", { class: "error-title" });
    const errorMessage = element("div", { class: "error-message" });
    const error = element("div", { part: "error", class: "error", role: "alert", hidden: "" }, [errorTitle, errorMessage]);
    const adBand = element("div", { part: "ad-band", class: "ad-band", hidden: "" });
    const stats = element("dl", { part: "stats", class: "stats", hidden: "" });

    const time = element("span", { part: "time", class: "time" });
    const captionsButton = element("button", {
      part: "button captions-button", type: "button", "data-chrome": "captions", "aria-haspopup": "menu", "aria-expanded": "false", hidden: "",
    }, [iconNode()]);
    const speedButton = element("button", {
      part: "button speed-button", type: "button", "data-chrome": "speed", "aria-haspopup": "menu", "aria-expanded": "false",
    });
    const statsButton = element("button", {
      part: "button stats-button", type: "button", "data-chrome": "stats", "aria-pressed": "false",
    }, [iconNode()]);
    const pipButton = element("button", {
      part: "button pip-button", type: "button", "data-chrome": "pip", "aria-pressed": "false", hidden: "",
    }, [iconNode()]);
    const custom = element("div", { class: "custom" }, [captionsButton, speedButton, statsButton, pipButton]);

    const buffered = element("div", { class: "buffers" });
    const played = element("div", { part: "seekbar-played", class: "played" });
    const markers = element("div", { class: "markers" });
    const track = element("div", { part: "seekbar-track", class: "track" }, [buffered, played, markers]);
    const seek = element("input", {
      part: "seek", type: "range", min: "0", max: "1", step: "0.01", value: "0", "data-control": "seek_bar", disabled: "",
    });
    const seekbar = element("div", { part: "seekbar", class: "seekbar", dir: "ltr" }, [track, seek]);

    const progress = element("div", { class: "progress" });
    const leading = element("div", { class: "leading" });
    const trailing = element("div", { class: "trailing" });
    const bar = element("div", { part: "bar", class: "bar", dir: "ltr" }, [leading, time, element("span", { class: "spacer" }), custom, trailing]);
    const controls = element("div", { part: "controls", class: "controls", role: "group" }, [progress, bar]);
    const menuList = element("ul", { role: "menu" });
    const menu = element("div", { part: "menu", class: "menu", hidden: "" }, [menuList]);
    const chromeMenu = element("ul", { part: "chrome-menu", class: "chrome-menu", role: "menu", hidden: "" });
    const politeLive = element("div", { class: "sr-only", role: "status", "aria-live": "polite" });
    const assertiveLive = element("div", { class: "sr-only", "aria-live": "assertive", "aria-atomic": "true" });

    const rotateHint = element("div", { part: "rotate-hint", class: "rotate-hint", role: "status", hidden: "" });
    const root = element("div", { part: "root", class: "root", tabindex: "0", role: "group", "data-controls": "visible" }, [
      surface, captions, overlay, spinnerIcon, error, adBand, stats, rotateHint, controls, menu, chromeMenu, politeLive, assertiveLive,
    ]);
    const frame = element("dialog", { part: "frame", class: "frame", role: "presentation" }, [root]);
    shadow.append(sheet, frame);
    this.#root = root;
    this.#frame = frame;
    this.#parts = {
      video, canvas, poster, captions, spinner: spinnerIcon, error, errorTitle, errorMessage, adBand, stats, statsButton, captionsButton,
      speedButton, pipButton, rotateHint, buffered, played, markers, seek, seekbar, track, controls, menu, menuList, chromeMenu, politeLive,
      assertiveLive, bar, progress, leading, trailing, time, custom,
    };

    root.addEventListener("pointermove", (event) => this.#onPointerMove(event));
    controls.addEventListener("pointerenter", (event) => this.#onPointerEnter(event, "POINTER_ENTERED"));
    controls.addEventListener("pointerleave", (event) => this.#onPointerEnter(event, "POINTER_LEFT"));
    root.addEventListener("keydown", (event) => this.#onKeyDown(event));
    root.addEventListener("focusin", (event) => this.#onFocusIn(event));
    surface.addEventListener("click", () => this.#onSurfaceClick());
    seekbar.addEventListener("pointerdown", (event) => this.#onSeekPointerDown(event));
    seekbar.addEventListener("pointermove", (event) => this.#onSeekPointerMove(event));
    seekbar.addEventListener("pointerup", (event) => this.#onSeekPointerUp(event));
    seekbar.addEventListener("pointercancel", () => this.#onSeekPointerCancel());
    seek.addEventListener("input", () => this.#send("SEEK_TO_FRACTION", { value: clamp(Number(seek.value), 0, 1) }));
    this.#presentationController = new PresentationController({
      host: this,
      frame,
      video,
      setting: (key) => this.#setting(key),
      adActive: () => this.#sections.modes?.ad.active === true,
      videoVisible: () => !video.hidden,
      requestElement: (options) => this.#requestNativeFullscreen(options),
      report: (presentation) => this.#reportPresentation(presentation),
      emit: (type, detail) => this.dispatchEvent(new CustomEvent(type, { detail })),
      intent: (kind) => this.#send(kind),
      hint: (visible) => {
        rotateHint.hidden = !visible;
        rotateHint.textContent = visible ? this.#labels.rotateHint : "";
      },
    });
    captionsButton.addEventListener("click", () => this.#toggleChromeMenu("captions"));
    pipButton.addEventListener("click", () => this.#send("TOGGLE_PIP"));
    speedButton.addEventListener("click", () => this.#toggleChromeMenu("speed"));
    statsButton.addEventListener("click", () => {
      this.#statsOn = !this.#statsOn;
      this.#renderStats();
      this.#renderChrome();
    });
    menu.addEventListener("click", (event) => this.#onMenuClick(event));
    chromeMenu.addEventListener("click", (event) => {
      const item = event.target.closest?.("[role='menuitemradio']");
      if (item !== null && item !== undefined) {
        this.#chooseChromeItem(item);
      }
    });
    this.#applyLanguage();
    this.#updatePoster();
    this.#renderChrome();
  }

  #onPlayerEvent(type, event) {
    if (type === "error" && this.#player?.faulted === true) {
      this.#fault = event.detail.error;
      this.#render();
      return;
    }
    if (type === "timeupdate" || type === "progress") {
      if (this.#statsOn) {
        this.#renderStats();
      }
      return;
    }
    this.#renderChrome();
    this.#renderStats();
  }

  #applyFrame(frame) {
    const ui = this.#ui;
    if (ui === null || frame === null || frame === undefined) {
      return;
    }
    const dirty = new Set();
    luxUiSectionNames.forEach((name, index) => {
      if (((frame.changed >> index) & 1) === 1) {
        this.#sections[name] = ui.section(name);
        dirty.add(name);
      }
    });
    this.#applySections(dirty);
  }

  #applySections(dirty) {
    if (dirty.size === 0) {
      return;
    }
    if (dirty.has("modes")) {
      this.#renderModes();
      this.#syncCaptions();
    }
    if (dirty.has("controls")) {
      this.#renderControls();
    }
    if (dirty.has("seek_bar") || dirty.has("controls") || dirty.has("modes")) {
      this.#renderSeek();
    }
    if (dirty.has("menu") || dirty.has("controls")) {
      this.#renderMenu();
    }
    if (dirty.has("focus") || dirty.has("menu") || dirty.has("controls")) {
      this.#applyFocus();
    }
    if (dirty.has("announcements")) {
      this.#renderAnnouncements();
    }
    this.#renderStats();
    this.#syncPlayheadLoop();
  }

  #renderModes() {
    const parts = this.#parts;
    const modes = this.#sections.modes;
    if (modes === undefined || this.#fault !== null) {
      parts.spinner.hidden = true;
      parts.adBand.hidden = true;
      this.#renderFailure(this.#fault === null ? null : { code: this.#fault.luxCode });
      this.#updatePoster();
      return;
    }
    const suspended = modes.pip.suspended;
    const visible = modes.chrome_visible && !suspended;
    this.#root.setAttribute("data-controls", visible ? "visible" : "hidden");
    this.#root.setAttribute("data-phase", modes.phase);
    this.#root.setAttribute("data-layout", modes.layout);
    this.#root.setAttribute("data-presentation", modes.presentation);
    this.#root.toggleAttribute("data-pip-suspended", suspended);
    this.#root.toggleAttribute("data-ad", modes.ad.active);
    if (!visible && this.#chromeMenu !== null) {
      this.#closeChromeMenu(false);
    }
    parts.spinner.hidden = !modes.spinner;
    parts.spinner.setAttribute("aria-busy", String(modes.spinner));
    this.#renderFailure(modes.error);
    this.#renderAdBand(modes.ad);
    this.#updatePoster();
  }

  #renderFailure(failure) {
    const parts = this.#parts;
    parts.error.hidden = failure === null;
    if (failure !== null) {
      parts.errorTitle.textContent = this.#text("error.title");
      parts.errorMessage.textContent = this.#text("error.message", {
        category: errorCategory(failure.code), code: failure.code,
      });
    }
  }

  #renderAdBand(ad) {
    const band = this.#parts.adBand;
    band.hidden = !ad.active;
    if (!ad.active) {
      band.replaceChildren();
      return;
    }
    const entries = [];
    if (ad.show_pod_position && ad.pod_size > 0) {
      entries.push(this.#text("ad.pod_position", { index: ad.pod_index, count: ad.pod_size }));
    }
    if (ad.show_countdown && ad.skip === "waiting") {
      entries.push(this.#text("ad.countdown", { seconds: ad.countdown_seconds }));
    }
    band.replaceChildren(...entries.map((text) => element("span", { text })));
  }

  #createControl(item) {
    const partName = PART_NAMES[item.name] ?? (item.kind === "custom" ? "custom-button" : `${item.name.replaceAll("_", "-")}-button`);
    if (item.name === "seek_bar") {
      return { node: this.#parts.seekbar, input: this.#parts.seek, kind: "seek" };
    }
    if (item.kind === "slider") {
      const input = element("input", {
        part: partName, class: "volume", type: "range", min: "0", max: "1", step: "any", "data-control": item.name,
      });
      input.addEventListener("input", () => {
        this.#send("SET_VOLUME", { value: clamp(Number(input.value), 0, 1) });
      });
      return { node: input, input, kind: "slider" };
    }
    const icon = iconNode();
    const label = element("span", { class: "label" });
    const button = element("button", {
      part: item.kind === "custom" ? "button custom-button" : `button ${partName}`,
      type: "button",
      "data-control": item.name,
    }, [icon, label]);
    button.addEventListener("click", () => {
      this.#send(item.kind === "custom" ? "ACTIVATE_CUSTOM" : "ACTIVATE", { argument: item.control_id });
    });
    return { node: button, icon, label, kind: "button" };
  }

  #updateControl(entry, item) {
    const node = entry.node;
    const label = this.#text(item.label_key);
    node.hidden = !item.visible || (item.name === "fullscreen" && this.#presentationController.fullscreenMode === null);
    node.setAttribute("data-control-id", String(item.control_id));
    const labelled = entry.input ?? node;
    labelled.setAttribute("data-control-id", String(item.control_id));
    labelled.setAttribute("aria-label", label);
    if (entry.kind === "button") {
      node.disabled = !item.enabled;
      const known = setIcon(entry.icon, item.icon_token);
      entry.label.textContent = known && item.kind !== "custom" && item.name !== "skip_ad" ? "" : label;
      if (item.pressed === null) {
        node.removeAttribute("aria-pressed");
      } else {
        node.setAttribute("aria-pressed", String(item.pressed));
      }
      if (item.expanded === null) {
        node.removeAttribute("aria-expanded");
        node.removeAttribute("aria-haspopup");
      } else {
        node.setAttribute("aria-expanded", String(item.expanded));
        node.setAttribute("aria-haspopup", "menu");
      }
      return;
    }
    entry.input.disabled = !item.enabled;
    if (entry.kind === "slider") {
      entry.input.min = String(item.value_min ?? 0);
      entry.input.max = String(item.value_max ?? 1);
      entry.input.value = String(item.value_now ?? 0);
    }
    if (item.value_text === undefined) {
      entry.input.removeAttribute("aria-valuetext");
    } else {
      entry.input.setAttribute("aria-valuetext", this.#text(item.value_text.key, item.value_text.args));
    }
  }

  #renderControls() {
    const parts = this.#parts;
    const items = this.#sections.controls?.items ?? [];
    const containers = { progress: parts.progress, leading: parts.leading, trailing: parts.trailing };
    const placed = { progress: [], leading: [], trailing: [] };
    const seen = new Set();
    for (const item of items) {
      seen.add(item.name);
      let entry = this.#controlNodes.get(item.name);
      if (entry === undefined) {
        entry = this.#createControl(item);
        this.#controlNodes.set(item.name, entry);
      }
      this.#updateControl(entry, item);
      placed[item.slot]?.push(entry.node);
    }
    for (const [name, entry] of this.#controlNodes) {
      if (!seen.has(name)) {
        entry.node.remove();
        this.#controlNodes.delete(name);
      }
    }
    for (const [slot, nodes] of Object.entries(placed)) {
      nodes.forEach((node, index) => {
        if (containers[slot].children[index] !== node) {
          containers[slot].insertBefore(node, containers[slot].children[index] ?? null);
        }
      });
    }
  }

  #seekWindow() {
    const bar = this.#sections.seek_bar;
    if (bar === undefined) {
      return null;
    }
    const [start, end] = bar.window_us;
    return { bar, start, end: Math.max(end, start), length: Math.max(end - start, 0) };
  }

  #renderSeek() {
    const range = this.#seekWindow();
    const parts = this.#parts;
    if (range === null) {
      parts.buffered.replaceChildren();
      parts.markers.replaceChildren();
      parts.played.style.width = "0%";
      parts.time.textContent = "";
      return;
    }
    parts.buffered.replaceChildren(...range.bar.buffered_us.map(([from, to]) => {
      const node = element("div", { part: "seekbar-buffered", class: "buffered" });
      node.style.left = `${percent(from - range.start, range.length)}%`;
      node.style.width = `${percent(Math.min(to, range.end) - Math.max(from, range.start), range.length)}%`;
      return node;
    }));
    this.#renderMarkers();
    this.#paintSeek();
  }

  #renderMarkers() {
    const range = this.#seekWindow();
    if (range === null) {
      this.#parts.markers.replaceChildren();
      return;
    }
    const startSeconds = range.start / 1e6;
    const lengthSeconds = range.length / 1e6;
    this.#parts.markers.replaceChildren(...this.#cueMarkers
      .filter((time) => time >= startSeconds && time <= range.end / 1e6)
      .map((time) => {
        const node = element("div", { part: "seekbar-marker", class: "marker" });
        node.style.left = `${percent(time - startSeconds, lengthSeconds)}%`;
        return node;
      }));
  }

  #paintSeek() {
    const range = this.#seekWindow();
    const ui = this.#ui;
    if (range === null || ui === null) {
      return;
    }
    const { bar } = range;
    let position;
    if (bar.scrub !== null) {
      position = bar.scrub.position_us;
    } else {
      const rate = bar.playhead.rate;
      position = bar.playhead.position_us + (rate === 0 ? 0 : (ui.now() - bar.playhead.anchor_us) * rate);
    }
    position = clamp(position, range.start, range.end);
    const fraction = range.length > 0 ? (position - range.start) / range.length : 0;
    const parts = this.#parts;
    parts.played.style.width = `${fraction * 100}%`;
    parts.seek.value = String(fraction);
    const seconds = (position - range.start) / 1e6;
    let text;
    if (bar.live) {
      text = this.#text("time.live");
    } else if (bar.duration_known) {
      text = `${formatClock(seconds)} / ${formatClock(range.length / 1e6)}`;
    } else {
      text = formatClock(seconds);
    }
    if (parts.time.textContent !== text) {
      parts.time.textContent = text;
    }
  }

  #syncPlayheadLoop() {
    const bar = this.#sections.seek_bar;
    const visible = this.#root.getAttribute("data-controls") !== "hidden";
    const wanted = this.#ui !== null && this.#connected && visible && bar !== undefined
      && bar.scrub === null && bar.playhead.rate !== 0 && typeof globalThis.requestAnimationFrame === "function";
    if (wanted && this.#playheadFrame === null) {
      this.#playheadFrame = globalThis.requestAnimationFrame(this.#tick);
    } else if (!wanted && this.#playheadFrame !== null) {
      globalThis.cancelAnimationFrame?.(this.#playheadFrame);
      this.#playheadFrame = null;
    }
  }

  #menuLevel() {
    const menu = this.#sections.menu;
    if (menu === undefined || !menu.open || menu.root === null) {
      return null;
    }
    let node = menu.root;
    const trail = [];
    for (const index of menu.path) {
      node = node.children[index];
      if (node === undefined) {
        return null;
      }
      trail.push(node);
    }
    return { node, trail, highlighted: menu.highlighted };
  }

  #renderMenu() {
    const container = this.#parts.menu;
    const list = this.#parts.menuList;
    const level = this.#menuLevel();
    if (level === null) {
      container.hidden = true;
      list.replaceChildren();
      container.querySelector(".menu-back")?.remove();
      this.#menuKey = "";
      this.#menuHighlight = -1;
      if (this.#menuWasOpen) {
        this.#menuWasOpen = false;
        this.#restoreFocusAfterMenu();
      }
      return;
    }
    const labelOf = (node) => this.#text(node.label_key, node.label_args ?? {});
    const entries = level.node.children.map((child) => ({
      kind: child.kind, label: labelOf(child), selected: child.selected,
    }));
    const title = level.trail.length > 0 ? labelOf(level.trail[level.trail.length - 1]) : this.#text("control.settings");
    const key = JSON.stringify([this.#sections.menu.path, title, entries]);
    container.hidden = false;
    list.setAttribute("aria-label", title);
    const rebuilt = key !== this.#menuKey;
    if (rebuilt) {
      this.#menuKey = key;
      container.querySelector(".menu-back")?.remove();
      if (level.trail.length > 0) {
        const back = element("button", { part: "button menu-back", class: "menu-back", type: "button", "aria-label": title, text: `‹ ${title}` });
        container.insertBefore(back, list);
      }
      list.replaceChildren(...entries.map((entry, index) => {
        const role = entry.kind === "submenu" ? "menuitem" : entry.kind === "toggle" ? "menuitemcheckbox" : "menuitemradio";
        const properties = { role, tabindex: "-1", "data-index": String(index), text: entry.label };
        if (entry.kind === "submenu") {
          properties["aria-haspopup"] = "menu";
        } else {
          properties["aria-checked"] = String(entry.selected);
        }
        return element("li", properties);
      }));
    }
    const items = [...list.children];
    items.forEach((item, index) => {
      item.toggleAttribute("data-highlighted", index === level.highlighted);
      item.setAttribute("tabindex", index === level.highlighted ? "0" : "-1");
    });
    const moved = !this.#menuWasOpen || this.#menuHighlight !== level.highlighted || rebuilt;
    this.#menuWasOpen = true;
    if (moved || !this.#menuContainsFocus()) {
      items[level.highlighted]?.focus({ preventScroll: true });
    }
    this.#menuHighlight = level.highlighted;
  }

  #menuContainsFocus() {
    const active = this.#root.getRootNode().activeElement;
    return active !== null && active !== undefined && this.#parts.menu.contains(active);
  }

  #restoreFocusAfterMenu() {
    const active = this.#root.getRootNode().activeElement;
    if (active !== null && active !== undefined && active !== this.#root && this.#root.contains(active)) {
      return;
    }
    const target = this.#sections.focus?.target;
    const entry = target === null || target === undefined ? undefined : this.#controlNodes.get(target);
    (entry?.input ?? entry?.node ?? this.#root).focus({ preventScroll: true });
  }

  #applyFocus() {
    const target = this.#sections.focus?.target;
    if (target === null || target === undefined || this.#menuLevel() !== null) {
      return;
    }
    const entry = this.#controlNodes.get(target);
    if (entry === undefined || entry.node.hidden) {
      return;
    }
    const focusable = entry.input ?? entry.node;
    if (this.#root.getRootNode().activeElement !== focusable) {
      focusable.focus({ preventScroll: true });
    }
  }

  #renderAnnouncements() {
    const queue = this.#sections.announcements?.queue ?? [];
    for (const entry of queue) {
      if (entry.sequence <= this.#announced) {
        continue;
      }
      this.#announced = entry.sequence;
      const region = entry.politeness === "assertive" ? this.#parts.assertiveLive : this.#parts.politeLive;
      region.textContent = this.#text(entry.key, entry.args);
    }
  }

  #onEffect(effect) {
    if (effect.kind === LuxUiEffect.REQUEST_PRESENTATION) {
      this.#requestPresentation(effect.presentation);
    }
    this.dispatchEvent(new CustomEvent("uieffect", { detail: effect }));
  }

  #requestPresentation(mode) {
    const controller = this.#presentationController;
    let request;
    if (mode === 2) {
      request = controller.enterPictureInPicture();
    } else if (mode === 1) {
      request = this.requestFullscreen();
    } else {
      request = controller.exitPictureInPicture().then(() => this.exitFullscreen());
    }
    request.then(
      () => controller.sync(false),
      () => controller.sync(true),
    );
  }

  #requestNativeFullscreen(options) {
    const request = super.requestFullscreen ?? super.webkitRequestFullscreen;
    if (request === undefined) {
      return Promise.reject(new DOMException("Fullscreen is not available", "NotSupportedError"));
    }
    return Promise.resolve(request.call(this, options));
  }

  #reportPresentation(presentation) {
    try {
      this.#ui?.notifyPresentation(PRESENTATION_NAMES[presentation]);
    } catch (error) {
      this.#reportUiError(error);
    }
    this.#renderChrome();
  }

  #onPointerMove(event) {
    if (event.pointerType === "touch") {
      return;
    }
    if (event.timeStamp - this.#lastActivity < ACTIVITY_INTERVAL_MS) {
      return;
    }
    this.#lastActivity = event.timeStamp;
    this.#send("POINTER_ACTIVITY");
  }

  #onPointerEnter(event, kind) {
    if (event.pointerType !== "touch") {
      this.#send(kind);
    }
  }

  #onSurfaceClick() {
    if (this.#ui === null) {
      return;
    }
    if (this.#sections.menu?.open === true || this.#chromeMenu !== null) {
      if (this.#chromeMenu !== null) {
        this.#closeChromeMenu(false);
      }
      if (this.#sections.menu?.open === true) {
        this.#send("BACK");
      }
      return;
    }
    this.#send(this.#layout === "mobile" ? "TOGGLE_CONTROLS" : "TOGGLE_PLAY");
  }

  #fractionAt(event) {
    const rect = this.#parts.seekbar.getBoundingClientRect();
    return rect.width > 0 ? clamp((event.clientX - rect.left) / rect.width, 0, 1) : 0;
  }

  #onSeekPointerDown(event) {
    if (event.button !== 0 || this.#parts.seek.disabled) {
      return;
    }
    this.#pointer = { id: event.pointerId, x: event.clientX, scrubbing: false };
    this.#parts.seekbar.setPointerCapture?.(event.pointerId);
  }

  #onSeekPointerMove(event) {
    const pointer = this.#pointer;
    if (pointer === null || pointer.id !== event.pointerId) {
      return;
    }
    if (!pointer.scrubbing) {
      if (Math.abs(event.clientX - pointer.x) < SCRUB_THRESHOLD_PX) {
        return;
      }
      pointer.scrubbing = true;
      this.#send("SCRUB_BEGIN", { value: this.#fractionAt({ clientX: pointer.x }) });
    }
    this.#send("SCRUB_MOVE", { value: this.#fractionAt(event) });
  }

  #onSeekPointerUp(event) {
    const pointer = this.#pointer;
    if (pointer === null || pointer.id !== event.pointerId) {
      return;
    }
    this.#pointer = null;
    this.#parts.seekbar.releasePointerCapture?.(event.pointerId);
    if (pointer.scrubbing) {
      this.#send("SCRUB_END");
    } else {
      this.#send("SEEK_TO_FRACTION", { value: this.#fractionAt(event) });
    }
  }

  #onSeekPointerCancel() {
    const pointer = this.#pointer;
    this.#pointer = null;
    if (pointer !== null && pointer.scrubbing) {
      this.#send("SCRUB_CANCEL");
    }
  }

  #onFocusIn(event) {
    const node = event.composedPath()[0];
    const name = node?.getAttribute?.("data-control");
    if (name === null || name === undefined || this.#sections.focus === undefined) {
      return;
    }
    if (this.#sections.focus.target === name || !node.matches(":focus-visible")) {
      return;
    }
    const id = Number(node.getAttribute("data-control-id"));
    if (Number.isInteger(id) && id > 0) {
      this.#send("FOCUS_CONTROL", { argument: id });
    }
  }

  #shortcutsEnabled() {
    return this.#setting("ui.keyboard_shortcuts.enabled") !== false;
  }

  #chromeVisible() {
    return this.#root.getAttribute("data-controls") !== "hidden";
  }

  #onKeyDown(event) {
    if (event.defaultPrevented || event.altKey || event.ctrlKey || event.metaKey || this.#ui === null) {
      return;
    }
    const key = event.key;
    if (this.#chromeMenu !== null && this.#onChromeMenuKey(event, key)) {
      return;
    }
    const target = event.composedPath()[0];
    if (target instanceof HTMLButtonElement && (key === " " || key === "Enter")) {
      return;
    }
    if (key === "Tab" && this.#chromeVisible()) {
      return;
    }
    const tv = this.#layout === "tv";
    const direction = ARROW_DIRECTIONS[key];
    let handled = false;
    if (this.#shortcutsEnabled()) {
      handled = this.#sendKey(event);
      if (!handled && (key === "c" || key === "C") && this.#toggleCaptions()) {
        handled = true;
      }
      if (!handled) {
        handled = this.#onSliderKey(event, target, key);
      }
    } else if (tv && direction !== undefined) {
      this.#send("NAVIGATE", { argument: direction });
      handled = true;
    } else if (tv && key === "Enter") {
      this.#send("ACTIVATE_FOCUSED");
      handled = true;
    } else {
      handled = this.#onSliderKey(event, target, key);
    }
    if (handled) {
      event.preventDefault();
    }
  }

  #onSliderKey(event, target, key) {
    const parts = this.#parts;
    if (target === parts.seek) {
      const steps = { ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1, PageDown: -SEEK_PAGE_STEPS, PageUp: SEEK_PAGE_STEPS }[key];
      if (steps !== undefined) {
        this.#send("SEEK_STEPS", { argument: steps });
        return true;
      }
      if (key === "Home" || key === "End") {
        this.#send("SEEK_TO_FRACTION", { value: key === "Home" ? 0 : 1 });
        return true;
      }
      return false;
    }
    if (target?.getAttribute?.("data-control") === "volume") {
      const steps = { ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1 }[key];
      if (steps !== undefined) {
        this.#send("VOLUME_STEPS", { argument: steps });
        return true;
      }
    }
    return false;
  }

  #textTracks() {
    if (this.#player === null || typeof this.#player.getTextTracks !== "function") {
      return [];
    }
    try {
      return [...this.#player.getTextTracks()].filter((track) => CAPTION_KINDS.has(track.kind));
    } catch {
      return [];
    }
  }

  #toggleCaptions() {
    const tracks = this.#textTracks();
    if (tracks.length === 0) {
      return false;
    }
    const showing = tracks.find(isShowing);
    if (showing !== undefined) {
      setTrackMode(showing, false);
    } else {
      setTrackMode(tracks[0], true);
    }
    this.#renderChrome();
    return true;
  }

  #toggleChromeMenu(kind) {
    this.#send("SHOW_CONTROLS");
    this.#chromeMenu = this.#chromeMenu === kind ? null : kind;
    this.#renderChrome();
    if (this.#chromeMenu !== null) {
      const menu = this.#parts.chromeMenu;
      (menu.querySelector("[aria-checked='true']") ?? menu.querySelector("[role='menuitemradio']"))?.focus();
    }
  }

  #closeChromeMenu(restoreFocus) {
    const kind = this.#chromeMenu;
    this.#chromeMenu = null;
    this.#renderChrome();
    if (restoreFocus) {
      (kind === "captions" ? this.#parts.captionsButton : this.#parts.speedButton).focus();
    }
  }

  #onChromeMenuKey(event, key) {
    const items = [...this.#parts.chromeMenu.querySelectorAll("[role='menuitemradio']")];
    const active = this.#root.getRootNode().activeElement;
    const index = items.indexOf(active);
    if (key === "Escape") {
      this.#closeChromeMenu(true);
    } else if (key === "ArrowDown" || key === "ArrowUp") {
      const next = (index + (key === "ArrowDown" ? 1 : -1) + items.length) % items.length;
      items[next]?.focus();
    } else if (key === "Home") {
      items[0]?.focus();
    } else if (key === "End") {
      items[items.length - 1]?.focus();
    } else if ((key === "Enter" || key === " ") && index >= 0) {
      this.#chooseChromeItem(items[index]);
    } else if (key === "Tab") {
      this.#closeChromeMenu(false);
      return false;
    } else {
      return false;
    }
    event.preventDefault();
    return true;
  }

  #chooseChromeItem(item) {
    const kind = this.#chromeMenu;
    const value = item.getAttribute("data-value");
    if (this.#player !== null) {
      if (kind === "speed") {
        this.#player.playbackRate = Number(value);
      } else if (kind === "captions") {
        for (const track of this.#textTracks()) {
          setTrackMode(track, track.id === value);
        }
      }
    }
    this.#closeChromeMenu(true);
  }

  #onMenuClick(event) {
    const target = event.target;
    if (target.closest?.(".menu-back") !== null && target.closest?.(".menu-back") !== undefined) {
      this.#send("MENU_BACK");
      return;
    }
    const item = target.closest?.("[data-index]");
    if (item !== null && item !== undefined) {
      this.#send("MENU_PICK", { argument: Number(item.getAttribute("data-index")) });
    }
  }

  #renderChrome() {
    const parts = this.#parts;
    const player = this.#player;
    parts.controls.hidden = !this.controls;
    parts.controls.setAttribute("aria-label", this.#labels.player);
    this.#root.setAttribute("aria-label", this.#labels.player);
    const captionsAvailable = this.#textTracks().length > 0;
    parts.captionsButton.hidden = !captionsAvailable || player === null;
    setIcon(parts.captionsButton.firstChild, CHROME_ICONS.captions);
    parts.captionsButton.setAttribute("aria-label", this.#labels.captions);
    parts.speedButton.setAttribute("aria-label", this.#labels.speed);
    parts.speedButton.textContent = `${player?.playbackRate ?? 1}×`;
    parts.speedButton.disabled = player === null;
    const presentation = this.#presentationController;
    presentation.refresh();
    parts.pipButton.hidden = player === null || !presentation.pictureInPictureAvailable;
    parts.pipButton.setAttribute("aria-label", this.#labels.pictureInPicture);
    parts.pipButton.setAttribute("aria-pressed", String(presentation.pictureInPicture));
    setIcon(parts.pipButton.firstChild, CHROME_ICONS.pictureInPicture);
    parts.statsButton.setAttribute("aria-label", this.#labels.stats);
    parts.statsButton.setAttribute("aria-pressed", String(this.#statsOn));
    setIcon(parts.statsButton.firstChild, CHROME_ICONS.stats);
    this.#renderChromeMenu();
    this.#syncCaptions();
  }

  #renderChromeMenu() {
    const menu = this.#parts.chromeMenu;
    const kind = this.#chromeMenu;
    menu.hidden = kind === null;
    for (const [button, name] of [[this.#parts.captionsButton, "captions"], [this.#parts.speedButton, "speed"]]) {
      button.setAttribute("aria-expanded", String(kind === name));
    }
    if (kind === null) {
      menu.replaceChildren();
      menu.removeAttribute("data-signature");
      return;
    }
    const entries = [];
    if (kind === "speed") {
      const rate = this.#player?.playbackRate ?? 1;
      menu.setAttribute("aria-label", this.#labels.speed);
      for (const value of PLAYBACK_RATES) {
        entries.push({ value: String(value), label: `${value}×`, checked: value === rate });
      }
    } else {
      const tracks = this.#textTracks();
      menu.setAttribute("aria-label", this.#labels.captions);
      const showing = tracks.find(isShowing);
      entries.push({ value: "", label: this.#labels.captionsOff, checked: showing === undefined });
      for (const track of tracks) {
        entries.push({ value: track.id, label: track.label || track.language || track.id, checked: track === showing });
      }
    }
    const signature = JSON.stringify(entries);
    if (menu.getAttribute("data-signature") === signature) {
      return;
    }
    menu.setAttribute("data-signature", signature);
    menu.replaceChildren(...entries.map((entry) => element("li", {
      role: "menuitemradio",
      tabindex: "-1",
      "aria-checked": String(entry.checked),
      "data-value": entry.value,
      text: entry.label,
    })));
  }

  #renderStats() {
    const stats = this.#parts.stats;
    stats.hidden = !this.#statsOn;
    if (!this.#statsOn) {
      stats.replaceChildren();
      return;
    }
    const rows = [];
    const player = this.#player;
    let snapshot = null;
    if (player !== null && typeof player.getStatistics === "function") {
      try {
        snapshot = player.getStatistics();
      } catch {
        snapshot = null;
      }
    }
    const value = (number) => (number === null || number === undefined ? "–" : String(Math.round(Number(number) * 100) / 100));
    rows.push([this.#labels.position, formatClock(player?.currentTime ?? 0)]);
    rows.push([this.#labels.droppedFrames, value(snapshot?.droppedFrames)]);
    rows.push([this.#labels.bitrate, value(snapshot?.averagePlaybackBitrateKbps)]);
    rows.push([this.#labels.switches, value(snapshot?.renditionSwitchCount)]);
    const displayWidth = snapshot?.displayWidth ?? null;
    const displayHeight = snapshot?.displayHeight ?? null;
    if (displayWidth !== null && displayHeight !== null) {
      rows.push([this.#labels.display, `${displayWidth}×${displayHeight}`]);
    }
    const capHeight = snapshot?.renditionCapHeight ?? null;
    if (capHeight !== null) {
      const reason = { display: this.#labels.capDisplay, decode: this.#labels.capDecode, setting: this.#labels.capSetting }[snapshot.renditionCapReason];
      rows.push([this.#labels.cappedAt, reason === undefined ? `${capHeight}p` : `${capHeight}p (${reason})`]);
    }
    for (const [label, extra] of Object.entries(this.#statsExtras)) {
      rows.push([label, String(extra)]);
    }
    stats.replaceChildren(...rows.flatMap(([label, text]) => [element("dt", { text: label }), element("dd", { text })]));
  }

  #render() {
    if (this.#root === null) {
      return;
    }
    this.#renderChrome();
    this.#renderModes();
    this.#renderStats();
  }
}

export function defineLuxPlayer(name = "lux-player", registry = globalThis.customElements) {
  const existing = registry.get(name);
  if (existing !== undefined) {
    return existing;
  }
  registry.define(name, LuxPlayerElement);
  return LuxPlayerElement;
}
