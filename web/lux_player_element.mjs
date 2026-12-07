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
  player: "Media player",
});

const SETTING_DEFAULTS = Object.freeze({
  "ui.controls.auto_hide_ms": 3000,
  "ui.controls.seek_step_ms": 5000,
  "ui.controls.volume_step": 0.05,
  "ui.keyboard_shortcuts.enabled": true,
  "ui.spatial_navigation": "auto",
});

const ICON_FILES = Object.freeze({
  play: "play.svg",
  pause: "pause.svg",
  volumeOn: "volume_on.svg",
  volumeOff: "volume_off.svg",
  captions: "captions.svg",
  settings: "settings.svg",
  spinner: "spinner.svg",
});

export function iconUrl(name) {
  return new URL(`./generated/icons/${ICON_FILES[name]}`, import.meta.url).href;
}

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
.spacer {
  flex: 1;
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
button:focus-visible, input:focus-visible, [role="menuitemradio"]:focus-visible {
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
.menu {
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
.menu [role="menuitemradio"] {
  display: flex;
  align-items: center;
  min-height: var(--lux-target-minimum);
  padding: 0 var(--lux-spacing-medium);
  border-radius: var(--lux-radius-small);
  cursor: pointer;
}
.menu [role="menuitemradio"]:hover {
  background: var(--lux-color-control-hover);
}
.menu [aria-checked="true"] {
  font-weight: var(--lux-typography-font_weight-bold);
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

function iconNode(name) {
  const node = element("span", { class: "icon", "aria-hidden": "true" });
  node.style.setProperty("--lux-icon", `url("${iconUrl(name)}")`);
  return node;
}

function setIcon(node, name) {
  node.style.setProperty("--lux-icon", `url("${iconUrl(name)}")`);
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
  return code === 2 ? "network" : code === 3 ? "decode" : "other";
}

function clamp(value, low, high) {
  return Math.min(Math.max(value, low), high);
}

function percent(value, total) {
  return total > 0 ? clamp((value / total) * 100, 0, 100) : 0;
}

export class LuxPlayerElement extends HTMLElement {
  static observedAttributes = ["src", "autoplay", "muted", "controls", "poster", "lang"];

  #player = null;
  #listeners = [];
  #root = null;
  #parts = {};
  #hideTimer = null;
  #menu = null;
  #statsOn = false;
  #scrubbing = false;
  #scrubValue = 0;
  #connected = false;
  #cueMarkers = [];
  #statsExtras = {};
  #labels = { ...DEFAULT_LABELS };
  #hovering = false;

  constructor() {
    super();
    this.#build();
  }

  connectedCallback() {
    this.#connected = true;
    this.#applyLanguage();
    this.#showControls();
    this.#render();
  }

  disconnectedCallback() {
    this.#connected = false;
    this.#clearHide();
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
    this.#render();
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
    this.#render();
  }

  get statsExtras() {
    return this.#statsExtras;
  }

  set statsExtras(value) {
    this.#statsExtras = value !== null && typeof value === "object" ? { ...value } : {};
    this.#render();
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
    this.#render();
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
        this.#handlePlayerEvent(type);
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
    this.#applySource();
    this.#render();
  }

  detachPlayer() {
    if (this.#player !== null) {
      for (const [type, listener] of this.#listeners) {
        this.#player.removeEventListener(type, listener);
      }
    }
    this.#listeners = [];
    this.#player = null;
    this.#menu = null;
    this.#clearHide();
    this.#render();
  }

  showControls() {
    this.#showControls();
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
    return uiString(key, args, this.#locale());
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
      image.hidden = false;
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
    const spinner = element("div", { part: "spinner", class: "spinner", role: "status", hidden: "" });
    setIcon(spinner, "spinner");
    const errorTitle = element("div", { class: "error-title" });
    const errorMessage = element("div", { class: "error-message" });
    const error = element("div", { part: "error", class: "error", role: "alert", hidden: "" }, [errorTitle, errorMessage]);
    const stats = element("dl", { part: "stats", class: "stats", hidden: "" });

    const playIcon = iconNode("play");
    const playButton = element("button", { part: "button play-button", type: "button", "data-control": "play" }, [playIcon]);
    const muteIcon = iconNode("volumeOn");
    const muteButton = element("button", { part: "button mute-button", type: "button", "data-control": "mute" }, [muteIcon]);
    const volume = element("input", { part: "volume", class: "volume", type: "range", min: "0", max: "1", step: "any", "data-control": "volume" });
    const time = element("span", { part: "time", class: "time" });
    const captionsButton = element("button", {
      part: "button captions-button", type: "button", "data-control": "captions", "aria-haspopup": "menu", "aria-expanded": "false",
    }, [iconNode("captions")]);
    const speedButton = element("button", {
      part: "button speed-button", type: "button", "data-control": "speed", "aria-haspopup": "menu", "aria-expanded": "false",
    });
    const statsButton = element("button", {
      part: "button stats-button", type: "button", "data-control": "stats", "aria-pressed": "false",
    }, [iconNode("settings")]);

    const buffered = element("div", { class: "buffers" });
    const played = element("div", { part: "seekbar-played", class: "played" });
    const markers = element("div", { class: "markers" });
    const track = element("div", { part: "seekbar-track", class: "track" }, [buffered, played, markers]);
    const seek = element("input", {
      part: "seek", type: "range", min: "0", max: "0", step: "any", value: "0", "data-control": "seek",
    });
    const seekbar = element("div", { part: "seekbar", class: "seekbar" }, [track, seek]);

    const bar = element("div", { part: "bar", class: "bar" }, [
      playButton, muteButton, volume, time, element("span", { class: "spacer" }), captionsButton, speedButton, statsButton,
    ]);
    const controls = element("div", { part: "controls", class: "controls", role: "group" }, [seekbar, bar]);
    const menu = element("ul", { part: "menu", class: "menu", role: "menu", hidden: "" });
    const live = element("div", { class: "sr-only", role: "status", "aria-live": "polite" });

    const root = element("div", { part: "root", class: "root", tabindex: "0", role: "group", "data-controls": "visible" }, [
      surface, captions, overlay, spinner, error, stats, controls, menu, live,
    ]);
    shadow.append(sheet, root);
    this.#root = root;
    this.#parts = {
      video, canvas, poster, spinner, error, errorTitle, errorMessage, stats, playButton, playIcon, muteButton, muteIcon, volume,
      time, captionsButton, speedButton, statsButton, buffered, played, markers, seek, controls, menu, live, bar,
    };

    root.addEventListener("pointermove", () => {
      this.#hovering = true;
      this.#showControls();
    });
    root.addEventListener("pointerleave", () => {
      this.#hovering = false;
      this.#scheduleHide();
    });
    root.addEventListener("pointerdown", () => this.#showControls());
    root.addEventListener("focusin", () => this.#showControls());
    root.addEventListener("keydown", (event) => this.#onKeyDown(event));
    surface.addEventListener("click", () => this.#onSurfaceClick());
    playButton.addEventListener("click", () => this.#togglePlay());
    muteButton.addEventListener("click", () => this.#toggleMute());
    volume.addEventListener("input", () => {
      if (this.#player !== null) {
        const value = clamp(Number(volume.value), 0, 1);
        this.#player.volume = value;
        if (value > 0 && this.#player.muted) {
          this.#player.muted = false;
        }
      }
      this.#render();
    });
    seek.addEventListener("input", () => {
      this.#scrubbing = true;
      this.#scrubValue = Number(seek.value);
      this.#render();
    });
    seek.addEventListener("change", () => {
      this.#scrubbing = false;
      this.#seekTo(Number(seek.value));
    });
    captionsButton.addEventListener("click", () => this.#toggleMenu("captions"));
    speedButton.addEventListener("click", () => this.#toggleMenu("speed"));
    statsButton.addEventListener("click", () => {
      this.#statsOn = !this.#statsOn;
      this.#render();
    });
    menu.addEventListener("click", (event) => {
      const item = event.target.closest?.("[role='menuitemradio']");
      if (item !== null && item !== undefined) {
        this.#chooseMenuItem(item);
      }
    });
    this.#applyLanguage();
    this.#updatePoster();
  }

  #isSeekable() {
    return this.#player !== null && Number.isFinite(this.#range().end) && this.#range().end > 0;
  }

  #range() {
    if (this.#player === null) {
      return { start: 0, end: 0, live: false };
    }
    const duration = this.#player.duration;
    if (Number.isFinite(duration)) {
      return { start: 0, end: duration, live: false };
    }
    if (duration === Number.POSITIVE_INFINITY) {
      const ranges = this.#player.seekable ?? [];
      const last = ranges.length > 0 ? ranges[ranges.length - 1] : null;
      return last === null ? { start: 0, end: 0, live: true } : { start: ranges[0].start, end: last.end, live: true };
    }
    return { start: 0, end: 0, live: false };
  }

  #handlePlayerEvent(type) {
    if (type === "play") {
      this.#announce("announce.play");
    } else if (type === "pause") {
      this.#announce("announce.pause");
    } else if (type === "seeked" && this.#player !== null) {
      this.#announce("announce.seeked", { position_s: Math.round(this.#player.currentTime) });
    } else if (type === "error" && this.#player?.error) {
      this.#announce("announce.error", { code: this.#player.error.code ?? 0 });
    }
    if (type === "play" || type === "playing" || type === "pause" || type === "ended") {
      this.#scheduleHide();
    }
    this.#render();
  }

  #announce(key, args = {}) {
    this.#parts.live.textContent = this.#text(key, args);
  }

  #togglePlay() {
    if (this.#player === null) {
      return;
    }
    if (this.#player.paused || this.#player.ended) {
      Promise.resolve(this.#player.play()).catch((error) => {
        this.dispatchEvent(new CustomEvent("playrejected", { detail: { error } }));
      });
    } else {
      this.#player.pause();
    }
    this.#render();
  }

  #toggleMute() {
    if (this.#player !== null) {
      this.#player.muted = !this.#player.muted;
      this.#render();
    }
  }

  #seekTo(seconds) {
    if (this.#player === null) {
      return;
    }
    const range = this.#range();
    this.#player.currentTime = clamp(seconds, range.start, range.end);
    this.#render();
  }

  #seekBy(deltaSeconds) {
    if (this.#player !== null) {
      this.#seekTo(this.#player.currentTime + deltaSeconds);
    }
  }

  #onSurfaceClick() {
    if (this.#player === null) {
      return;
    }
    const coarse = globalThis.matchMedia?.("(pointer: coarse)").matches === true;
    if (coarse && this.#root.getAttribute("data-controls") === "hidden") {
      this.#showControls();
      return;
    }
    if (coarse) {
      this.#root.setAttribute("data-controls", "hidden");
      this.#clearHide();
      return;
    }
    this.#togglePlay();
  }

  #controlsShouldStay() {
    const player = this.#player;
    const focused = this.#root.getRootNode().activeElement;
    const focusInControls = focused !== null && focused !== undefined && this.#parts.controls.contains(focused);
    return player === null || player.paused || player.ended || this.#menu !== null || this.#hovering
      || focusInControls || this.#scrubbing;
  }

  #showControls() {
    this.#root.setAttribute("data-controls", "visible");
    this.#scheduleHide();
  }

  #clearHide() {
    if (this.#hideTimer !== null) {
      globalThis.clearTimeout(this.#hideTimer);
      this.#hideTimer = null;
    }
  }

  #scheduleHide() {
    this.#clearHide();
    if (!this.#connected || !this.controls) {
      return;
    }
    const delay = Number(this.#setting("ui.controls.auto_hide_ms"));
    this.#hideTimer = globalThis.setTimeout(() => {
      this.#hideTimer = null;
      if (this.#controlsShouldStay()) {
        return;
      }
      this.#root.setAttribute("data-controls", "hidden");
    }, Number.isFinite(delay) && delay > 0 ? delay : SETTING_DEFAULTS["ui.controls.auto_hide_ms"]);
  }

  #spatialNavigationActive() {
    const mode = this.#setting("ui.spatial_navigation");
    if (mode === "on") {
      return true;
    }
    if (mode === "off") {
      return false;
    }
    const fine = globalThis.matchMedia?.("(any-pointer: fine)");
    return fine !== undefined && !fine.matches;
  }

  #shortcutsEnabled() {
    return this.#setting("ui.keyboard_shortcuts.enabled") !== false;
  }

  #focusableControls() {
    if (this.#root.getAttribute("data-controls") === "hidden") {
      return [];
    }
    const items = [...this.#root.querySelectorAll(".controls button, .controls input[data-control='seek']")];
    return items.filter((node) => !node.disabled && node.getClientRects().length > 0);
  }

  #moveFocus(direction) {
    const nodes = this.#focusableControls();
    const active = this.#root.getRootNode().activeElement;
    const origin = nodes.includes(active) ? active : null;
    if (origin === null) {
      const target = this.#parts.playButton;
      target.focus();
      return true;
    }
    const from = origin.getBoundingClientRect();
    const fromX = from.left + from.width / 2;
    const fromY = from.top + from.height / 2;
    const overlaps = (rect) => (direction === "left" || direction === "right"
      ? rect.top < from.bottom && rect.bottom > from.top
      : rect.left < from.right && rect.right > from.left);
    const choose = (restrict) => {
      let best = null;
      let bestScore = Number.POSITIVE_INFINITY;
      for (const node of nodes) {
        if (node === origin) {
          continue;
        }
        const rect = node.getBoundingClientRect();
        if (restrict && !overlaps(rect)) {
          continue;
        }
        const dx = rect.left + rect.width / 2 - fromX;
        const dy = rect.top + rect.height / 2 - fromY;
        const [primary, secondary] = direction === "left" ? [-dx, Math.abs(dy)]
          : direction === "right" ? [dx, Math.abs(dy)]
            : direction === "up" ? [-dy, Math.abs(dx)] : [dy, Math.abs(dx)];
        if (primary <= 0) {
          continue;
        }
        const score = primary + secondary * 2;
        if (score < bestScore) {
          bestScore = score;
          best = node;
        }
      }
      return best;
    };
    const best = choose(true) ?? choose(false);
    if (best === null) {
      return false;
    }
    best.focus();
    return true;
  }

  #onKeyDown(event) {
    if (event.defaultPrevented || event.altKey || event.ctrlKey || event.metaKey) {
      return;
    }
    const target = event.composedPath()[0];
    const key = event.key;
    const wasHidden = this.#root.getAttribute("data-controls") === "hidden";
    this.#showControls();

    if (this.#menu !== null && this.#onMenuKey(event, key)) {
      return;
    }

    const arrow = { ArrowLeft: "left", ArrowRight: "right", ArrowUp: "up", ArrowDown: "down" }[key];
    if (arrow !== undefined && this.#spatialNavigationActive()) {
      const onSeek = target === this.#parts.seek;
      if (onSeek && (arrow === "left" || arrow === "right")) {
        this.#seekBy((arrow === "left" ? -1 : 1) * Number(this.#setting("ui.controls.seek_step_ms")) / 1000);
        event.preventDefault();
        return;
      }
      if (target === this.#parts.volume && (arrow === "left" || arrow === "right")) {
        this.#changeVolume((arrow === "left" ? -1 : 1) * Number(this.#setting("ui.controls.volume_step")));
        event.preventDefault();
        return;
      }
      if (wasHidden) {
        this.#parts.playButton.focus();
        event.preventDefault();
        return;
      }
      if (this.#moveFocus(arrow)) {
        event.preventDefault();
      }
      return;
    }

    if (target === this.#parts.seek) {
      this.#onSeekKey(event, key);
      return;
    }
    if (target === this.#parts.volume) {
      return;
    }
    const isButton = target instanceof HTMLButtonElement;
    if (isButton && (key === " " || key === "Enter")) {
      return;
    }
    if (key === "Enter" && !isButton) {
      this.#togglePlay();
      event.preventDefault();
      return;
    }
    if (!this.#shortcutsEnabled()) {
      return;
    }
    this.#shortcut(event, key);
  }

  #onSeekKey(event, key) {
    if (!this.#shortcutsEnabled() && !["ArrowLeft", "ArrowRight", "Home", "End"].includes(key)) {
      return;
    }
    const step = Number(this.#setting("ui.controls.seek_step_ms")) / 1000;
    const range = this.#range();
    if (key === "ArrowLeft" || key === "ArrowDown") {
      this.#seekBy(-step);
    } else if (key === "ArrowRight" || key === "ArrowUp") {
      this.#seekBy(step);
    } else if (key === "PageDown") {
      this.#seekBy(-step * 6);
    } else if (key === "PageUp") {
      this.#seekBy(step * 6);
    } else if (key === "Home") {
      this.#seekTo(range.start);
    } else if (key === "End") {
      this.#seekTo(range.end);
    } else {
      return;
    }
    event.preventDefault();
  }

  #shortcut(event, key) {
    const step = Number(this.#setting("ui.controls.seek_step_ms")) / 1000;
    const volumeStep = Number(this.#setting("ui.controls.volume_step"));
    switch (key) {
      case " ":
      case "k":
      case "K":
        this.#togglePlay();
        break;
      case "ArrowLeft":
        this.#seekBy(-step);
        break;
      case "ArrowRight":
        this.#seekBy(step);
        break;
      case "ArrowUp":
        this.#changeVolume(volumeStep);
        break;
      case "ArrowDown":
        this.#changeVolume(-volumeStep);
        break;
      case "m":
      case "M":
        this.#toggleMute();
        break;
      case "c":
      case "C":
        this.#toggleCaptions();
        break;
      default:
        return;
    }
    event.preventDefault();
  }

  #changeVolume(delta) {
    if (this.#player !== null) {
      this.#player.volume = clamp(Math.round((this.#player.volume + delta) * 1000) / 1000, 0, 1);
      if (this.#player.volume > 0 && this.#player.muted) {
        this.#player.muted = false;
      }
      this.#render();
    }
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
      return;
    }
    const showing = tracks.find(isShowing);
    if (showing !== undefined) {
      setTrackMode(showing, false);
    } else {
      setTrackMode(tracks[0], true);
    }
    this.#render();
  }

  #toggleMenu(kind) {
    this.#menu = this.#menu === kind ? null : kind;
    this.#render();
    if (this.#menu !== null) {
      const checked = this.#parts.menu.querySelector("[aria-checked='true']") ?? this.#parts.menu.querySelector("[role='menuitemradio']");
      checked?.focus();
    }
  }

  #closeMenu(restoreFocus) {
    const kind = this.#menu;
    this.#menu = null;
    this.#render();
    if (restoreFocus) {
      (kind === "captions" ? this.#parts.captionsButton : this.#parts.speedButton).focus();
    }
  }

  #onMenuKey(event, key) {
    const items = [...this.#parts.menu.querySelectorAll("[role='menuitemradio']")];
    const active = this.#root.getRootNode().activeElement;
    const index = items.indexOf(active);
    if (key === "Escape") {
      this.#closeMenu(true);
    } else if (key === "ArrowDown" || key === "ArrowUp") {
      const next = (index + (key === "ArrowDown" ? 1 : -1) + items.length) % items.length;
      items[next]?.focus();
    } else if (key === "Home") {
      items[0]?.focus();
    } else if (key === "End") {
      items[items.length - 1]?.focus();
    } else if ((key === "Enter" || key === " ") && index >= 0) {
      this.#chooseMenuItem(items[index]);
    } else if (key === "Tab") {
      this.#closeMenu(false);
      return false;
    } else {
      return false;
    }
    event.preventDefault();
    return true;
  }

  #chooseMenuItem(item) {
    const kind = this.#menu;
    const value = item.getAttribute("data-value");
    if (this.#player !== null) {
      if (kind === "speed") {
        this.#player.playbackRate = Number(value);
      } else if (kind === "captions") {
        const tracks = this.#textTracks();
        for (const track of tracks) {
          setTrackMode(track, track.id === value);
        }
      }
    }
    this.#closeMenu(true);
  }

  #renderMenu() {
    const menu = this.#parts.menu;
    const kind = this.#menu;
    menu.hidden = kind === null;
    for (const [button, name] of [[this.#parts.captionsButton, "captions"], [this.#parts.speedButton, "speed"]]) {
      button.setAttribute("aria-expanded", String(kind === name));
    }
    if (kind === null) {
      menu.replaceChildren();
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
    this.#parts.statsButton.setAttribute("aria-pressed", String(this.#statsOn));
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
    for (const [label, extra] of Object.entries(this.#statsExtras)) {
      rows.push([label, String(extra)]);
    }
    stats.replaceChildren(...rows.flatMap(([label, text]) => [element("dt", { text: label }), element("dd", { text })]));
  }

  #render() {
    if (this.#root === null) {
      return;
    }
    const parts = this.#parts;
    const player = this.#player;
    const showControls = this.controls;
    parts.controls.hidden = !showControls;
    parts.controls.setAttribute("aria-label", this.#labels.player);
    this.#root.setAttribute("aria-label", this.#labels.player);

    const paused = player === null || player.paused || player.ended;
    setIcon(parts.playIcon, paused ? "play" : "pause");
    parts.playButton.setAttribute("aria-label", this.#text(paused ? "control.play" : "control.pause"));
    parts.playButton.disabled = player === null;

    const muted = player !== null && (player.muted || player.volume === 0);
    setIcon(parts.muteIcon, muted ? "volumeOff" : "volumeOn");
    parts.muteButton.setAttribute("aria-label", this.#text("control.mute"));
    parts.muteButton.setAttribute("aria-pressed", String(muted));
    parts.muteButton.disabled = player === null;
    parts.volume.setAttribute("aria-label", this.#text("control.volume"));
    parts.volume.disabled = player === null;
    const volume = player === null ? 1 : player.muted ? 0 : player.volume;
    parts.volume.value = String(volume);
    parts.volume.setAttribute("aria-valuetext", muted ? this.#text("value.muted") : this.#text("value.percent", { percent: Math.round(volume * 100) }));

    const captionsAvailable = this.#textTracks().length > 0;
    parts.captionsButton.hidden = !captionsAvailable;
    parts.captionsButton.setAttribute("aria-label", this.#labels.captions);
    parts.speedButton.setAttribute("aria-label", this.#labels.speed);
    parts.speedButton.textContent = `${player?.playbackRate ?? 1}×`;
    parts.statsButton.setAttribute("aria-label", this.#labels.stats);
    parts.speedButton.disabled = player === null;

    this.#renderSeek();
    this.#renderStatusSurface();
    this.#renderMenu();
    this.#renderStats();
    if (player !== null && !this.#statsOn) {
      parts.poster.hidden = this.poster === "" || player.currentTime > 0 || !player.paused;
    }
  }

  #renderSeek() {
    const parts = this.#parts;
    const player = this.#player;
    const range = this.#range();
    const length = Math.max(range.end - range.start, 0);
    const current = this.#scrubbing ? this.#scrubValue : player?.currentTime ?? 0;
    parts.seek.min = String(range.start);
    parts.seek.max = String(range.end);
    parts.seek.disabled = player === null || !this.#isSeekable();
    if (!this.#scrubbing) {
      parts.seek.value = String(clamp(current, range.start, Math.max(range.end, range.start)));
    }
    parts.seek.setAttribute("aria-label", this.#text("control.seek"));
    if (range.live) {
      const behind = Math.max(Math.round(range.end - current), 0);
      parts.seek.setAttribute("aria-valuetext", this.#text("value.live", { behind_s: behind }));
      parts.time.textContent = this.#text("time.live");
    } else {
      parts.seek.setAttribute("aria-valuetext", this.#text("value.time_of_total", {
        elapsed_s: Math.floor(current), total_s: Math.floor(range.end),
      }));
      parts.time.textContent = range.end > 0 ? `${formatClock(current)} / ${formatClock(range.end)}` : formatClock(current);
    }
    parts.played.style.width = `${percent(current - range.start, length)}%`;
    const buffered = player?.buffered ?? [];
    parts.buffered.replaceChildren(...[...buffered].map((span) => {
      const node = element("div", { part: "seekbar-buffered", class: "buffered" });
      node.style.left = `${percent(span.start - range.start, length)}%`;
      node.style.width = `${percent(Math.min(span.end, range.end) - Math.max(span.start, range.start), length)}%`;
      return node;
    }));
    parts.markers.replaceChildren(...this.#cueMarkers.filter((time) => time >= range.start && time <= range.end).map((time) => {
      const node = element("div", { part: "seekbar-marker", class: "marker" });
      node.style.left = `${percent(time - range.start, length)}%`;
      return node;
    }));
  }

  #renderStatusSurface() {
    const parts = this.#parts;
    const player = this.#player;
    const failure = player?.error ?? null;
    parts.error.hidden = failure === null;
    if (failure !== null) {
      parts.errorTitle.textContent = this.#text("error.title");
      parts.errorMessage.textContent = this.#text("error.message", {
        category: errorCategory(failure.code), code: failure.code ?? 0,
      });
    }
    const waiting = player !== null && failure === null && !player.paused && !player.ended && player.readyState < 3
      || player !== null && failure === null && player.seeking;
    parts.spinner.hidden = !waiting;
    parts.spinner.setAttribute("aria-busy", String(waiting));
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
