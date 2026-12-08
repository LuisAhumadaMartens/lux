import type {
  LuxEventData,
  LuxPlayer,
  LuxPlayerEventMap,
  LuxSettingKey,
  LuxSettingValues
} from "../../../web/lux.d.ts";
import { SettingsModel, renderSettingsPanel } from "../../../web/settings_panel.mjs";
import type { LuxSettingDescriptor } from "../../../web/settings_panel.mjs";
import { defineLuxPlayer } from "../../../web/lux_player_element.mjs";
import type { LuxPlayerElement } from "../../../web/lux_player_element.mjs";
import { formatMessage, uiString } from "../../../web/ui_format.mjs";
import { LuxUi, LuxUiEffect, LuxUiIntent, LuxUiSection } from "../../../web/lux_ui.mjs";
import type { LuxUiEffectDetail, LuxUiFrame, LuxUiModesSection, LuxUiSectionName } from "../../../web/lux_ui.mjs";
import { LuxCaptions } from "../../../web/lux_captions.mjs";
import type { LuxCaptionCue, LuxCaptionDocument, LuxCaptionFrame } from "../../../web/lux_captions.mjs";
import { CaptionLayer } from "../../../web/caption_layer.mjs";

type Equal<A, B> =
  (<T>() => T extends A ? 1 : 2) extends (<T>() => T extends B ? 1 : 2) ? true : false;
type Assert<T extends true> = T;

declare const player: LuxPlayer;

const createOptions: Parameters<typeof LuxPlayer.create>[1] = {
  video: document.createElement("video")
};
void createOptions;

player.addEventListener("timeupdate", (event) => {
  const data: LuxEventData<"timeupdate"> = event.detail;
  const seconds: number = data.currentTime;
  void seconds;
});
player.addEventListener("error", { handleEvent(event) { void event.detail.error; } });
player.addEventListener("ended", () => undefined, { once: true });
player.removeEventListener("ended", () => undefined);

player.setSetting("abr.max_height", 720);
player.setSetting("abr.cap_to_viewport", false);
player.setSetting("network.cmcd.mode", "header");
const enabled: boolean = player.getSetting("network.cmcd.enabled");
const mode: "query" | "header" = player.getSetting("network.cmcd.mode");
void enabled;
void mode;

type EventNames = keyof LuxPlayerEventMap;
type EventTypesMatchNames = Assert<
  Equal<{ [K in EventNames]: Equal<LuxPlayerEventMap[K]["detail"]["type"], K> }[EventNames], true>
>;
type EveryKeyHasAValue = Assert<Equal<LuxSettingKey, keyof LuxSettingValues>>;
type BooleanSetting = Assert<Equal<LuxSettingValues["abr.enabled"], boolean>>;
type NumberSetting = Assert<Equal<LuxSettingValues["abr.max_height"], number>>;
type ListSetting = Assert<Equal<LuxSettingValues["tracks.audio.preferred_languages"], readonly string[]>>;

export type Checks = [EventTypesMatchNames, EveryKeyHasAValue, BooleanSetting, NumberSetting, ListSetting];

declare const container: HTMLElement;
const panelModel = new SettingsModel({ storage: null, hash: "", target: player });
const firstDescriptor: LuxSettingDescriptor | undefined = panelModel.descriptors[0];
void firstDescriptor;
const panelEnabled: boolean = panelModel.get("abr.enabled");
void panelEnabled;
void panelModel.set("abr.max_height", "720");
void panelModel.applyTo(player, { restart: true });
renderSettingsPanel(panelModel, container).dispose();

const element: LuxPlayerElement = document.createElement("lux-player");
element.player = player;
element.uiFactory = (target, options) => LuxUi.create(target, options);
element.addEventListener("uieffect", (event) => { void event.detail.kind; });
element.addEventListener("uierror", (event) => { void event.detail.error; });
element.statsExtras = { "Output path": "mse", "WASM variant": 1 };
element.cueMarkers = [1, 2, 3];
element.labels = { speed: "Rate" };
element.labels = { pictureInPicture: "Picture in picture", rotateHint: "Rotate" };
const fullscreenMode: "element" | "pseudo" | "native-video" | null = element.fullscreenMode;
void fullscreenMode;
void element.requestFullscreen();
void element.exitFullscreen();
element.addEventListener("presentationresize", (event) => {
  const size: number = event.detail.width + event.detail.height;
  void size;
  void event.detail.presentation;
});
element.addEventListener("timeupdate", (event) => { void event.detail; });
const defined: typeof LuxPlayerElement = defineLuxPlayer();
void defined;
const message: string = formatMessage("{n}", { n: 1 }) + uiString("control.play");
void message;

const ui: LuxUi = LuxUi.create(player, { layout: "tv", rtl: false });
ui.dispatch("TOGGLE_FULLSCREEN");
ui.dispatch(LuxUiIntent.SEEK_STEPS, { argument: -1 });
ui.dispatch("SCRUB_MOVE", { value: 0.5 });
const handled: boolean = ui.dispatchKey({ key: "Tab", shiftKey: true });
void handled;
ui.notifyPresentation("FULLSCREEN");
ui.addEventListener("effect", (event) => {
  const detail: LuxUiEffectDetail = event.detail;
  if (detail.kind === LuxUiEffect.REQUEST_PRESENTATION) {
    void detail.presentation;
  }
});
ui.addEventListener("frame", (event) => {
  const frame: LuxUiFrame = event.detail;
  if ((frame.changed & (1 << LuxUiSection.MODES)) !== 0) {
    const modes: LuxUiModesSection = ui.section("modes");
    const phase: "idle" | "loading" | "playing" | "paused" | "buffering" | "ended" | "error" = modes.phase;
    void phase;
  }
});
const sectionName: LuxUiSectionName = "seek_bar";
const playheadMicros: number = ui.section(sectionName).version;
void playheadMicros;
const controlLabel: string | undefined = ui.section("controls").items[0]?.label_key;
void controlLabel;
const rootLabel: string | undefined = ui.section("menu").root?.label_key;
void rootLabel;
const bar: number = ui.section("seek_bar").playhead.anchor_us - ui.now();
void bar;
ui.dispose();

const captions: LuxCaptions = LuxCaptions.create(player);
const captionFrame: LuxCaptionFrame = captions.take();
const captionVersion: number = captionFrame.version;
void captionVersion;
const captionDocument: LuxCaptionDocument = captions.read();
const firstCue: LuxCaptionCue | undefined = captionDocument.cues[0];
const verticalAnchor: "start" | "centre" | "end" | undefined = firstCue?.box.vertical.anchor;
void verticalAnchor;
const preferredScale: number | null = captionDocument.preferences.font_size_scale;
void preferredScale;
const captionLayer = new CaptionLayer(document.createElement("div"), { source: captions });
captionLayer.setShowing(true);
captionLayer.setControlsTop(null);
captionLayer.paint(captionDocument);
captionLayer.dispose();
captions.release();
