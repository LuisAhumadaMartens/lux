import type {
  LuxAdBreak,
  LuxAdRestriction,
  LuxAdTimeMapping,
  LuxMappedAdBreak,
  LuxAudioTrack,
  LuxEventData,
  LuxPlayer,
  LuxPlayerEventMap,
  LuxSettingKey,
  LuxSettingValues,
  LuxStyledCue,
  LuxTextTrack,
  LuxTimedMetadata,
  LuxVideoTrack
} from "../../../web/lux.d.ts";
import { SettingsModel, renderSettingsPanel } from "../../../web/settings_panel.mjs";
import type { LuxSettingDescriptor } from "../../../web/settings_panel.mjs";
import { defineLuxPlayer } from "../../../web/lux_player_element.mjs";
import type { LuxPlayerElement } from "../../../web/lux_player_element.mjs";
import { formatMessage, uiString } from "../../../web/ui_format.mjs";
import { LuxUi, LuxUiEffect, LuxUiIntent, LuxUiSection, LuxUiSlot } from "../../../web/lux_ui.mjs";
import type { LuxUiAspectRatio, LuxUiEffectDetail, LuxUiFrame, LuxUiModesSection, LuxUiSectionName, LuxUiSizeSectionData } from "../../../web/lux_ui.mjs";
import { LuxCaptions } from "../../../web/lux_captions.mjs";
import { IMA_DAI_SDK_URL, LuxImaDaiError, LuxImaDaiStream, loadImaDaiSdk } from "../../../web/lux_ima_dai.mjs";
import type { LuxImaDaiCuePoint, LuxImaDaiLoadedStream, LuxImaDaiSeekPlan } from "../../../web/lux_ima_dai.mjs";
import { IMA_ADS_CAPABILITIES, IMA_DEBUG_SDK_URL, IMA_SDK_URL, LuxImaAds, LuxImaError, attachImaAds, bridgeImaAds, imaClientSideBreaks, loadImaSdk, probeAdLayering } from "../../../web/lux_ima_ads.mjs";
import type { LuxImaAdsLoaded, LuxImaSession } from "../../../web/lux_ima_ads.mjs";
import type { LuxCaptionCue, LuxCaptionDocument, LuxCaptionFrame } from "../../../web/lux_captions.mjs";
import { CaptionLayer } from "../../../web/caption_layer.mjs";
import { CaptionMirror } from "../../../web/caption_mirror.mjs";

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

player.addEventListener("audiotrackadd", (event) => {
  const trackId: string | undefined = event.detail.trackId;
  void trackId;
});
player.addEventListener("texttrackschange", (event) => { void event.detail.sequence; });
const audioTracks: readonly LuxAudioTrack[] = player.audioTracks;
const videoTracks: readonly LuxVideoTrack[] = player.getVideoTracks();
const firstAudioKind: 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | undefined = audioTracks[0]?.kind;
const firstBitrate: number | undefined = videoTracks[0]?.bitrateBps;
void firstAudioKind;
void firstBitrate;
const adBreaks: readonly LuxAdBreak[] = player.adBreaks;
const currentAdBreak: LuxAdBreak | null = player.getCurrentAdBreak();
const contentTime: number = player.contentTime;
const resumed: boolean = player.seekToContentTime(contentTime);
const adBreakTime: number = player.currentAdBreakTime;
const stitchedAccepted: boolean = player.setStitchedAdBreaks([{ id: "pre", start: 0, duration: 15 }]);
const guidedAccepted: boolean = player.setServerGuidedAdBreaks([{ id: "insert", contentStart: 60, duration: 20, resumeOffset: 0 }, { id: "replace", contentStart: 30, duration: 15 }]);
const clientSideAccepted: boolean = player.setClientSideAdBreaks([{ id: "post", contentStart: Number.POSITIVE_INFINITY }]);
const reported: boolean = player.reportClientSideAdBreak("post", 1.5);
player.endClientSideAdBreak();
player.setTimedMetadataListener((metadata: LuxTimedMetadata) => {
  const kind: "emsg" | "id3" = metadata.kind;
  const payload: Uint8Array = metadata.payload;
  void kind;
  void payload;
});
player.setTimedMetadataListener(null);
const ruledAccepted: boolean = player.setStitchedAdBreaks([{ id: "mid", start: 30, duration: 15, skipControlOffset: 5, restrictSkip: true, restrictJump: false }]);
const canSkip: boolean = player.canSkipAdBreak();
const skipped: boolean = player.skipAdBreak();
player.setAdRestrictionListener((restriction: LuxAdRestriction) => {
  const restrictionKind: "seek" | "playbackRate" = restriction.kind;
  const requested: number = restriction.requested;
  void restrictionKind;
  void requested;
  void restriction.breakId;
});
player.setAdRestrictionListener(null);
const mappedBreak: LuxMappedAdBreak = { id: "dai", start: 20, end: 30, contentStart: 20, contentResume: 20 };
const timeMapping: LuxAdTimeMapping = {
  hasMapping: () => true,
  contentTimeForStreamTime: (streamTime: number) => streamTime,
  streamTimeForContentTime: (contentTime: number) => contentTime,
  previousBreakForStreamTime: (streamTime: number) => (streamTime < mappedBreak.start ? null : mappedBreak)
};
player.setAdTimeMapping(timeMapping);
player.setAdTimeMapping(null);
const skipOffset: number | undefined = adBreaks[0]?.skipControlOffset;
const restrictJump: boolean | undefined = currentAdBreak?.restrictJump;
void ruledAccepted;
void canSkip;
void skipped;
void skipOffset;
void restrictJump;
void adBreaks[0]?.contentResume;
void currentAdBreak?.id;
void contentTime;
void resumed;
void adBreakTime;
void stitchedAccepted;
void guidedAccepted;
void clientSideAccepted;
void reported;
const audioSelected: boolean = player.selectAudioTrack("audio-en");
const videoSelected: boolean = player.selectVideoTrack("video-high");
const selectionCleared: boolean = player.clearVideoTrackSelection();
void audioSelected;
void videoSelected;
void selectionCleared;

declare const textTrack: LuxTextTrack;
const assignedCueId: bigint | null = textTrack.addCue({ startTime: 0, endTime: 1, runs: [{ text: "Hello", bold: true }] });
const chosenCueId: bigint | null = textTrack.addCue({ id: 7n, startTime: 0, endTime: 1, alignment: "start", lineAuto: false });
const storedCues: readonly LuxStyledCue[] = textTrack.cues;
for (const cue of textTrack.getCues()) {
  const copied: bigint | null = textTrack.addCue(cue);
  const firstClass: string | undefined = cue.runs[0]?.classes[0];
  const growingRight: boolean = cue.verticalGrowingRight ?? false;
  void copied;
  void firstClass;
  void growingRight;
}
const legacyCompleteCue: LuxStyledCue = {
  id: 9n, startTime: 0, endTime: 1, runs: [], region: "", line: 0, position: 50, size: 100, alignment: "center",
  positionAlignment: "auto", lineAlignment: "start", snapToLines: true, lineAuto: true, fadeInSeconds: 0,
  fadeOutSeconds: 0, vertical: true, sizeIsRegionExtent: false, rightToLeft: false, rubyAnnotation: "",
  assPlacement: 0, assScriptHeight: 0, constrainSizeToAnchor: false
};
const legacyCueId: bigint | null = textTrack.addCue(legacyCompleteCue);
const currentCompleteCue: LuxStyledCue = { ...legacyCompleteCue, verticalGrowingRight: true };
void legacyCueId;
void currentCompleteCue;
const bitmapCueId: bigint | null = textTrack.addBitmapCue({
  startTime: 0, endTime: 1, rgba: new Uint8ClampedArray(4), width: 1, height: 1, hasRegion: true, regionXPercent: 10
});
if (assignedCueId !== null) {
  textTrack.removeCue(assignedCueId);
}
void chosenCueId;
void storedCues;
void bitmapCueId;

player.setSetting("abr.max_height", 720);
player.setSetting("abr.cap_to_viewport", false);
player.setSetting("network.cmcd.mode", "header");
player.setAppSetting("abr.max_height", 1080);
player.setAppSetting("network.cmcd.mode", "query");
player.resetUserSetting("abr.max_height");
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
type ThemeOptions = Assert<Equal<LuxSettingValues["ui.theme.options"], readonly string[]>>;
type ThemeSignature = Assert<Equal<LuxSettingValues["ui.theme.signature"], "optional" | "required">>;
type Themeability = Assert<Equal<LuxSettingDescriptor["themeable"], "no" | "optional" | "required" | undefined>>;
type CanPlayTypeResultMatchesMediaElement = Assert<
  Equal<ReturnType<LuxPlayer["canPlayType"]>, ReturnType<HTMLMediaElement["canPlayType"]>>
>;

export type Checks = [
  EventTypesMatchNames, EveryKeyHasAValue, BooleanSetting, NumberSetting, ListSetting,
  ThemeOptions, ThemeSignature, Themeability, CanPlayTypeResultMatchesMediaElement
];

declare const container: HTMLElement;
declare const legacyDescriptor: Omit<LuxSettingDescriptor, "themeable">;
new SettingsModel({ descriptors: [legacyDescriptor] });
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
const elementResumed: boolean = element.seekToContentTime(12);
void elementResumed;
element.labels = { speed: "Rate" };
element.labels = { pictureInPicture: "Picture in picture", rotateHint: "Rotate" };
const fullscreenMode: "element" | "pseudo" | "native-video" | null = element.fullscreenMode;
void fullscreenMode;
void element.requestFullscreen();
void element.exitFullscreen();
const elementControlId: number | null = element.registerControl({ name: "share", labelKey: "control.share" });
void elementControlId;
element.updateControl("share", { enabled: false });
const effectStatus: "registered" | "invalid_name" | "invalid_parameters" | "unsupported_passes" | "missing_shader" =
  element.registerVideoEffect({
    name: "cat.lux.effect.glow",
    fragment: "#version 300 es\nvoid main() {}",
    parameters: [{ name: "strength", value: 0.5 }, { name: "spread" }],
    blur: true,
    passes: 1,
  });
void effectStatus;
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
ui.reportGamut("DISPLAY_P3");
ui.reportAdEvent({ type: "adstart", podSize: 1, skipOffset: 5, providerRendersUi: true });
const shareId: number = ui.registerControl({ name: "share", labelKey: "control.share", iconToken: "icon.share", slot: "trailing" });
void shareId;
ui.registerControl({ name: "chapters", slot: LuxUiSlot.LEADING });
ui.updateControl("share", { visible: false, pressed: true });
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
    const fit: "contain" | "cover" | "stretch" | undefined = modes.video_fit;
    void fit;
    const fillMode: "solid" | "ambient" | undefined = modes.video_fill_mode;
    void fillMode;
    const fillColor: string | undefined = modes.video_fill_color;
    void fillColor;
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
const size: LuxUiSizeSectionData = ui.section("size");
const preferred: LuxUiAspectRatio = size.aspect_ratio;
void (preferred.width / preferred.height);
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
const captionMirror = new CaptionMirror(document.createElement("video"), { source: captions, intervalMs: 50 });
captionMirror.start();
const mirrorRunning: boolean = captionMirror.running;
void mirrorRunning;
captionMirror.stop();
captionMirror.dispose();
captions.release();

const imaApi: unknown = await loadImaDaiSdk({ timeoutMs: 3000 });
const daiVideo = document.createElement("video");
const dai: LuxImaDaiStream = new LuxImaDaiStream({ api: imaApi, videoElement: daiVideo, playSkippedBreaks: "all" });
const daiStream: LuxImaDaiLoadedStream = await dai.requestStream({ kind: "vod", contentSourceId: "2548831", videoId: "tears-of-steel" });
void daiStream.url;
dai.addEventListener("error", (event) => {
  const stage: string = event.error.stage;
  void stage;
});
const daiPlan: LuxImaDaiSeekPlan = dai.seek(10, 300);
void daiPlan.resumeAt;
const daiCues: LuxImaDaiCuePoint[] = dai.cuePoints;
void daiCues;
dai.attachTimedMetadata(player);
dai.processTimedMetadata({ kind: "id3", schemeIdUri: "", value: "", id: 0, startTime: 1, duration: Number.NaN, payload: new Uint8Array(0) });
dai.detachTimedMetadata();
dai.destroy();
void (IMA_DAI_SDK_URL satisfies string);
void (LuxImaDaiError.prototype instanceof Error);

const adsApi: unknown = await loadImaSdk({ debug: true, timeoutMs: 3000 });
const adsVideo = document.createElement("video");
const adsContainer = document.createElement("div");
const imaAds: LuxImaAds = new LuxImaAds({ api: adsApi, videoElement: adsVideo, adContainer: adsContainer, locale: "es", ppid: "viewer" });
imaAds.initialize();
const adsLoaded: LuxImaAdsLoaded = await imaAds.requestAds({ adTagUrl: "https://ads.example/vmap.xml", vastLoadTimeoutMs: 8000 });
void adsLoaded.cuePoints;
const adsStarted: boolean = imaAds.start({ width: 640, height: 360 });
void adsStarted;
imaAds.addEventListener("adquartile", (event) => {
  const quartile: 1 | 2 | 3 = event.detail.quartile;
  void quartile;
});
imaAds.addEventListener("adprogress", (event) => {
  const currentTime: number = event.detail.currentTime;
  void currentTime;
});
imaAds.addEventListener("aderror", (event) => {
  const code: string = event.detail.providerCode;
  void code;
});
const adsMarkers: number[] = imaAds.cueMarkers;
void adsMarkers;
void (IMA_ADS_CAPABILITIES.firesOwnBeacons satisfies true);
void (IMA_SDK_URL satisfies string);
void (IMA_DEBUG_SDK_URL satisfies string);
void (new LuxImaError("load", "x").stage satisfies string);
imaAds.contentComplete();
imaAds.destroy();
const imaBridge = bridgeImaAds({ ads: imaAds, player, toleranceSeconds: 1.5, resumeAfterBreak: true });
const imaBridgeBreakId: string = imaBridge.activeBreakId;
void imaBridgeBreakId;
void imaClientSideBreaks([0, -1]);
imaBridge.destroy();

const imaSession: LuxImaSession = attachImaAds({ element, adTagUrl: "https://ads.example/vmap.xml", vastLoadTimeoutMs: 8000 });
const imaSessionBridgeless: LuxImaSession = attachImaAds({ player, adContainer: adsContainer, videoElement: adsVideo, adsResponse: "<vmap/>" });
void imaSessionBridgeless.state;
imaSession.addEventListener("aderror", (event) => {
  const code: string = event.detail.providerCode;
  void code;
});
imaSession.addEventListener("omidaccess", (event) => {
  const applied: "limited" | "creative" | "full" = event.detail.applied;
  void applied;
});
imaSession.addEventListener("adlayoutviolation", (event) => {
  const clear: boolean = event.detail.clear;
  void clear;
});
const imaProbe = probeAdLayering({ container: adsContainer, steps: 6 });
const imaProbeSamples: number = imaProbe.samples;
void imaProbeSamples;
const imaProbedSession: LuxImaSession = attachImaAds({ element, adTagUrl: "https://ads.example/vmap.xml", layoutProbe: { steps: 3 } });
void imaProbedSession;
imaSession.addEventListener("statechange", (event) => {
  const state: string = event.detail.state;
  void state;
});
const sessionAds: LuxImaAds | null = imaSession.ads;
void sessionAds;
imaSession.destroy();
const committed: "mse" | "webcodecs" | null = player.committedOutput;
void committed;
player.addEventListener("outputcommitted", (event) => {
  const path: "mse" | "webcodecs" = event.detail.path;
  void path;
});
const adContainerElement: HTMLElement = element.adContainer;
void adContainerElement;
