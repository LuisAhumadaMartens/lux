import { AmbientFill, ambientEffectRegistration } from "./ambient_fill.mjs";
import { GLASS_STYLE, GlassSurfaces, glassRecipe } from "./glass_surface.mjs";
import { CaptionLayer } from "./caption_layer.mjs";
import { CaptionMirror } from "./caption_mirror.mjs";
import { LuxCaptions } from "./lux_captions.mjs";
import { LuxUi, LuxUiEffect, LuxUiSizeSection, LuxUiThemeSection, LuxUiViewSection, luxUiSectionNames } from "./lux_ui.mjs";
import { resolveSourceUrl } from "./media_output.mjs";
import { isPhone, PresentationController } from "./presentation.mjs";
import { SwipeGesture } from "./swipe_gesture.mjs";
import { ThemeFonts } from "./theme_fonts.mjs";
import { ThemeAnimator } from "./theme_animator.mjs";
import { themeIcon } from "./theme_icons.mjs";
import { ThemeLayout } from "./theme_layout.mjs";
import { ThemeStage } from "./theme_stage.mjs";
import {
  clockTexts, CONTEXT_ATTRIBUTES, CONTEXT_QUERIES, preferredGamut, surfaceColor, themeContexts, tokenProperties,
} from "./theme_values.mjs";
import { measureDigitCell, renderTimecode } from "./timecode.mjs";
import { formatClock, resolveUiLocale, uiDirection, uiString, videoFillCss } from "./ui_format.mjs";

export const FORWARDED_EVENTS = Object.freeze([
  "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled", "loadedmetadata",
  "loadeddata", "canplay", "canplaythrough", "playing", "waiting", "seeking", "seeked", "ended",
  "durationchange", "timeupdate", "play", "pause", "ratechange", "resize", "volumechange", "warning",
  "liveedgechange", "audiotrackadd", "audiotrackremove", "audiotrackschange", "videotrackadd",
  "videotrackremove", "videotrackschange", "texttrackadd", "texttrackremove", "texttrackschange",
  "keystatuschange", "drmsessionupdate", "outputcommitted",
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
  "ui.double_tap_seek.devices": Object.freeze(["touch"]),
  "ui.spatial_navigation": "auto",
  "ui.fullscreen.mode": "auto",
  "ui.fullscreen.lock_orientation": "landscape",
  "ui.fullscreen.swipe_gesture": false,
  "ui.pip.enabled": true,
  "ui.pip.auto_enter": false,
  "ui.motion.reduce": "platform",
});

const SWIPE_CLICK_GUARD_MS = 50;

const SIZE_TRANSITION = "aspect-ratio var(--lux-motion-duration-medium) var(--lux-motion-easing-standard)";
const SECTION_INDICES = Object.freeze([
  ...luxUiSectionNames.map((name, index) => [name, index]),
  ["theme_palette", LuxUiThemeSection.THEME_PALETTE],
  ["theme_tokens", LuxUiThemeSection.THEME_TOKENS],
  ["theme_icons", LuxUiThemeSection.THEME_ICONS],
  ["theme_surfaces", LuxUiThemeSection.THEME_SURFACES],
  ["theme_fonts", LuxUiThemeSection.THEME_FONTS],
  ["theme_animations", LuxUiThemeSection.THEME_ANIMATIONS],
  ["animation", LuxUiViewSection.ANIMATION],
  ["layout", LuxUiViewSection.LAYOUT],
  ["progress", LuxUiViewSection.PROGRESS],
  ["size", LuxUiSizeSection.SIZE],
]);

const MOTION_CONTEXTS = Object.freeze({ always: "reduced", never: "full" });
const DOUBLE_TAP_INTERVAL_MS = 300;
const DOUBLE_TAP_DISTANCE_PX = 48;
const PHONE_SHORT_EDGE_PX = 600;

export function motionContext(preference) {
  return MOTION_CONTEXTS[preference] ?? null;
}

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
  "icon.open_external": "open_external.svg",
  "icon.error": "error.svg",
  "icon.dot": "dot.svg",
  "icon.seek": "seek.svg",
  "icon.volume": "volume_on.svg",
  "icon.seek_back": "seek_back.svg",
  "icon.seek_forward": "seek_forward.svg",
  "icon.pip": "pip.svg",
  "icon.captions": "captions.svg",
  "icon.spinner": "spinner.svg",
  "icon.stats": "stats.svg",
});

const LABEL_OVERRIDES = Object.freeze({
  "control.pip": "pictureInPicture",
  "menu.captions": "captions",
  "menu.captions.off": "captionsOff",
  "menu.speed": "speed",
});

const CHROME_ICONS = Object.freeze({
  stats: "icon.stats",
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
  live: "live-button",
  ad_learn_more: "ad-learn-more-button",
});

function visibleColour(colour) {
  return colour !== "transparent" && !/^(?:rgba|hsla)\(.*?,\s*0(?:\.0+)?\)$|\/\s*0(?:\.0+)?%?\)$/.test(colour);
}

function paintsSurface(style) {
  return visibleColour(style.backgroundColor) || style.backgroundImage !== "none" ||
    style.boxShadow !== "none" || ["Top", "Right", "Bottom", "Left"].some((side) =>
      Number.parseFloat(style[`border${side}Width`]) > 0 && visibleColour(style[`border${side}Color`]));
}

const ARROW_DIRECTIONS = new Map([["ArrowUp", 0], ["ArrowDown", 1], ["ArrowLeft", 2], ["ArrowRight", 3]]);
const SCRUB_THRESHOLD_PX = 3;
const ACTIVITY_INTERVAL_MS = 100;
const SEEK_PAGE_STEPS = 6;

const STYLE = `
:host {
  display: block;
  position: relative;
  contain: content;
  color: var(--lux-color-text-primary);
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
.root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"] {
  display: grid;
  align-items: end;
  aspect-ratio: auto;
}
.root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"]::before {
  content: "";
  grid-area: 1 / 1;
  aspect-ratio: 16 / 9;
}
.frame[data-sized]:not([data-fullscreen]) {
  display: flex;
  flex-direction: column;
  height: auto;
  min-height: 100%;
  border-radius: inherit;
}
.frame[data-sized]:not([data-fullscreen]) > .root {
  flex: 1 0 auto;
  height: auto;
  border-radius: inherit;
}
.frame[data-sized]:not([data-fullscreen]) > .root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"] {
  position: static;
  grid-template-rows: 1fr;
}
.root[data-sized] {
  aspect-ratio: auto;
}
.root[data-sized]:not([data-ad]):is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"]::before {
  aspect-ratio: auto;
  height: calc(var(--lux-target-minimum) * 4);
}
.root {
  background: var(--lux-video-fill, var(--lux-player-video-backdrop));
}
.surface {
  position: absolute;
  inset: 0;
  z-index: var(--lux-layer-video_surface);
}
.root[data-swipe] .surface {
  touch-action: pan-x pinch-zoom;
}
video, canvas, .poster {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
  object-fit: contain;
}
.root[data-fit="cover"] :is(video, canvas, .poster) {
  object-fit: cover;
}
.root[data-fit="stretch"] :is(video, canvas, .poster) {
  object-fit: fill;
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
  display: grid;
  align-content: safe center;
  gap: var(--lux-spacing-small);
  padding: var(--lux-spacing-large);
  overflow: auto;
  overflow-wrap: anywhere;
  text-align: center;
  color: var(--lux-color-text-primary);
  background: var(--lux-color-surface-overlay);
  z-index: var(--lux-layer-controls);
}
:host(:not(:fullscreen)) .frame:not([data-fullscreen]) .error:not([hidden])
  ~ :is(.controls, .region-host, .menu, .stats, .ad-band) {
  display: none;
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
.root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"] .controls {
  position: relative;
  grid-area: 1 / 1;
  min-width: 0;
}
.root[data-layout="mobile"][data-presentation="inline"] .controls {
  margin-block-start: var(--lux-target-minimum);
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
  .root:not([data-motion]) .controls, .root:not([data-motion])[data-controls="hidden"] .controls {
    transition: none;
  }
}
.root[data-motion="reduced"] {
  --lux-motion-duration-short: var(--lux-motion-duration-instant);
  --lux-motion-duration-medium: var(--lux-motion-duration-instant);
  --lux-motion-duration-long: var(--lux-motion-duration-instant);
}
.root[data-motion="reduced"] .controls, .root[data-motion="reduced"][data-controls="hidden"] .controls {
  transition: none;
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
.controls[data-themed] {
  gap: 0;
  padding: 0;
  background: transparent;
}
.region {
  display: flex;
  flex-direction: column;
  gap: var(--lux-spacing-small);
}
.region[data-region="bottom"] {
  padding: var(--lux-spacing-medium);
}
.region[data-region="top"], .region[data-region="centre"] {
  position: absolute;
  left: 0;
  right: 0;
  z-index: var(--lux-layer-controls);
  padding: var(--lux-spacing-medium);
  pointer-events: none;
  opacity: 1;
  visibility: visible;
  transition: opacity var(--lux-motion-duration-medium) var(--lux-motion-easing-standard);
}
.region[data-region="top"] {
  top: 0;
}
.region[data-region="centre"] {
  top: 50%;
  transform: translateY(-50%);
}
.region[data-region="top"] .row > *, .region[data-region="centre"] .row > * {
  pointer-events: auto;
}
.region[data-region="centre"] .row {
  justify-content: center;
}
.root[data-layout="mobile"]:has(.region[data-region="centre"]) {
  align-content: end;
}
.root[data-controls="hidden"] .region:is([data-region="top"], [data-region="centre"]) {
  opacity: 0;
  visibility: hidden;
  transition: opacity var(--lux-motion-duration-medium) var(--lux-motion-easing-standard),
    visibility 0s linear var(--lux-motion-duration-medium);
}
.root[data-motion="reduced"] .region {
  transition: none;
}
.region[data-decorated]:is([data-region="bottom"], [data-region="edge"]) {
  position: relative;
}
${GLASS_STYLE}
.decoration {
  position: absolute;
  top: 0;
  left: 0;
  right: 0;
  pointer-events: none;
}
.decoration svg {
  display: block;
  width: 100%;
  fill: currentcolor;
}
.row > [part~="time-secondary"]:empty {
  display: none;
}
.row > .spacer:not(.grow) {
  flex: 0;
}
.row > .grow {
  flex: 1;
  min-width: 0;
}
.row .slot, .row > .custom {
  display: contents;
}
.region[data-region="edge"] .seekbar {
  align-items: flex-end;
}
.region[data-region="edge"] .track {
  bottom: var(--lux-spacing-tight);
  border-radius: 0;
}
.region[data-region="edge"] .seekbar input[type="range"] {
  box-sizing: border-box;
  padding-top: calc(var(--lux-target-minimum) - var(--lux-spacing-small) - var(--lux-spacing-tight) * 2);
}
.icon[data-drawn] {
  background: transparent;
  mask: none;
}
.spinner[data-drawn] {
  background: transparent;
  mask: none;
  color: var(--lux-player-button-foreground);
}
.icon svg, .spinner svg {
  display: block;
  width: 100%;
  height: 100%;
  fill: currentcolor;
}
.root[data-controls="visible"][data-theme-show] :is(.controls, .region),
.root[data-controls="hidden"][data-theme-hide] :is(.controls, .region) {
  transition: none;
}
.region[data-backdrop] {
  isolation: isolate;
  background-color: transparent !important;
}
.region[data-backdrop]:is([data-region="bottom"], [data-region="edge"]) {
  position: relative;
}
.region-backdrop {
  position: absolute;
  inset: 0;
  z-index: -1;
  border-radius: inherit;
  pointer-events: none;
}
.region:not([data-glass]) > .region-backdrop {
  background-color: var(--region-surface-colour);
}
.seek-feedback {
  position: absolute;
  top: 50%;
  left: 75%;
  width: var(--lux-spacing-extra_large);
  height: var(--lux-spacing-extra_large);
  margin: calc(var(--lux-spacing-large) * -1) 0 0 calc(var(--lux-spacing-large) * -1);
  color: var(--lux-player-button-foreground);
  z-index: var(--lux-layer-controls);
  pointer-events: none;
}
.seek-feedback[data-side="back"] {
  left: 25%;
}
.seek-feedback svg {
  display: block;
  width: 100%;
  height: 100%;
  overflow: visible;
  fill: currentcolor;
}
.decoration-layer {
  position: absolute;
  inset: 0;
  z-index: -1;
  display: flex;
  align-items: center;
  justify-content: center;
}
.decoration-layer svg {
  flex: none;
}
.error-icon {
  justify-self: center;
}
.root[data-ad] .region:is([data-region="top"], [data-region="centre"]) {
  display: none;
}
.ad-container {
  position: absolute;
  inset: 0;
  z-index: var(--lux-layer-ad_sdk_container);
  pointer-events: none;
}
.ad-container[data-active] {
  pointer-events: auto;
}
.root[data-ad] {
  --lux-ad-reserved: calc(var(--lux-ad-controls-inset) + var(--lux-target-minimum));
}
.root[data-ad] .ad-container {
  inset: 0 0 var(--lux-ad-reserved) 0;
}
.root[data-ad] .captions,
.root[data-ad] .controls :is(.progress, .time, .title, [data-chrome]) {
  display: none;
}
.root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"][data-ad] .controls {
  grid-area: 2 / 1;
  margin-block-start: var(--lux-target-minimum);
}
.root:is([data-layout="mobile"], [data-layout="tv"])[data-presentation="inline"][data-ad] :is(video, canvas, .poster, .surface) {
  height: calc(100% - var(--lux-ad-reserved));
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
.root[data-ad] .ad-band {
  top: auto;
  right: 0;
  left: 0;
  bottom: var(--lux-ad-controls-inset);
  box-sizing: border-box;
  height: var(--lux-target-minimum);
  align-items: center;
  justify-content: flex-end;
  padding-block: 0;
  border-radius: 0;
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
button[data-control="live"] {
  padding: 0 var(--lux-spacing-medium);
  color: var(--lux-color-text-secondary);
}
button[data-control="live"][data-live-edge="true"] {
  color: var(--lux-player-button-foreground);
}
button[data-control="live"][data-live-edge="true"] .icon {
  color: var(--lux-color-accent-played);
}
.time {
  min-width: calc(var(--lux-target-minimum) * 2);
  font-variant-numeric: tabular-nums;
  color: var(--lux-color-text-secondary);
}
.time .digit {
  display: inline-block;
  text-align: center;
}
.time-probe,
.inherited-probe {
  position: absolute;
  visibility: hidden;
  pointer-events: none;
  white-space: pre;
  font-variant-numeric: tabular-nums;
}
.inherited-probe {
  transition: font-family 1ms step-start allow-discrete;
}
.root[data-lux-fonts] :is(.region-host, .controls, .menu, .stats, .error, .ad-band, .rotate-hint, .spinner, .time-probe) {
  font-family: var(--lux-typography-font_family-ui);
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
  inset-inline-start: 0;
  background: var(--lux-player-seekbar-played);
}
.marker {
  width: var(--lux-spacing-tight);
  background: var(--lux-color-text-primary);
}
.ad-marker {
  position: absolute;
  top: 0;
  bottom: 0;
  min-width: var(--lux-spacing-tight);
  background: var(--lux-color-text-primary);
}
.ad-marker[data-played] {
  background: var(--lux-color-text-disabled);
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
input.volume {
  background: linear-gradient(to right, var(--lux-player-seekbar-played) var(--lux-volume-level, 0%), var(--lux-player-seekbar-track) var(--lux-volume-level, 0%)) center / 100% var(--lux-spacing-small) no-repeat;
}
:is(.controls, .region-host)[dir="rtl"] input.volume {
  background-image: linear-gradient(to left, var(--lux-player-seekbar-played) var(--lux-volume-level, 0%), var(--lux-player-seekbar-track) var(--lux-volume-level, 0%));
}
.root[data-layout="mobile"] :is(.bar:not(.row), .leading, .trailing),
.root[data-layout="tv"] .bar:not(.row) {
  flex-wrap: wrap;
}
.root[data-layout="tv"] :is(.leading, .custom, .trailing) {
  display: contents;
}
.root:is([data-layout="mobile"], [data-layout="tv"]) input.volume {
  width: min(calc(var(--lux-target-minimum) * 2), 100%);
  min-width: 0;
}
.root:is([data-layout="mobile"], [data-layout="tv"]) .time {
  min-width: min(calc(var(--lux-target-minimum) * 2), 100%);
  max-width: 100%;
  overflow-wrap: anywhere;
}
.region .row > .progress.grow {
  flex: 1 0 min(calc(var(--lux-target-minimum) * 3), 100%);
  min-width: min(calc(var(--lux-target-minimum) * 3), 100%);
}
.region .row .time {
  flex: 0 1 calc(var(--lux-target-minimum) * 2);
  min-width: auto;
  white-space: nowrap;
  overflow-wrap: normal;
}
.region .row input.volume {
  flex: 0 1 calc(var(--lux-target-minimum) * 2);
  min-width: var(--lux-target-minimum);
}
.region .row[data-wrapped] {
  flex-wrap: wrap;
}
.region .row[data-wrapped] > .progress.grow {
  order: -1;
  flex-basis: 100%;
}
.region .row[data-wrapped] .time {
  flex-basis: auto;
}
.region .row[data-wrapped] input.volume {
  flex: 1 1 var(--lux-target-minimum);
  max-width: calc(var(--lux-target-minimum) * 2);
}
.root[data-tight] .region {
  gap: var(--lux-spacing-tight);
}
.root[data-tight] .region:is([data-region="top"], [data-region="bottom"]) {
  padding-block: var(--lux-spacing-tight);
}
.root[data-tight] .region .row {
  row-gap: var(--lux-spacing-tight);
}
.menu {
  --menu-bottom: calc(var(--lux-target-minimum) * 2 + var(--lux-spacing-large));
  position: absolute;
  right: var(--lux-spacing-medium);
  bottom: var(--menu-bottom);
  z-index: var(--lux-layer-controls);
  min-width: calc(var(--lux-target-minimum) * 3);
  margin: 0;
  padding: var(--lux-spacing-small);
  list-style: none;
  border-radius: var(--lux-radius-medium);
  background: var(--lux-color-surface-overlay);
  box-shadow: var(--lux-elevation-panel);
}
.controls[dir="rtl"] + .menu {
  left: var(--lux-spacing-medium);
  right: auto;
}
.root[data-layout="mobile"] .menu {
  --menu-bottom: var(--lux-spacing-small);
}
.root:is([data-layout="mobile"], [data-layout="tv"]) .menu {
  --menu-width: calc(100% - var(--lux-spacing-medium) * 2);
  max-height: calc(100% - var(--menu-bottom) - var(--lux-spacing-small));
  min-width: min(calc(var(--lux-target-minimum) * 3), var(--menu-width));
  max-width: var(--menu-width);
  box-sizing: border-box;
  overflow: auto;
  overscroll-behavior: contain;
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
.menu [role^="menuitem"] {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: var(--lux-spacing-medium);
  min-height: var(--lux-target-minimum);
  padding: 0 var(--lux-spacing-medium);
  border-radius: var(--lux-radius-small);
  cursor: pointer;
}
.menu [role^="menuitem"]:hover, .menu [data-highlighted] {
  background: var(--lux-color-control-hover);
}
.menu [role^="menuitem"]:focus-visible {
  outline: var(--lux-spacing-tight) solid var(--lux-player-focus-ring);
  outline-offset: calc(var(--lux-spacing-tight) * -1);
}
.menu [aria-checked="true"] {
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

function adoptedSheet(document, text) {
  const sheet = new document.defaultView.CSSStyleSheet();
  sheet.replaceSync(text);
  return sheet;
}

const CAPTION_KINDS = new Set([0, 1, "subtitles", "captions"]);
const MODE_SHOWING = 2;

function isShowing(track) {
  return track.mode === MODE_SHOWING || track.mode === "showing";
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

function showLevel(input) {
  const low = Number(input.min);
  input.style.setProperty("--lux-volume-level", `${percent(Number(input.value) - low, Number(input.max) - low)}%`);
}

function defaultUiFactory(player, options) {
  return LuxUi.create(player, options);
}

function defaultCaptionsFactory(player) {
  return LuxCaptions.create(player);
}

export class LuxPlayerElement extends HTMLElement {
  static observedAttributes = ["src", "autoplay", "muted", "controls", "poster", "lang", "page-tokens"];

  #player = null;
  #fault = null;
  #listeners = [];
  #ui = null;
  #uiFactory = defaultUiFactory;
  #captionsFactory = defaultCaptionsFactory;
  #captionLayer = null;
  #captionMirror = null;
  #mirrorWanted = false;
  #uiRtl = false;
  #layout = "desktop";
  #sections = {};
  #sizeSheet = null;
  #sizeRule = "";
  #sizeRatio = null;
  #sizeSuspended = false;
  #ambient = null;
  #videoEffects = new Map();
  #glass = null;
  #root = null;
  #parts = {};
  #controlNodes = new Map();
  #customControls = new Map();
  #connected = false;
  #cueMarkers = [];
  #statsExtras = {};
  #labels = { ...DEFAULT_LABELS };
  #configuredLabels = new Set();
  #reportedPictureInPicture = false;
  #statsOn = false;
  #announced = 0;
  #playheadFrame = null;
  #pointer = null;
  #surfaceTap = null;
  #surfacePointer = null;
  #swipe = new SwipeGesture();
  #swipedAt = Number.NEGATIVE_INFINITY;
  #lastActivity = Number.NEGATIVE_INFINITY;
  #frame = null;
  #presentationController = null;
  #layoutObserver = null;
  #fitFrame = null;
  #adBreak = null;
  #adFocusReturn = null;
  #menuKey = "";
  #menuHighlight = -1;
  #swallowSpaceKeyUp = false;
  #menuWasOpen = false;
  #menuOpener = null;
  #timeText = null;
  #timeCells = null;
  #timeProbe = null;
  #timeObserver = null;
  #themeLayout = null;
  #themeSheet = null;
  #themeFonts = new ThemeFonts();
  #inheritedFontProbe = null;
  #inheritedFont = "";
  #stopInheritedFontWatch = null;
  #themeStage = null;
  #themeAnimator = null;
  #drawnIcons = new WeakMap();
  #secondaryTimeText = null;
  #environmentWatch = null;
  #environmentListener = () => {
    this.#reportEnvironment();
    this.#glass?.refresh();
  };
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

  adoptedCallback() {
    this.#adoptStyles();
    this.#loadThemeFonts();
  }

  connectedCallback() {
    this.#connected = true;
    if (this.#ui !== null) {
      this.#watchEnvironment();
      this.#reportEnvironment();
    }
    this.#presentationController.refresh();
    if (this.#ui !== null && this.#sections.animation !== undefined) {
      if (this.#themeAnimator === null) {
        this.#createAnimator();
      }
      this.#themeAnimator.skip(this.#sections.animation);
    }
    this.#applyAnimations();
    this.#glass?.resume();
    this.#applyLanguage();
    this.#themeFonts.resume();
    this.#applyThemeTokens();
    this.#syncPlayheadLoop();
    this.#render();
    this.#remeasureTimeCells();
    this.#timeObserver = new ResizeObserver(() => this.#remeasureTimeCells());
    this.#timeObserver.observe(this.#timeProbe);
  }

  disconnectedCallback() {
    this.#connected = false;
    this.#timeObserver?.disconnect();
    this.#timeObserver = null;
    this.#syncInheritedFontWatch();
    this.#themeFonts.suspend();
    this.#unwatchEnvironment();
    this.#themeAnimator?.stop();
    this.#cancelSeek();
    this.#presentationController.release();
    this.#syncPlayheadLoop();
    this.#syncCaptions();
    this.#setCaptionMirroring(false);
    this.#ambient?.setRequested(false);
    this.#glass?.suspend();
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
      } else {
        this.#renderMenu();
      }
    } else if (name === "poster") {
      this.#updatePoster();
    } else if (name === "page-tokens") {
      this.#applyThemeTokens();
      this.#applySurfaces();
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

  registerControl(control) {
    const name = control?.name;
    if (typeof name !== "string" || name === "" || this.#customControls.has(name)) {
      throw new TypeError(`Cannot register control ${String(name)}`);
    }
    const id = this.#ui?.registerControl(control) ?? null;
    this.#customControls.set(name, { control: { ...control }, changes: {} });
    return id;
  }

  registerVideoEffect(effect) {
    const { status, entry } = ambientEffectRegistration(effect);
    if (entry !== null) {
      this.#videoEffects.set(entry.name, entry);
      this.#ambient?.refresh();
    }
    return status;
  }

  updateControl(name, changes = {}) {
    const entry = this.#customControls.get(name);
    if (entry === undefined) {
      throw new TypeError(`Unknown control ${String(name)}`);
    }
    this.#ui?.updateControl(name, changes);
    for (const key of ["visible", "enabled", "pressed"]) {
      if (changes[key] !== undefined) {
        entry.changes[key] = changes[key];
      }
    }
  }

  get videoElement() {
    return this.#parts.video;
  }

  get adContainer() {
    return this.#parts.adContainer;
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

  get isAtLiveEdge() {
    return this.#player === null ? false : this.#player.isAtLiveEdge === true;
  }

  get liveLatency() {
    return this.#player === null ? Number.NaN : (this.#player.liveLatency ?? Number.NaN);
  }

  get targetLatency() {
    return this.#player === null ? Number.NaN : (this.#player.targetLatency ?? Number.NaN);
  }

  seekToLive() {
    return this.#player === null ? false : this.#player.seekToLive?.() === true;
  }

  get contentTime() {
    return this.#player?.contentTime ?? this.currentTime;
  }

  seekToContentTime(seconds) {
    return this.#player === null ? false : this.#player.seekToContentTime?.(seconds) === true;
  }

  get adBreaks() {
    return this.#player === null ? [] : (this.#player.adBreaks ?? []);
  }

  get currentAdBreak() {
    return this.#player === null ? null : (this.#player.currentAdBreak ?? null);
  }

  get currentAdBreakTime() {
    return this.#player === null ? Number.NaN : (this.#player.currentAdBreakTime ?? Number.NaN);
  }

  setStitchedAdBreaks(breaks) {
    return this.#player === null ? false : this.#player.setStitchedAdBreaks?.(breaks) === true;
  }

  setServerGuidedAdBreaks(breaks) {
    return this.#player === null ? false : this.#player.setServerGuidedAdBreaks?.(breaks) === true;
  }

  setClientSideAdBreaks(breaks) {
    return this.#player === null ? false : this.#player.setClientSideAdBreaks?.(breaks) === true;
  }

  reportClientSideAdBreak(id, time) {
    return this.#player === null ? false : this.#player.reportClientSideAdBreak?.(id, time) === true;
  }

  endClientSideAdBreak() {
    this.#player?.endClientSideAdBreak?.();
  }

  setAdTimeMapping(mapping) {
    this.#player?.setAdTimeMapping?.(mapping);
  }

  setTimedMetadataListener(listener) {
    this.#player?.setTimedMetadataListener?.(listener);
  }

  canSkipAdBreak() {
    return this.#player === null ? false : this.#player.canSkipAdBreak?.() === true;
  }

  skipAdBreak() {
    return this.#player === null ? false : this.#player.skipAdBreak?.() === true;
  }

  handFocusToAd(moveFocus, { requested = false } = {}) {
    const inside = this.#root.getRootNode().activeElement;
    if (inside !== null && this.adContainer.contains(inside)) {
      return moveFocus() === true;
    }
    const tv = this.#layout === "tv";
    const allowed = requested
      || (inside === null ? tv && this.#pageHasNoFocus() : tv || inside.matches(":focus-visible"));
    if (!allowed) {
      return false;
    }
    const previous = inside ?? (this.#pageHasNoFocus() ? this.#root : this.ownerDocument.activeElement);
    if (moveFocus() !== true) {
      return false;
    }
    this.#adFocusReturn = previous;
    return true;
  }

  returnFocusFromAd() {
    const target = this.#adFocusReturn;
    if (target === null) {
      return false;
    }
    this.#adFocusReturn = null;
    const inside = this.#root.getRootNode().activeElement;
    if (inside === null ? !this.#pageHasNoFocus() : !this.adContainer.contains(inside)) {
      return false;
    }
    target.focus({ preventScroll: true });
    if (target.getRootNode().activeElement !== target) {
      this.#root.focus({ preventScroll: true });
    }
    return true;
  }

  #pageHasNoFocus() {
    const active = this.ownerDocument.activeElement;
    return active === null || active === this.ownerDocument.body;
  }

  reportAdEvent(event) {
    this.#rememberAdEvent(event);
    return this.#forwardAdEvent(this.#ui, event);
  }

  setAdRestrictionListener(listener) {
    this.#player?.setAdRestrictionListener?.(listener);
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
    this.#configuredLabels = new Set(Object.keys(value ?? {}));
    this.#labels = { ...DEFAULT_LABELS, ...(value ?? {}) };
    this.#render();
    if (this.#root !== null) {
      this.#renderControls();
      this.#renderMenu();
    }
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
    this.#adBreak = null;
    this.#adFocusReturn = null;
    this.#listeners = [];
    this.#player = null;
    this.#fault = null;
    this.#render();
  }

  #setIcon(node, token) {
    node.setAttribute("data-icon", token);
    const file = ICON_FILES[token];
    const drawing = file === undefined
      ? undefined
      : this.#sections.theme_icons?.icons?.[file.slice(0, -".svg".length)];
    if (drawing !== undefined) {
      if (this.#drawnIcons.get(node) !== drawing) {
        const picture = themeIcon(this.ownerDocument, drawing);
        if (picture !== null) {
          this.#drawnIcons.set(node, drawing);
          node.replaceChildren(picture);
        }
      }
      if (this.#drawnIcons.get(node) === drawing) {
        node.hidden = false;
        node.setAttribute("data-drawn", "");
        node.style.removeProperty("--lux-icon");
        return true;
      }
    }
    this.#drawnIcons.delete(node);
    node.removeAttribute("data-drawn");
    node.replaceChildren();
    if (file === undefined) {
      node.hidden = true;
      node.style.removeProperty("--lux-icon");
      return false;
    }
    node.hidden = false;
    node.style.setProperty("--lux-icon", `url("${iconUrl(token)}")`);
    return true;
  }

  #redrawIcons() {
    for (const node of this.#root.querySelectorAll("[data-icon]")) {
      const spinnerHidden = node === this.#parts.spinner && node.hidden;
      this.#setIcon(node, node.getAttribute("data-icon"));
      if (spinnerHidden) {
        node.hidden = true;
      }
    }
  }

  #adoptStyles() {
    this.#themeSheet = adoptedSheet(this.ownerDocument, ":host {}");
    this.#sizeSheet = adoptedSheet(this.ownerDocument, this.#sizeRule);
    this.shadowRoot.adoptedStyleSheets = [
      adoptedSheet(this.ownerDocument, STYLE), this.#themeSheet, this.#sizeSheet,
    ];
  }

  #loadThemeFonts() {
    this.#themeFonts.load(this.ownerDocument, this.#sections.theme_fonts?.fonts);
    if (!this.#connected) {
      this.#themeFonts.suspend();
    }
    this.#applyThemeTokens();
  }

  #applyThemeTokens() {
    const style = this.#themeSheet.cssRules[0].style;
    style.cssText = "";
    const families = this.#themeFonts.families;
    const themed = !this.hasAttribute("page-tokens");
    this.#root.toggleAttribute("data-lux-fonts", themed && families.size > 0);
    this.#syncInheritedFontWatch();
    if (!themed) {
      return;
    }
    this.#inheritedFont = families.size > 0 && this.isConnected
      ? this.ownerDocument.defaultView?.getComputedStyle(this).fontFamily ?? "" : "";
    const fontOptions = { families, inherited: this.#inheritedFont };
    for (const [name, value] of tokenProperties(this.#sections.theme_tokens?.tokens, fontOptions)) {
      style.setProperty(name, value);
    }
  }

  #syncInheritedFontWatch() {
    const view = this.ownerDocument.defaultView;
    const needed = this.#connected && this.#root.hasAttribute("data-lux-fonts")
      && view !== null && !view.CSS.supports("transition-behavior", "allow-discrete");
    if (!needed) {
      this.#stopInheritedFontWatch?.();
      this.#stopInheritedFontWatch = null;
    } else if (this.#stopInheritedFontWatch === null) {
      const update = () => {
        if (view.getComputedStyle(this).fontFamily !== this.#inheritedFont) {
          this.#applyThemeTokens();
        }
      };
      const mutations = new view.MutationObserver(update);
      for (let node = this; node !== null; node = node.assignedSlot ?? node.parentElement ?? node.getRootNode().host ?? null) {
        mutations.observe(node, { attributes: true });
      }
      const resize = new view.ResizeObserver(update);
      resize.observe(this.#inheritedFontProbe);
      this.#stopInheritedFontWatch = () => {
        mutations.disconnect();
        resize.disconnect();
      };
    }
  }

  #applySurfaces() {
    const layout = this.#sections.layout;
    if (!this.#themeLayout.active || layout === undefined) {
      this.#glass.show([]);
      return;
    }
    const surfaces = this.#sections.theme_surfaces?.surfaces ?? {};
    const pageTokens = this.hasAttribute("page-tokens");
    const glass = [];
    for (const { region, surface } of layout.regions) {
      const node = this.#themeLayout.region(region);
      if (node === null) {
        continue;
      }
      this.#decorateRegion(node, surface === null ? undefined : surfaces[surface]?.decoration);
      let colour = surface === null ? null : surfaceColor(surfaces[surface]);
      if (colour !== null && pageTokens) {
        colour = "var(--lux-color-surface-scrim)";
      }
      if (colour === null) {
        node.style.removeProperty("background-color");
        node.style.removeProperty("--region-surface-colour");
      } else {
        node.style.setProperty("background-color", colour);
        node.style.setProperty("--region-surface-colour", colour);
      }
      const recipe = surface === null || pageTokens
        ? null : glassRecipe(surfaces[surface], this.#sections.theme_surfaces?.filters);
      if (recipe !== null) {
        glass.push({ node, recipe, fallback: colour });
      }
    }
    this.#glass.show(glass);
  }

  #decorateRegion(region, name) {
    region.querySelector(":scope > .decoration")?.remove();
    region.removeAttribute("data-decorated");
    const drawing = name === undefined ? undefined : this.#sections.theme_icons?.decorations?.[name];
    const picture = themeIcon(this.ownerDocument, drawing);
    if (picture === null) {
      return;
    }
    picture.setAttribute("preserveAspectRatio", "none");
    picture.style.setProperty("height", `${drawing.view_box[3]}px`);
    region.setAttribute("data-decorated", "");
    region.prepend(element("div", { class: "decoration", "aria-hidden": "true" }, [picture]));
  }

  #createAnimator() {
    this.#themeStage = new ThemeStage({
      document: this.ownerDocument,
      root: this.#root,
      parts: this.#parts,
      controlIcon: (name) => this.#controlNodes.get(name)?.icon ?? null,
      region: (name) => this.#themeLayout.region(name),
      holds: () => [this.#parts.controls, ...this.#root.querySelectorAll(".region")],
      icon: (name) => this.#sections.theme_icons?.icons?.[name],
      decoration: (name) => this.#sections.theme_icons?.decorations?.[name],
      iconName: (token) => ICON_FILES[token]?.slice(0, -".svg".length),
    });
    this.#themeAnimator = new ThemeAnimator({ view: this.ownerDocument.defaultView, stage: this.#themeStage });
  }

  #markThemeMotion() {
    const animations = this.#sections.theme_animations?.animations ?? {};
    const supported = typeof this.#root.animate === "function";
    this.#root.toggleAttribute("data-theme-show", supported && Object.hasOwn(animations, "controls.show"));
    this.#root.toggleAttribute("data-theme-hide", supported && Object.hasOwn(animations, "controls.hide"));
  }

  #syncErrorIcon() {
    const shown = !this.#parts.error.hidden && this.#sections.theme_animations?.slots?.includes("error") === true;
    if (shown && this.#themeStage === null) {
      this.#createAnimator();
    }
    this.#themeStage?.showError(shown);
  }

  #applyAnimations() {
    if (this.#ui === null || !this.#connected || this.#sections.animation === undefined
      || typeof this.#root.animate !== "function") {
      return;
    }
    if (this.#themeAnimator === null) {
      this.#createAnimator();
    }
    try {
      this.#themeAnimator.update(this.#sections.animation, this.#sections.theme_animations?.animations,
        this.#sections.modes?.chrome_visible);
    } catch (error) {
      this.#reportUiError(error);
    }
  }

  #applyThemeLayout() {
    const layout = this.#sections.layout;
    const parts = this.#parts;
    const active = layout?.active === true;
    if (active) {
      if (!this.#themeLayout.active) {
        parts.progress.remove();
        parts.bar.remove();
      }
      this.#themeLayout.build(layout);
      parts.controls.setAttribute("data-themed", "");
    } else if (this.#themeLayout.active) {
      this.#themeLayout.reset();
      parts.controls.removeAttribute("data-themed");
      parts.bar.replaceChildren(parts.leading, parts.time, parts.spacer, parts.custom, parts.trailing);
      parts.controls.replaceChildren(parts.progress, parts.bar);
    }
    this.#timeText = null;
    this.#secondaryTimeText = null;
  }

  #watchEnvironment() {
    if (this.#environmentWatch !== null || !this.#connected) {
      return;
    }
    const queries = typeof globalThis.matchMedia === "function"
      ? CONTEXT_QUERIES.map((query) => globalThis.matchMedia(query))
      : [];
    for (const query of queries) {
      query.addEventListener("change", this.#environmentListener);
    }
    const observer = typeof globalThis.MutationObserver === "function"
      ? new globalThis.MutationObserver(this.#environmentListener)
      : null;
    for (const target of [this, this.ownerDocument.documentElement]) {
      observer?.observe(target, { attributes: true, attributeFilter: [...CONTEXT_ATTRIBUTES] });
    }
    this.#environmentWatch = { queries, observer };
  }

  #unwatchEnvironment() {
    const watch = this.#environmentWatch;
    if (watch === null) {
      return;
    }
    this.#environmentWatch = null;
    for (const query of watch.queries) {
      query.removeEventListener("change", this.#environmentListener);
    }
    watch.observer?.disconnect();
  }

  #contexts() {
    const root = this.ownerDocument.documentElement;
    return themeContexts({
      attribute: (name) => this.getAttribute(name) ?? root.getAttribute(name),
      matches: (query) => globalThis.matchMedia?.(query).matches === true,
      motion: motionContext(this.#setting("ui.motion.reduce")),
    });
  }

  #reportEnvironment() {
    const ui = this.#ui;
    if (ui === null) {
      return;
    }
    const matches = (query) => globalThis.matchMedia?.(query).matches === true;
    try {
      ui.reportContexts?.(this.#contexts());
      ui.reportGamut?.(preferredGamut(matches, (property, value) => globalThis.CSS?.supports(property, value) === true));
    } catch (error) {
      this.#reportUiError(error);
    }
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
    return this.getAttribute("lang") ?? globalThis.navigator?.language ?? "en";
  }

  #text(key, args = {}) {
    try {
      return uiString(key, args, this.#locale());
    } catch {
      return key;
    }
  }

  #label(key, args = {}) {
    const override = LABEL_OVERRIDES[key];
    if (override !== undefined &&
        (this.#configuredLabels.has(override) || this.#labels[override] !== DEFAULT_LABELS[override])) {
      return this.#labels[override];
    }
    return this.#text(key, args);
  }

  #nodeLabel(node) {
    return this.#label(node.label_key, node.label_args ?? {});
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
    const attribute = this.getAttribute("src");
    if (attribute === null || attribute === "") {
      return;
    }
    const source = resolveSourceUrl(attribute, this.baseURI);
    if (this.#player.src !== source) {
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
      ui = this.#uiFactory(this.#player, { layout, rtl, drawsThemeLayout: true });
    } catch (error) {
      this.#reportUiError(error);
      return;
    }
    this.#ui = ui;
    this.#reportedPictureInPicture = false;
    this.#layout = layout;
    this.#uiRtl = rtl;
    this.#sections = {};
    this.#announced = 0;
    ui.addEventListener("frame", this.#frameListener);
    ui.addEventListener("effect", this.#effectListener);
    this.#presentationController.attach();
    this.#observeLayout();
    this.#root.setAttribute("data-layout", layout);
    this.#createCaptionLayer();
    this.#restoreControls(ui);
    this.#restoreAdBreak(ui);
    this.#watchEnvironment();
    this.#reportEnvironment();
    this.#applyFrame(ui.takeFrame());
  }

  #restoreControls(ui) {
    for (const [name, entry] of this.#customControls) {
      try {
        ui.registerControl(entry.control);
        if (Object.keys(entry.changes).length > 0) {
          ui.updateControl(name, entry.changes);
        }
      } catch (error) {
        this.#reportUiError(error);
      }
    }
  }

  #rememberAdEvent(event) {
    const type = event?.type;
    if (type === "adbreakstart" || type === "adstart") {
      this.#adBreak = { start: event, progress: null, skippable: null, pause: null };
    } else if (type === "adbreakend" || type === "alladscompleted") {
      this.#adBreak = null;
    } else if (this.#adBreak !== null) {
      if (type === "adprogress") {
        this.#adBreak.progress = event;
      } else if (type === "adskippablestatechange") {
        this.#adBreak.skippable = event;
      } else if (type === "adpause") {
        this.#adBreak.pause = event;
      } else if (type === "adresume") {
        this.#adBreak.pause = null;
      }
    }
  }

  #forwardAdEvent(ui, event) {
    if (ui === null || typeof ui.reportAdEvent !== "function") {
      return false;
    }
    try {
      ui.reportAdEvent(event);
      return true;
    } catch (error) {
      this.#reportUiError(error);
      return false;
    }
  }

  #restoreAdBreak(ui) {
    if (this.#adBreak === null) {
      return;
    }
    const { start, progress, skippable, pause } = this.#adBreak;
    for (const event of [start, progress, skippable, pause]) {
      if (event !== null) {
        this.#forwardAdEvent(ui, event);
      }
    }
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
    this.#captionLayer = new CaptionLayer(this.#parts.captions, {
      source, occupiedRects: () => this.#captionObstacles(), reduceMotion: () => this.#reducesMotion(),
    });
    this.#syncCaptions();
    this.#syncCaptionMirror();
  }

  #disposeCaptionLayer() {
    const layer = this.#captionLayer;
    if (layer === null) {
      return;
    }
    this.#captionLayer = null;
    this.#captionMirror?.dispose();
    this.#captionMirror = null;
    layer.dispose();
  }

  #setCaptionMirroring(enabled) {
    this.#mirrorWanted = enabled;
    this.#syncCaptionMirror();
  }

  #syncCaptionMirror() {
    const layer = this.#captionLayer;
    if (!this.#mirrorWanted || layer === null) {
      this.#captionMirror?.stop();
      return;
    }
    if (this.#captionMirror === null) {
      this.#captionMirror = new CaptionMirror(this.#parts.video, {
        source: layer.source,
        label: this.#labels.captions,
      });
    }
    this.#captionMirror.start();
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
  }

  #captionObstacles() {
    const parts = this.#parts;
    const frame = parts.captions.getBoundingClientRect();
    if (frame.width <= 0 || frame.height <= 0) return [];
    const sx = parts.captions.clientWidth / frame.width;
    const sy = parts.captions.clientHeight / frame.height;
    const rectangles = [];
    const view = this.ownerDocument.defaultView;
    const addBox = (box) => {
      if (box.width > 0 && box.height > 0) {
        rectangles.push({ x: (box.left - frame.left) * sx, y: (box.top - frame.top) * sy,
          width: box.width * sx, height: box.height * sy });
      }
    };
    const visible = (node) => {
      if (node.hidden) return false;
      if (node.checkVisibility) return node.checkVisibility({ checkOpacity: true, checkVisibilityCSS: true });
      if (view.getComputedStyle(node).visibility !== "visible") return false;
      for (let parent = node; parent; parent = parent.assignedSlot ?? parent.parentElement) {
        if (view.getComputedStyle(parent).opacity === "0") return false;
      }
      return true;
    };
    const publish = (node) => {
      if (visible(node)) addBox(node.getBoundingClientRect());
    };
    for (const node of [parts.adBand, parts.spinner, parts.stats, parts.error, parts.menu, parts.rotateHint]) {
      publish(node);
    }
    const publishGroup = (group, selector) => {
      const bounds = { left: Infinity, top: Infinity, right: -Infinity, bottom: -Infinity };
      const include = (node) => {
        if (!visible(node)) return;
        const box = node.getBoundingClientRect();
        if (box.width <= 0 || box.height <= 0) return;
        bounds.left = Math.min(bounds.left, box.left);
        bounds.top = Math.min(bounds.top, box.top);
        bounds.right = Math.max(bounds.right, box.right);
        bounds.bottom = Math.max(bounds.bottom, box.bottom);
      };
      if (paintsSurface(view.getComputedStyle(group))) include(group);
      for (const node of group.querySelectorAll(selector)) include(node);
      const backdrop = group.querySelector(".region-backdrop");
      if (backdrop && paintsSurface(view.getComputedStyle(backdrop))) include(backdrop);
      addBox({ left: bounds.left, top: bounds.top, width: bounds.right - bounds.left,
        height: bounds.bottom - bounds.top });
    };
    if (!this.#themeLayout.active) {
      publishGroup(parts.controls, "button, .seekbar, .volume, .time");
    } else {
      for (const region of this.#root.querySelectorAll(".region")) {
        publishGroup(region, ".glass, .decoration svg, button, .seekbar, .volume, .time, .title");
      }
    }
    for (const node of this.#root.querySelectorAll(".seek-feedback > svg, .decoration-layer > svg")) publish(node);
    const publishOverlay = (node) => {
      const css = view.getComputedStyle(node);
      if (css.display === "none" || css.opacity === "0") return;
      const replaced = node.matches("img,svg,video,canvas,iframe,object,embed,input,select,textarea,meter,progress");
      if (replaced || paintsSurface(css)) {
        publish(node);
      } else if (css.visibility === "visible") {
        for (const child of node.childNodes) {
          if (child.nodeType !== 3 || !child.textContent.trim()) continue;
          const range = this.ownerDocument.createRange();
          range.selectNodeContents(child);
          for (const box of range.getClientRects()) addBox(box);
        }
      }
      if (!replaced) {
        for (const child of node.children) publishOverlay(child);
      }
    };
    for (const node of parts.overlaySlot.assignedElements({ flatten: true })) publishOverlay(node);
    return rectangles;
  }

  #disposeUi() {
    this.#surfaceTap = null;
    this.#surfacePointer = null;
    const ui = this.#ui;
    if (ui === null) {
      return;
    }
    this.#ui = null;
    this.#mirrorWanted = false;
    this.#unwatchEnvironment();
    this.#themeAnimator?.reset();
    this.#themeStage?.showError(false);
    delete this.#sections.animation;
    delete this.#sections.theme_animations;
    this.#markThemeMotion();
    this.#disposeCaptionLayer();
    ui.removeEventListener("frame", this.#frameListener);
    ui.removeEventListener("effect", this.#effectListener);
    this.#presentationController.detach();
    this.#layoutObserver?.disconnect();
    this.#layoutObserver = null;
    if (this.#fitFrame !== null) {
      globalThis.cancelAnimationFrame?.(this.#fitFrame);
      this.#fitFrame = null;
    }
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
    this.#clearSize();
    for (const entry of this.#controlNodes.values()) {
      entry.node.remove();
    }
    this.#controlNodes.clear();
    this.#applyThemeLayout();
    this.#loadThemeFonts();
    this.#applySurfaces();
    this.#redrawIcons();
    this.#menuKey = "";
    this.#menuHighlight = -1;
    this.#menuWasOpen = false;
    this.#menuOpener = null;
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
    this.#adoptStyles();
    const video = element("video", { part: "video", playsinline: "", "webkit-playsinline": "", disablepictureinpicture: "" });
    video.playsInline = true;
    video.controls = false;
    const canvas = element("canvas", { part: "canvas", hidden: "" });
    const poster = element("img", { part: "poster", class: "poster", alt: "", hidden: "" });
    const surface = element("div", { part: "surface", class: "surface" }, [video, canvas, poster]);
    const captions = element("div", { part: "captions", class: "captions" }, [element("slot", { name: "captions" })]);
    const overlaySlot = element("slot", { name: "overlay" });
    const overlay = element("div", { part: "overlay", class: "overlay" }, [overlaySlot]);
    const spinnerIcon = element("div", { part: "spinner", class: "spinner", role: "status", hidden: "" });
    const errorTitle = element("div", { class: "error-title" });
    const errorMessage = element("div", { class: "error-message" });
    const error = element("div", { part: "error", class: "error", role: "alert", hidden: "" }, [errorTitle, errorMessage]);
    const adBand = element("div", { part: "ad-band", class: "ad-band", hidden: "" });
    const adContainer = element("div", { part: "ad-container", class: "ad-container" });
    const stats = element("dl", { part: "stats", class: "stats", hidden: "" });

    const time = element("span", { part: "time", class: "time", dir: "ltr" });
    const timeSecondary = element("span", { part: "time time-secondary", class: "time", dir: "ltr" });
    const statsButton = element("button", {
      part: "button stats-button", type: "button", "data-chrome": "stats", "aria-pressed": "false",
    }, [iconNode()]);
    const custom = element("div", { class: "custom" }, [statsButton]);

    const buffered = element("div", { class: "buffers" });
    const played = element("div", { part: "seekbar-played", class: "played" });
    const markers = element("div", { class: "markers" });
    const track = element("div", { part: "seekbar-track", class: "track" }, [buffered, played, markers]);
    const seek = element("input", {
      part: "seek", type: "range", min: "0", max: "1", step: "0.01", value: "0", "data-control": "seek_bar", tabindex: "0", disabled: "",
    });
    const seekbar = element("div", { part: "seekbar", class: "seekbar" }, [track, seek]);

    const progress = element("div", { class: "progress" });
    const leading = element("div", { class: "leading" });
    const trailing = element("div", { class: "trailing" });
    const spacer = element("span", { class: "spacer" });
    const bar = element("div", { part: "bar", class: "bar" }, [leading, time, spacer, custom, trailing]);
    const controls = element("div", { part: "controls", class: "controls", role: "group", dir: "ltr" }, [progress, bar]);
    const menuList = element("ul", { role: "menu" });
    const menu = element("div", { part: "menu", class: "menu", hidden: "" }, [menuList]);
    const politeLive = element("div", { class: "sr-only", role: "status", "aria-live": "polite" });
    const assertiveLive = element("div", { class: "sr-only", "aria-live": "assertive", "aria-atomic": "true" });

    const rotateHint = element("div", { part: "rotate-hint", class: "rotate-hint", role: "status", hidden: "" });
    const topRegions = element("div", { class: "region-host", dir: "ltr" });
    const centreRegions = element("div", { class: "region-host", dir: "ltr" });
    const root = element("div", { id: "root", part: "root", class: "root", tabindex: "0", role: "group", "data-controls": "visible" }, [
      surface, captions, overlay, spinnerIcon, error, adBand, stats, rotateHint, topRegions, centreRegions, controls, menu,
      adContainer, politeLive, assertiveLive,
    ]);
    const frame = element("dialog", { part: "frame", class: "frame", role: "presentation" }, [root]);
    shadow.append(frame);
    this.#root = root;
    this.#frame = frame;
    this.#timeProbe = element("span", { class: "time-probe", "aria-hidden": "true" },
      [..."0123456789"].map((digit) => element("span", {}, [digit])));
    this.#inheritedFontProbe = element("span", { class: "inherited-probe", "aria-hidden": "true" }, ["mmmmmmmmlli0123456789"]);
    this.#inheritedFontProbe.addEventListener("transitionrun", (event) => {
      if (event.propertyName === "font-family" && this.#root.hasAttribute("data-lux-fonts")) {
        this.#applyThemeTokens();
      }
    });
    root.append(this.#timeProbe, this.#inheritedFontProbe);
    this.#parts = {
      video, canvas, poster, captions, overlaySlot, spinner: spinnerIcon, error, errorTitle, errorMessage, adBand, adContainer, stats, statsButton,
      rotateHint, buffered, played, markers, seek, seekbar, track, controls, menu, menuList, politeLive,
      assertiveLive, bar, progress, leading, trailing, time, timeSecondary, custom, spacer, topRegions, centreRegions,
    };
    this.#themeLayout = new ThemeLayout({
      element,
      hosts: { top: topRegions, centre: centreRegions, bottom: controls, edge: controls },
      fixed: { time, timeSecondary, chrome: custom },
    });
    this.#setIcon(spinnerIcon, "icon.spinner");

    root.addEventListener("pointermove", (event) => this.#onPointerMove(event));
    for (const chrome of [controls, topRegions, centreRegions]) {
      chrome.addEventListener("pointerenter", (event) => this.#onPointerEnter(event, "POINTER_ENTERED"), chrome !== controls);
      chrome.addEventListener("pointerleave", (event) => this.#onPointerEnter(event, "POINTER_LEFT"), chrome !== controls);
    }
    root.addEventListener("keydown", (event) => this.#onKeyDown(event));
    root.addEventListener("keyup", (event) => this.#onKeyUp(event));
    root.addEventListener("focusin", (event) => this.#onFocusIn(event));
    root.addEventListener("pointerdown", (event) => {
      if (!surface.contains(event.target)) {
        this.#surfaceTap = null;
        this.#surfacePointer = null;
      }
    });
    root.addEventListener("pointercancel", () => {
      this.#surfaceTap = null;
      this.#surfacePointer = null;
    });
    surface.addEventListener("click", (event) => this.#onSurfaceClick(event));
    surface.addEventListener("pointerdown", (event) => this.#onSurfacePointerDown(event));
    surface.addEventListener("pointerup", (event) => {
      this.#surfacePointer = event.pointerType;
      this.#onSurfacePointerUp(event);
    });
    surface.addEventListener("pointercancel", () => this.#swipe.cancel());
    seekbar.addEventListener("pointerdown", (event) => this.#onSeekPointerDown(event));
    seekbar.addEventListener("pointermove", (event) => this.#onSeekPointerMove(event));
    seekbar.addEventListener("pointerup", (event) => this.#onSeekPointerUp(event));
    seekbar.addEventListener("pointercancel", (event) => this.#onSeekPointerCancel(event));
    seekbar.addEventListener("lostpointercapture", (event) => this.#onSeekPointerCancel(event));
    seek.addEventListener("input", () => this.#send("SEEK_TO_FRACTION", { value: clamp(Number(seek.value), 0, 1) }));
    this.#presentationController = new PresentationController({
      host: this,
      frame,
      frameLabelledBy: root.id,
      video,
      canvas,
      setting: (key) => this.#setting(key),
      adActive: () => this.#sections.modes?.ad.active === true,
      videoVisible: () => !video.hidden,
      requestElement: (options) => this.#requestNativeFullscreen(options),
      report: (presentation) => this.#reportPresentation(presentation),
      emit: (type, detail) => this.dispatchEvent(new CustomEvent(type, { detail })),
      intent: (kind) => this.#send(kind),
      phone: () => isPhone(),
      hint: (visible) => {
        rotateHint.hidden = !visible;
        rotateHint.textContent = visible ? this.#labels.rotateHint : "";
      },
    });
    this.#ambient = new AmbientFill({
      surface,
      video,
      picture: canvas,
      setting: (key) => this.#setting(key),
      filters: () => this.#themeFilters(),
      effects: () => this.#videoEffects,
      playing: () => this.#sections.modes?.phase === "playing",
      droppedFrames: () => this.#droppedFrames(),
      fit: () => this.#root.getAttribute("data-fit") ?? "contain",
    });
    this.#glass = new GlassSurfaces({
      video,
      setting: (key) => this.#setting(key),
      highContrast: () => this.#contexts().contrast === "high",
    });
    statsButton.addEventListener("click", () => {
      this.#statsOn = !this.#statsOn;
      this.#renderStats();
      this.#renderChrome();
    });
    menu.addEventListener("click", (event) => this.#onMenuClick(event));
    this.#applyLanguage();
    this.#updatePoster();
    this.#renderChrome();
  }

  #onPlayerEvent(type, event) {
    this.#glass.refresh();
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
    if (type === "loadstart" || type === "emptied") {
      this.#surfaceTap = null;
      this.#surfacePointer = null;
      this.#ambient.newLoad();
    }
    this.#renderChrome();
    this.#renderStats();
  }

  #droppedFrames() {
    try {
      return this.#player?.getStatistics?.().droppedFrames;
    } catch {
      return undefined;
    }
  }

  #themeFilters() {
    try {
      return this.#ui?.section("theme_surfaces").filters;
    } catch {
      return undefined;
    }
  }

  #applyFrame(frame) {
    const ui = this.#ui;
    if (ui === null || frame === null || frame === undefined) {
      return;
    }
    const dirty = new Set();
    for (const [name, index] of SECTION_INDICES) {
      if (((frame.changed >> index) & 1) === 1) {
        this.#sections[name] = ui.section(name);
        dirty.add(name);
      }
    }
    this.#applySections(dirty);
  }

  #applySections(dirty) {
    if (dirty.size === 0) {
      return;
    }
    if (dirty.has("theme_animations")) {
      this.#themeAnimator?.stop();
    }
    const tabbingFromMenu = this.#parts.menu.inert;
    if (dirty.has("size")) {
      this.#applySize();
    }
    if (dirty.has("theme_fonts")) {
      this.#loadThemeFonts();
    } else if (dirty.has("theme_tokens")) {
      this.#applyThemeTokens();
    }
    if (dirty.has("theme_icons")) {
      this.#redrawIcons();
    }
    const focused = this.#root.getRootNode().activeElement;
    if (dirty.has("theme_animations")) {
      this.#markThemeMotion();
    }
    if (dirty.has("theme_animations") || dirty.has("theme_icons")) {
      this.#syncErrorIcon();
    }
    if (dirty.has("layout")) {
      this.#applyThemeLayout();
    }
    if (dirty.has("layout") || dirty.has("theme_surfaces") || dirty.has("theme_icons")) {
      this.#applySurfaces();
    }
    if (dirty.has("modes")) {
      this.#applyMotion();
      this.#renderModes();
    }
    if (dirty.has("controls") || dirty.has("layout")) {
      this.#renderControls();
    }
    if (dirty.has("layout") && focused !== null && focused !== undefined && focused.isConnected
      && focused !== this.#root.getRootNode().activeElement) {
      focused.focus({ preventScroll: true });
    }
    if (dirty.has("seek_bar") || dirty.has("controls") || dirty.has("modes") || dirty.has("layout")
      || dirty.has("progress")) {
      this.#renderSeek();
    }
    if (dirty.has("menu") || dirty.has("controls")) {
      this.#renderMenu();
    }
    if (dirty.has("layout") || dirty.has("controls") || dirty.has("modes")) {
      this.#fitThemeLayout();
    }
    if (dirty.has("menu") || dirty.has("controls") || dirty.has("modes")) {
      this.#syncCaptions();
    }
    if (!tabbingFromMenu && (dirty.has("focus") || dirty.has("menu") || dirty.has("controls"))) {
      this.#applyFocus();
    }
    if (dirty.has("announcements")) {
      this.#renderAnnouncements();
    }
    if (dirty.has("theme_surfaces")) {
      this.#ambient.refresh();
    }
    this.#renderStats();
    this.#syncPlayheadLoop();
    this.#glass.refresh();
    if (["animation", "theme_animations", "theme_icons", "layout", "controls", "modes"].some((name) => dirty.has(name))) {
      this.#applyAnimations();
    }
  }

  #applySize() {
    const size = this.#sections.size;
    if (!size.active) {
      this.#sizeSuspended = true;
      return;
    }
    const ratio = `${size.aspect_ratio.width} / ${size.aspect_ratio.height}`;
    const animate = this.#sizeRatio !== null && !this.#sizeSuspended && !this.#reducesMotion();
    this.#sizeSuspended = false;
    if (ratio === this.#sizeRatio) {
      return;
    }
    this.#sizeRatio = ratio;
    this.#sizeRule = `:host { aspect-ratio: ${ratio}; transition: ${animate ? SIZE_TRANSITION : "none"}; contain: layout style; clip-path: inset(0); }`;
    this.#sizeSheet.replaceSync(this.#sizeRule);
    this.#frame.setAttribute("data-sized", "");
    this.#root.setAttribute("data-sized", "");
  }

  #clearSize() {
    this.#sizeRatio = null;
    this.#sizeSuspended = false;
    this.#sizeRule = "";
    this.#sizeSheet.replaceSync("");
    this.#frame.removeAttribute("data-sized");
    this.#root.removeAttribute("data-sized");
  }

  #reducesMotion() {
    const context = motionContext(this.#setting("ui.motion.reduce"));
    if (context !== null) {
      return context === "reduced";
    }
    return globalThis.matchMedia?.("(prefers-reduced-motion: reduce)").matches === true;
  }

  #renderModes() {
    const parts = this.#parts;
    const modes = this.#sections.modes;
    if (modes === undefined || this.#fault !== null) {
      parts.spinner.hidden = true;
      parts.adBand.hidden = true;
      this.#renderFailure(this.#fault === null ? null : { code: this.#fault.luxCode });
      this.#updatePoster();
      this.#ambient.setRequested(false);
      return;
    }
    for (const chrome of [parts.controls, parts.topRegions, parts.centreRegions]) {
      chrome.dir = modes.control_bar_rtl ? "rtl" : "ltr";
    }
    const suspended = modes.pip.suspended;
    const visible = modes.chrome_visible && !suspended;
    this.#root.setAttribute("data-controls", visible ? "visible" : "hidden");
    this.#root.setAttribute("data-phase", modes.phase);
    this.#root.setAttribute("data-layout", modes.layout);
    this.#root.setAttribute("data-presentation", modes.presentation);
    this.#root.setAttribute("data-fit", modes.video_fit ?? "contain");
    const fill = videoFillCss(modes.video_fill_color);
    if (fill === null) this.#root.style.removeProperty("--lux-video-fill");
    else this.#root.style.setProperty("--lux-video-fill", fill);
    this.#root.toggleAttribute("data-pip-suspended", suspended);
    this.#root.toggleAttribute("data-swipe", this.#setting("ui.fullscreen.swipe_gesture") === true);
    this.#root.toggleAttribute("data-ad", modes.ad.active);
    this.#syncAdInset();
    parts.spinner.hidden = !modes.spinner;
    parts.spinner.setAttribute("aria-busy", String(modes.spinner));
    this.#renderFailure(modes.error);
    this.#renderAdBand(modes.ad);
    this.#updatePoster();
    this.#ambient.setRequested(this.#connected && modes.video_fill_mode === "ambient");
  }

  #fitThemeLayout() {
    if (!this.#themeLayout.active) {
      return;
    }
    const focused = this.#root.getRootNode().activeElement;
    this.#themeLayout.fit(this.#root, this.#parts.controls, this.#visibleHeight());
    if (focused !== null && focused !== undefined && focused.isConnected && focused !== this.#root.getRootNode().activeElement) {
      focused.focus({ preventScroll: true });
    }
  }

  #visibleHeight() {
    const clipped = this.#frame.hasAttribute("data-sized") && !this.#frame.hasAttribute("data-fullscreen");
    return clipped ? Math.min(this.#root.clientHeight, this.clientHeight) : this.#root.clientHeight;
  }

  #observeLayout() {
    if (typeof globalThis.ResizeObserver !== "function") {
      return;
    }
    this.#layoutObserver?.disconnect();
    this.#layoutObserver = new globalThis.ResizeObserver(() => this.#scheduleFit());
    for (const node of [this, this.#parts.controls, this.#root, this.#parts.time, this.#parts.timeSecondary,
      this.#parts.statsButton]) {
      this.#layoutObserver.observe(node);
    }
  }

  #scheduleFit() {
    this.#syncAdInset();
    if (this.#fitFrame !== null || typeof globalThis.requestAnimationFrame !== "function") {
      return;
    }
    this.#fitFrame = globalThis.requestAnimationFrame(() => {
      this.#fitFrame = null;
      this.#fitThemeLayout();
      this.#syncAdInset();
      this.#syncCaptions();
    });
  }

  #syncAdInset() {
    const root = this.#root;
    if (!root.hasAttribute("data-ad")) {
      root.style.removeProperty("--lux-ad-controls-inset");
      return;
    }
    const controls = this.#parts.controls.getBoundingClientRect();
    const inset = controls.height > 0 ? Math.max(0, Math.ceil(root.getBoundingClientRect().bottom - controls.top)) : 0;
    root.style.setProperty("--lux-ad-controls-inset", `${inset}px`);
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
    this.#syncErrorIcon();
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
        part: partName, class: "volume", type: "range", min: "0", max: "1", step: "any", "data-control": item.name, tabindex: "0",
      });
      input.addEventListener("input", () => {
        showLevel(input);
        this.#send("SET_VOLUME", { value: clamp(Number(input.value), 0, 1) });
      });
      return { node: input, input, kind: "slider" };
    }
    const icon = iconNode();
    const label = element("span", { class: "label" });
    const face = item.kind === "custom" ? element("slot", { name: `control-${item.name}` }, [icon]) : icon;
    const button = element("button", {
      part: item.kind === "custom" ? "button custom-button" : `button ${partName}`,
      type: "button",
      "data-control": item.name,
    }, [face, label]);
    if (face !== icon) {
      face.addEventListener("slotchange", () => {
        label.hidden = face.assignedNodes().length > 0;
      });
    }
    button.addEventListener("click", () => {
      this.#send(item.kind === "custom" ? "ACTIVATE_CUSTOM" : "ACTIVATE", { argument: item.control_id });
    });
    return { node: button, icon, label, kind: "button" };
  }

  #updateControl(entry, item) {
    const node = entry.node;
    const label = this.#label(item.label_key);
    node.hidden = !item.visible || (item.name === "fullscreen" && this.#presentationController.fullscreenMode === null);
    node.setAttribute("data-control-id", String(item.control_id));
    const labelled = entry.input ?? node;
    labelled.setAttribute("data-control-id", String(item.control_id));
    labelled.setAttribute("aria-label", label);
    if (entry.kind === "button") {
      node.disabled = !item.enabled;
      const known = this.#setIcon(entry.icon, item.icon_token);
      const showsText = item.kind === "custom" || item.name === "skip_ad" || item.name === "live" || item.name === "ad_learn_more";
      entry.label.textContent = known && !showsText ? "" : label;
      if (item.name === "live") {
        node.setAttribute("data-live-edge", String(item.label_key === "control.live"));
      }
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
      showLevel(entry.input);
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
    if (this.#themeLayout.active) {
      this.#themeLayout.place(this.#sections.layout,
        new Map([...this.#controlNodes].map(([name, entry]) => [name, entry.node])));
      return;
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

  #renderTime(text, secondary = "") {
    if (this.#timeCells === null) {
      this.#timeCells = this.#measureTimeCells();
    }
    const { time, timeSecondary } = this.#parts;
    const [primaryNode, secondaryNode] = this.#themeLayout.timeInSecondary
      ? [timeSecondary, time]
      : [time, timeSecondary];
    if (text !== this.#timeText) {
      this.#timeText = text;
      this.#writeTimecode(primaryNode, text);
    }
    if (secondary !== this.#secondaryTimeText) {
      this.#secondaryTimeText = secondary;
      this.#writeTimecode(secondaryNode, secondary);
    }
  }

  #writeTimecode(target, text) {
    renderTimecode(target, text, this.#timeCells, (character, cell) => {
      if (cell === null) {
        return document.createTextNode(character);
      }
      const node = element("span", { class: "digit" }, [character]);
      node.style.width = `${cell}em`;
      return node;
    });
  }

  #measureTimeCells() {
    const probe = this.#timeProbe;
    if (probe === null || !this.#connected) {
      return null;
    }
    const size = Number.parseFloat(getComputedStyle(probe).fontSize);
    if (!Number.isFinite(size) || size <= 0) {
      return null;
    }
    const cells = measureDigitCell((digit) => probe.children[Number(digit)].getBoundingClientRect().width);
    return cells.cell > 0 ? { cell: cells.cell / size, uniform: cells.uniform } : null;
  }

  #remeasureTimeCells() {
    const text = this.#timeText;
    const secondary = this.#secondaryTimeText;
    this.#timeCells = null;
    this.#timeText = null;
    this.#secondaryTimeText = null;
    this.#renderTime(text ?? "", secondary ?? "");
  }

  #renderSeek() {
    const range = this.#seekWindow();
    const parts = this.#parts;
    if (range === null) {
      parts.buffered.replaceChildren();
      parts.markers.replaceChildren();
      parts.played.style.width = "0%";
      this.#renderTime("");
      return;
    }
    parts.buffered.replaceChildren(...range.bar.buffered_us.map(([from, to]) => {
      const node = element("div", { part: "seekbar-buffered", class: "buffered" });
      node.style.insetInlineStart = `${percent(from - range.start, range.length)}%`;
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
    const adMarkers = (range.bar.ad_markers ?? [])
      .filter((marker) => marker.style === "highlight" && marker.start_us <= range.end
        && marker.start_us + marker.duration_us >= range.start)
      .map((marker) => {
        const node = element("div", { part: "seekbar-ad-marker", class: "ad-marker" });
        node.dataset.occupies = marker.occupies;
        if (marker.played) {
          node.dataset.played = "";
        }
        const from = Math.max(marker.start_us, range.start);
        node.style.insetInlineStart = `${percent(from - range.start, range.length)}%`;
        if (marker.occupies === "range") {
          const to = Math.min(marker.start_us + marker.duration_us, range.end);
          node.style.width = `${percent(to - from, range.length)}%`;
        }
        return node;
      });
    this.#parts.markers.replaceChildren(...adMarkers, ...this.#cueMarkers
      .filter((time) => time >= startSeconds && time <= range.end / 1e6)
      .map((time) => {
        const node = element("div", { part: "seekbar-marker", class: "marker" });
        node.style.insetInlineStart = `${percent(time - startSeconds, lengthSeconds)}%`;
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
    let secondary = "";
    if (bar.live) {
      text = bar.at_live_edge ? "" : this.#text("time.behind_live", { clock: formatClock(Math.max(range.end - position, 0) / 1e6) });
    } else if (bar.duration_known) {
      const themed = this.#themeLayout.active;
      ({ primary: text, secondary } = clockTexts({
        mode: themed ? this.#sections.progress?.time_mode : "elapsed_total",
        position: seconds,
        duration: range.length / 1e6,
        combined: !themed || this.#themeLayout.combinedTime,
        format: formatClock,
      }));
    } else {
      text = formatClock(seconds);
    }
    this.#renderTime(text, secondary);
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
        const opener = this.#menuOpener;
        this.#menuOpener = null;
        if (!container.inert) {
          this.#restoreFocusAfterMenu(opener);
        }
      }
      container.inert = false;
      return;
    }
    container.inert = false;
    const entries = level.node.children.map((child) => ({
      kind: child.kind, label: this.#nodeLabel(child), selected: child.selected,
    }));
    const title = level.trail.length > 0 ? this.#nodeLabel(level.trail.at(-1)) : this.#text("control.settings");
    const key = JSON.stringify([this.#sections.menu.path, title, entries]);
    container.hidden = false;
    list.setAttribute("aria-label", title);
    const rebuilt = key !== this.#menuKey;
    if (rebuilt) {
      this.#menuKey = key;
      container.scrollTop = 0;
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
    if (!this.#menuWasOpen) {
      const active = this.#root.getRootNode().activeElement;
      const inside = active !== null && active !== undefined && active !== this.#root && this.#root.contains(active);
      this.#menuOpener = inside && !container.contains(active) ? active : null;
    }
    const moved = !this.#menuWasOpen || this.#menuHighlight !== level.highlighted || rebuilt;
    this.#menuWasOpen = true;
    if (moved || !this.#menuContainsFocus()) {
      const highlighted = items[level.highlighted];
      highlighted?.focus({ preventScroll: true });
      if (highlighted !== undefined && (this.#layout === "mobile" || this.#layout === "tv")) {
        const panel = container.getBoundingClientRect();
        const item = highlighted.getBoundingClientRect();
        container.scrollTop += Math.min(0, item.top - panel.top) + Math.max(0, item.bottom - panel.bottom);
      }
    }
    this.#menuHighlight = level.highlighted;
  }

  #menuContainsFocus() {
    const active = this.#root.getRootNode().activeElement;
    return active !== null && active !== undefined && this.#parts.menu.contains(active);
  }

  #restoreFocusAfterMenu(opener) {
    const active = this.#root.getRootNode().activeElement;
    if (active !== null && active !== undefined && active !== this.#root && this.#root.contains(active)) {
      return;
    }
    if (opener !== null && opener.isConnected && !opener.disabled && opener.checkVisibility?.() !== false) {
      opener.focus({ preventScroll: true });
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
    if (target === "fullscreen" && this.#presentationController.fullscreenMode === null) {
      const edge = this.#sections.focus.edges.find(({ id }) => id === target);
      const horizontal = this.#parts.controls.dir === "rtl" ? edge?.left ?? edge?.right : edge?.right ?? edge?.left;
      this.#focusSharedControl(horizontal ?? edge?.up);
      return;
    }
    if (entry === undefined || entry.node.hidden) {
      return;
    }
    const focusable = entry.input ?? entry.node;
    const active = this.#root.getRootNode().activeElement;
    if (active !== null && this.adContainer.contains(active)) {
      return;
    }
    if (active !== focusable && !(this.#canNavigateCustomChrome() && this.#parts.custom.contains(active))) {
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
    } else if (effect.kind === LuxUiEffect.SET_CAPTION_MIRRORING) {
      this.#setCaptionMirroring(effect.enabled);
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

  #reportPictureInPicture(available) {
    if (this.#ui === null || this.#reportedPictureInPicture === available) {
      return;
    }
    this.#reportedPictureInPicture = available;
    try {
      this.#ui.reportPresentationAvailable?.("PICTURE_IN_PICTURE", available);
    } catch (error) {
      this.#reportUiError(error);
    }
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

  #surfaceDeviceClass() {
    if (this.#layout === "tv") {
      return "tv";
    }
    if (!globalThis.matchMedia?.("(pointer: coarse)").matches) {
      return "desktop";
    }
    const shortEdge = Math.min(globalThis.screen.width, globalThis.screen.height);
    return shortEdge < PHONE_SHORT_EDGE_PX ? "phone" : "tablet";
  }

  #onSurfaceClick(event) {
    const previous = this.#surfaceTap;
    const pointerType = this.#surfacePointer ?? event.pointerType;
    this.#surfaceTap = null;
    this.#surfacePointer = null;
    if (this.#ui === null || event.timeStamp - this.#swipedAt < SWIPE_CLICK_GUARD_MS) {
      return;
    }
    if (this.#sections.menu?.open === true) {
      this.#send("BACK");
      return;
    }
    const isTouch = pointerType === "touch" || event.sourceCapabilities?.firesTouchEvents === true;
    const devices = this.#setting("ui.double_tap_seek.devices");
    if (event.detail > 0 && !this.#sections.modes?.ad.active
        && (devices.includes(this.#surfaceDeviceClass()) || (isTouch && devices.includes("touch")))) {
      const rect = event.currentTarget.getBoundingClientRect();
      const step = event.clientX < rect.left + rect.width / 2 ? -1 : 1;
      const tap = { step, isTouch, x: event.clientX, y: event.clientY, time: event.timeStamp };
      if (previous?.step === step && previous.isTouch === isTouch
          && tap.time - previous.time <= DOUBLE_TAP_INTERVAL_MS
          && Math.hypot(tap.x - previous.x, tap.y - previous.y) <= DOUBLE_TAP_DISTANCE_PX) {
        this.#send("SEEK_STEPS", { argument: step });
        return;
      }
      this.#surfaceTap = tap;
      this.#send("TOGGLE_CONTROLS");
      return;
    }
    this.#send(isTouch || this.#layout === "mobile" ? "TOGGLE_CONTROLS" : "TOGGLE_PLAY");
  }

  #onSurfacePointerDown(event) {
    if (this.#setting("ui.fullscreen.swipe_gesture") !== true || this.#sections.menu?.open === true) {
      this.#swipe.cancel();
      return;
    }
    this.#swipe.begin(event, globalThis.innerHeight ?? Number.POSITIVE_INFINITY);
  }

  #onSurfacePointerUp(event) {
    const direction = this.#swipe.end(event);
    if (direction === null || this.#ui === null) {
      return;
    }
    const presentation = this.#presentationController.presentation;
    this.#swipedAt = event.timeStamp;
    if ((direction === "up" && presentation === "inline") || (direction === "down" && presentation === "fullscreen")) {
      this.#send("TOGGLE_FULLSCREEN");
    }
  }

  #fractionAt(event) {
    const rect = this.#parts.seekbar.getBoundingClientRect();
    const offset = this.#parts.controls.dir === "rtl" ? rect.right - event.clientX : event.clientX - rect.left;
    return rect.width > 0 ? clamp(offset / rect.width, 0, 1) : 0;
  }

  #onSeekPointerDown(event) {
    if (this.#pointer !== null || event.button !== 0 || this.#parts.seek.disabled) {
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

  #onSeekPointerCancel(event) {
    if (this.#pointer?.id === event.pointerId) {
      this.#cancelSeek();
    }
  }

  #cancelSeek() {
    const pointer = this.#pointer;
    this.#pointer = null;
    if (pointer?.scrubbing) {
      this.#send("SCRUB_CANCEL");
    }
  }

  #onFocusIn(event) {
    const node = event.composedPath()[0];
    const name = node?.getAttribute?.("data-control");
    if (name === null || name === undefined || this.#sections.focus === undefined) {
      return;
    }
    if (!node.matches(":focus-visible")) {
      return;
    }
    if (this.#sections.focus.target === name && !this.#parts.custom.contains(event.relatedTarget)) {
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

  #canNavigateCustomChrome() {
    return this.#layout === "tv" && this.controls && this.#chromeVisible()
      && !this.#sections.modes?.ad.active && !this.#sections.menu?.open;
  }

  #onTvChromeArrow(target, key) {
    const { custom, seek } = this.#parts;
    const onCustom = custom.contains(target);
    const horizontal = key === "ArrowLeft" || key === "ArrowRight";
    const row = [...(custom.closest(".bar")?.querySelectorAll("button, input") ?? [])]
      .filter((control) => control !== seek && !control.hidden && !control.disabled);
    const hasSeek = seek.isConnected && !seek.disabled && !this.#parts.seekbar.hidden;
    let next;
    if (horizontal) {
      const index = row.indexOf(target);
      if (index >= 0) {
        const forward = (key === "ArrowRight") !== (this.#parts.controls.dir === "rtl");
        next = row[index + (forward ? 1 : -1)];
      } else if (target === this.#root && !hasSeek && row.every((control) => custom.contains(control))) {
        next = row[0];
      }
    } else if (key === "ArrowUp" && onCustom && hasSeek) {
      next = seek;
    } else if (key === "ArrowDown" && target === seek) {
      next = row[0];
    }
    if (!onCustom && (next === undefined || !custom.contains(next))) {
      return false;
    }
    next?.focus({ preventScroll: true });
    this.#send("POINTER_ACTIVITY");
    return true;
  }

  #focusSharedControl(name) {
    const control = this.#sections.controls?.items.find((item) => item.name === name && item.focusable);
    if (control !== undefined) {
      this.#send("FOCUS_CONTROL", { argument: control.control_id });
    }
  }

  #skipUnavailableFullscreen(target, key) {
    const focus = this.#sections.focus;
    if (this.#presentationController.fullscreenMode !== null || this.#sections.menu?.open || !focus?.edges) {
      return false;
    }
    if (this.#layout !== "tv" && this.#sections.modes?.ad.active
      && this.#setting("ads.ui.keyboard_shortcuts_during_ads") !== "all") {
      return false;
    }
    const direction = key.slice("Arrow".length).toLowerCase();
    const current = target.matches?.(":focus-visible") ? target.getAttribute("data-control") : null;
    const edge = focus.edges.find(({ id }) => id === (current ?? focus.target));
    if (edge?.[direction] !== "fullscreen") {
      return false;
    }
    const fullscreen = focus.edges.find(({ id }) => id === "fullscreen");
    const forward = this.#parts.controls.dir === "rtl" ? "left" : "right";
    this.#focusSharedControl(fullscreen?.[direction === "down" ? forward : direction]);
    return true;
  }

  #onKeyUp(event) {
    if (event.key === " " && this.#swallowSpaceKeyUp) {
      this.#swallowSpaceKeyUp = false;
      event.preventDefault();
    }
  }

  #onKeyDown(event) {
    this.#swallowSpaceKeyUp = false;
    if (event.defaultPrevented || event.altKey || event.ctrlKey || event.metaKey || this.#ui === null) {
      return;
    }
    const key = event.key;
    const target = event.composedPath()[0];
    if (key === " " || key === "Enter") {
      if (target instanceof HTMLButtonElement) {
        return;
      }
      if (target?.matches?.("[role^=menuitem]") && this.#parts.menuList.contains(target)) {
        this.#send("MENU_PICK", { argument: Number(target.getAttribute("data-index")) });
        this.#swallowSpaceKeyUp = key === " ";
        event.preventDefault();
        return;
      }
    }
    const tv = this.#layout === "tv";
    const direction = ARROW_DIRECTIONS.get(key);
    if (this.#sections.menu?.open && this.#parts.menu.contains(target)) {
      if (key === "Tab") {
        const menu = this.#parts.menu;
        menu.inert = true;
        (this.#controlNodes.get("settings")?.node ?? this.#root).focus({ preventScroll: true });
        this.#send("OPEN_MENU");
        globalThis.requestAnimationFrame(() => {
          if (menu.inert) {
            this.#renderMenu();
          }
        });
        return;
      }
      if (direction !== undefined) {
        this.#send("MENU_NAVIGATE", { argument: direction });
        event.preventDefault();
        return;
      }
      if (key === "Escape") {
        this.#send("MENU_BACK");
        event.preventDefault();
        return;
      }
    }
    if (key === "Tab" && this.#chromeVisible()) {
      return;
    }
    if (key === "ArrowUp" && tv && this.#sections.modes?.ad.active
      && !this.dispatchEvent(new CustomEvent("adfocusrequest", { cancelable: true }))) {
      event.preventDefault();
      return;
    }
    const shortcuts = this.#shortcutsEnabled();
    if (direction !== undefined && (
      (this.#canNavigateCustomChrome() && this.#onTvChromeArrow(target, key))
      || ((tv || shortcuts) && this.#skipUnavailableFullscreen(target, key))
    )) {
      event.preventDefault();
      return;
    }
    let handled = false;
    if (shortcuts) {
      handled = this.#sendKey(key === "C" ? "c" : event);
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
    const right = parts.controls.dir === "rtl" ? -1 : 1;
    if (target === parts.seek) {
      const steps = { ArrowLeft: -right, ArrowDown: -1, ArrowRight: right, ArrowUp: 1, PageDown: -SEEK_PAGE_STEPS, PageUp: SEEK_PAGE_STEPS }[key];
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
      const steps = { ArrowLeft: -right, ArrowDown: -1, ArrowRight: right, ArrowUp: 1 }[key];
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
    for (const chrome of [parts.controls, parts.topRegions, parts.centreRegions]) {
      chrome.hidden = !this.controls;
    }
    parts.controls.setAttribute("aria-label", this.#labels.player);
    this.#root.setAttribute("aria-label", this.#labels.player);
    const presentation = this.#presentationController;
    presentation.refresh();
    this.#reportPictureInPicture(player !== null && presentation.pictureInPictureAvailable);
    parts.statsButton.setAttribute("aria-label", this.#labels.stats);
    parts.statsButton.setAttribute("aria-pressed", String(this.#statsOn));
    this.#setIcon(parts.statsButton.firstChild, CHROME_ICONS.stats);
    this.#syncCaptions();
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
    this.#applyMotion();
    this.#renderChrome();
    this.#renderModes();
    this.#renderStats();
    this.#glass.refresh();
  }

  #applyMotion() {
    if (this.#root === null) {
      return;
    }
    const context = motionContext(this.#setting("ui.motion.reduce"));
    if (context === this.#root.getAttribute("data-motion")) {
      return;
    }
    if (context === null) {
      this.#root.removeAttribute("data-motion");
    } else {
      this.#root.setAttribute("data-motion", context);
    }
    this.#reportEnvironment();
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
