import type { LuxAdBreak, LuxAdRestriction, LuxAdTimeMapping, LuxClientSideAdBreak, LuxInterstitialAdBreak, LuxPlayer, LuxPlayerEventMap, LuxStitchedAdBreak, LuxTimeRange, LuxTimedMetadata } from "./lux.d.ts";
import type { CaptionLayer } from "./caption_layer.d.mts";
import type { LuxCaptionSource } from "./lux_captions.d.mts";
import type { LuxUi, LuxUiControlChanges, LuxUiCreateOptions, LuxUiAdReport, LuxUiCustomControl, LuxUiEffectDetail } from "./lux_ui.d.mts";

export interface LuxPlayerLike extends EventTarget {
  src: string;
  autoplay: boolean;
  muted: boolean;
  volume: number;
  playbackRate: number;
  currentTime: number;
  readonly paused: boolean;
  readonly ended: boolean;
  readonly seeking: boolean;
  readonly duration: number;
  readonly readyState: number;
  readonly buffered: readonly LuxTimeRange[];
  readonly seekable: readonly LuxTimeRange[];
  readonly isAtLiveEdge?: boolean;
  readonly liveLatency?: number;
  readonly targetLatency?: number;
  seekToLive?(): boolean;
  readonly contentTime?: number;
  seekToContentTime?(seconds: number): boolean;
  readonly adBreaks?: readonly LuxAdBreak[];
  readonly currentAdBreak?: LuxAdBreak | null;
  readonly currentAdBreakTime?: number;
  setStitchedAdBreaks?(breaks: readonly LuxStitchedAdBreak[]): boolean;
  setServerGuidedAdBreaks?(breaks: readonly LuxInterstitialAdBreak[]): boolean;
  setClientSideAdBreaks?(breaks: readonly LuxClientSideAdBreak[]): boolean;
  reportClientSideAdBreak?(id: string, time: number): boolean;
  endClientSideAdBreak?(): void;
  setAdTimeMapping?(mapping: LuxAdTimeMapping | null): void;
  setTimedMetadataListener?(listener: ((metadata: LuxTimedMetadata) => void) | null): void;
  canSkipAdBreak?(): boolean;
  skipAdBreak?(): boolean;
  setAdRestrictionListener?(listener: ((restriction: LuxAdRestriction) => void) | null): void;
  readonly error: { readonly code: number } | null;
  play(): Promise<void>;
  pause(): void;
  getSetting?(key: string): unknown;
  getStatistics?(): { readonly droppedFrames: number | bigint | null; readonly averagePlaybackBitrateKbps: number | null; readonly renditionSwitchCount: number | bigint | null; readonly displayWidth?: number | null; readonly displayHeight?: number | null; readonly renditionCapHeight?: number | null; readonly renditionCapReason?: "display" | "decode" | "setting" | null } | null;
  getTextTracks?(): ReadonlyArray<{ readonly id: string; readonly kind: number | string; readonly label: string; readonly language: string; mode: number | string }>;
}

export interface LuxPlayerLabels {
  captions: string;
  captionsOff: string;
  speed: string;
  stats: string;
  stateLabel: string;
  position: string;
  droppedFrames: string;
  bitrate: string;
  switches: string;
  display: string;
  cappedAt: string;
  capDisplay: string;
  capDecode: string;
  capSetting: string;
  player: string;
  pictureInPicture: string;
  rotateHint: string;
}

export type LuxFullscreenMode = "element" | "pseudo" | "native-video";

export interface LuxPresentationResizeDetail {
  readonly presentation: "inline" | "fullscreen" | "picture_in_picture";
  readonly fullscreenMode: LuxFullscreenMode | null;
  readonly width: number;
  readonly height: number;
}

export interface LuxVideoEffectParameter {
  name: string;
  value?: number;
}

export interface LuxVideoEffect {
  name: string;
  fragment: string;
  parameters?: readonly LuxVideoEffectParameter[];
  blur?: boolean;
  passes?: number;
}

export type LuxVideoEffectStatus = "registered" | "invalid_name" | "invalid_parameters" | "unsupported_passes" | "missing_shader";

export declare const FORWARDED_EVENTS: readonly (keyof LuxPlayerEventMap)[];
export declare const PLAYBACK_RATES: readonly number[];
export declare const DEFAULT_LABELS: Readonly<LuxPlayerLabels>;
export declare function iconUrl(token: string): string;
export type LuxMotionPreference = "platform" | "always" | "never";
export declare function motionContext(preference: LuxMotionPreference | string): "reduced" | "full" | null;

export type LuxPlayerUiFactory = (player: LuxPlayer, options: Required<Pick<LuxUiCreateOptions, "layout" | "rtl">>) => LuxPlayerUiLike;

export type LuxPlayerCaptionsFactory = (player: LuxPlayer) => LuxCaptionSource | null;

export type LuxPlayerUiLike = Pick<LuxUi, "dispatch" | "dispatchKey" | "notifyPresentation" | "takeFrame" | "section" | "now" | "dispose" | "addEventListener" | "removeEventListener">;

export declare class LuxPlayerElement extends HTMLElement {
  static readonly observedAttributes: readonly string[];
  player: LuxPlayerLike | null;
  uiFactory: LuxPlayerUiFactory;
  captionsFactory: LuxPlayerCaptionsFactory;
  readonly captionLayer: CaptionLayer | null;
  readonly ui: LuxPlayerUiLike | null;
  readonly videoElement: HTMLVideoElement;
  readonly canvasElement: HTMLCanvasElement;
  readonly adContainer: HTMLElement;
  readonly fullscreenMode: LuxFullscreenMode | null;
  src: string;
  poster: string;
  controls: boolean;
  autoplay: boolean;
  muted: boolean;
  readonly paused: boolean;
  currentTime: number;
  readonly duration: number;
  readonly isAtLiveEdge: boolean;
  readonly liveLatency: number;
  readonly targetLatency: number;
  readonly contentTime: number;
  readonly adBreaks: readonly LuxAdBreak[];
  readonly currentAdBreak: LuxAdBreak | null;
  readonly currentAdBreakTime: number;
  volume: number;
  cueMarkers: readonly number[];
  statsExtras: Readonly<Record<string, string | number>>;
  labels: Partial<LuxPlayerLabels>;
  statsVisible: boolean;
  play(): Promise<void>;
  pause(): void;
  seekToLive(): boolean;
  seekToContentTime(seconds: number): boolean;
  setStitchedAdBreaks(breaks: readonly LuxStitchedAdBreak[]): boolean;
  setServerGuidedAdBreaks(breaks: readonly LuxInterstitialAdBreak[]): boolean;
  setClientSideAdBreaks(breaks: readonly LuxClientSideAdBreak[]): boolean;
  reportClientSideAdBreak(id: string, time: number): boolean;
  endClientSideAdBreak(): void;
  setAdTimeMapping(mapping: LuxAdTimeMapping | null): void;
  setTimedMetadataListener(listener: ((metadata: LuxTimedMetadata) => void) | null): void;
  canSkipAdBreak(): boolean;
  skipAdBreak(): boolean;
  reportAdEvent(event: LuxUiAdReport): boolean;
  handFocusToAd(moveFocus: () => boolean, options?: { requested?: boolean }): boolean;
  returnFocusFromAd(): boolean;
  setAdRestrictionListener(listener: ((restriction: LuxAdRestriction) => void) | null): void;
  attachPlayer(player: LuxPlayerLike | null): void;
  detachPlayer(): void;
  showControls(): void;
  requestFullscreen(options?: FullscreenOptions): Promise<void>;
  exitFullscreen(): Promise<void>;
  registerControl(control: LuxUiCustomControl): number | null;
  updateControl(name: string, changes?: LuxUiControlChanges): void;
  registerVideoEffect(effect: LuxVideoEffect): LuxVideoEffectStatus;
  addEventListener(type: "uieffect", listener: (event: CustomEvent<LuxUiEffectDetail>) => void, options?: boolean | AddEventListenerOptions): void;
  addEventListener(type: "presentationresize", listener: (event: CustomEvent<LuxPresentationResizeDetail>) => void, options?: boolean | AddEventListenerOptions): void;
  addEventListener(type: "uierror", listener: (event: CustomEvent<{ readonly error: unknown }>) => void, options?: boolean | AddEventListenerOptions): void;
  addEventListener<K extends keyof LuxPlayerEventMap>(type: K, listener: (event: CustomEvent) => void, options?: boolean | AddEventListenerOptions): void;
  addEventListener(type: string, listener: EventListenerOrEventListenerObject, options?: boolean | AddEventListenerOptions): void;
}

export declare function defineLuxPlayer(name?: string, registry?: CustomElementRegistry): typeof LuxPlayerElement;

declare global {
  interface HTMLElementTagNameMap {
    "lux-player": LuxPlayerElement;
  }
}
