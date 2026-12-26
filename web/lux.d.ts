import type { LuxSettingKey, LuxSettingValues } from "./generated/settings.mjs";

export type { LuxSettingKey, LuxSettingKind, LuxSettingValues } from "./generated/settings.mjs";

export type LuxStatus = 0 | 1 | 2 | 3 | 4 | 5;
export type LuxTextTrackKind = 0 | 1 | 2 | 3 | 4;
export type LuxTextTrackMode = 0 | 1 | 2;
export type LuxPreload = 0 | 1 | 2;
export type LuxAudioTrackKind = 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9;
export type LuxVideoTrackKind = 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8;
export type LuxAssCuePlacement = 0 | 1 | 2;

export interface LuxTextCue {
  readonly id: bigint;
  readonly startTime: number;
  readonly endTime: number;
  readonly text: string;
}

export interface LuxStyledRun {
  readonly text: string;
  readonly voice: string;
  readonly language: string;
  readonly classes: readonly string[];
  readonly timestamp: number;
  readonly hasTimestamp: boolean;
  readonly bold: boolean;
  readonly italic: boolean;
  readonly underline: boolean;
  readonly fontFamily: string;
  readonly fontSize: number;
  readonly foregroundArgb: number;
  readonly hasForegroundColor: boolean;
  readonly backgroundArgb: number;
  readonly hasBackgroundColor: boolean;
  readonly color: string;
}

export interface LuxStyledCue {
  readonly id: bigint;
  readonly startTime: number;
  readonly endTime: number;
  readonly runs: readonly LuxStyledRun[];
  readonly region: string;
  readonly line: number;
  readonly position: number;
  readonly size: number;
  readonly alignment: string;
  readonly positionAlignment: string;
  readonly lineAlignment: string;
  readonly snapToLines: boolean;
  readonly lineAuto: boolean;
  readonly fadeInSeconds: number;
  readonly fadeOutSeconds: number;
  readonly vertical: boolean;
  readonly verticalGrowingRight?: boolean;
  readonly sizeIsRegionExtent: boolean;
  readonly rightToLeft: boolean;
  readonly rubyAnnotation: string;
  readonly assPlacement: LuxAssCuePlacement;
  readonly assScriptHeight: number;
  readonly constrainSizeToAnchor: boolean;
}

export type LuxStyledRunInit = Partial<LuxStyledRun>;

export type LuxStyledCueInit = Partial<Omit<LuxStyledCue, "startTime" | "endTime" | "runs">> & {
  readonly startTime: number;
  readonly endTime: number;
  readonly runs?: readonly LuxStyledRunInit[];
};

export interface LuxBitmapCueInit {
  readonly id?: bigint;
  readonly startTime: number;
  readonly endTime: number;
  readonly rgba: Uint8Array | Uint8ClampedArray;
  readonly width: number;
  readonly height: number;
  readonly hasRegion?: boolean;
  readonly regionXPercent?: number;
  readonly regionYPercent?: number;
  readonly regionWidthPercent?: number;
  readonly regionHeightPercent?: number;
}

export interface LuxAudioTrack {
  readonly id: string;
  readonly kind: LuxAudioTrackKind;
  readonly label: string;
  readonly language: string;
  readonly enabled: boolean;
}

export interface LuxVideoTrack {
  readonly id: string;
  readonly kind: LuxVideoTrackKind;
  readonly label: string;
  readonly language: string;
  readonly selected: boolean;
  readonly height: number;
  readonly bitrateBps: number;
  readonly codec: string;
}

export interface LuxAdBreakRules {
  readonly skipControlOffset?: number;
  readonly skipControlDuration?: number;
  readonly restrictSkip?: boolean;
  readonly restrictJump?: boolean;
}

export interface LuxStitchedAdBreak extends LuxAdBreakRules {
  readonly id: string;
  readonly start: number;
  readonly duration: number;
}

export interface LuxServerGuidedAdBreak extends LuxAdBreakRules {
  readonly id: string;
  readonly contentStart: number;
  readonly duration: number;
  readonly resumeOffset?: number;
}

export interface LuxClientSideAdBreak {
  readonly id: string;
  readonly contentStart: number;
}

export interface LuxTimedMetadata {
  readonly kind: "emsg" | "id3";
  readonly schemeIdUri: string;
  readonly value: string;
  readonly id: number;
  readonly startTime: number;
  readonly duration: number;
  readonly payload: Uint8Array;
}

export interface LuxAdRestriction {
  readonly kind: "seek" | "playbackRate";
  readonly breakId: string;
  readonly requested: number;
}

export interface LuxMappedAdBreak {
  readonly id: string;
  readonly start: number;
  readonly end: number;
  readonly contentStart: number;
  readonly contentResume: number;
}

export interface LuxAdTimeMapping {
  hasMapping?(): boolean;
  contentTimeForStreamTime(streamTime: number): number;
  streamTimeForContentTime(contentTime: number): number;
  previousBreakForStreamTime(streamTime: number): LuxMappedAdBreak | null;
}

export interface LuxAdBreak {
  readonly id: string;
  readonly start: number;
  readonly end: number;
  readonly contentStart: number;
  readonly contentResume: number;
  readonly skipControlOffset: number | undefined;
  readonly skipControlDuration: number | undefined;
  readonly restrictSkip: boolean;
  readonly restrictJump: boolean;
}

export interface LuxTimeRange {
  readonly start: number;
  readonly end: number;
}

export interface LuxStatistics {
  readonly averageInitialStartupTimeSeconds: number | null;
  readonly startupFailures: bigint | null;
  readonly playbackFailurePercentage: number | null;
  readonly averagePlaybackStalledCount: number | null;
  readonly averageStalledTimePercentage: number | null;
  readonly averagePlaybackBitrateKbps: number | null;
  readonly averageSegmentBitrateBps: number | null;
  readonly renditionSwitchCount: bigint | null;
  readonly droppedFrames: bigint | null;
  readonly liveLatencyMs: number | null;
  readonly displayWidth: number | null;
  readonly displayHeight: number | null;
  readonly overloadHeight: number | null;
  readonly renditionCapHeight: number | null;
  readonly renditionCapReason: "display" | "decode" | "setting" | null;
}

export interface LuxEventData<T extends string = string> {
  readonly type: T;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
  readonly error?: LuxMediaError;
  readonly trackId?: string;
  readonly keySystem?: string;
  readonly sessionId?: string;
  readonly keyStatuses?: readonly LuxKeyStatus[];
}

export type LuxKeyStatusName =
  | "usable"
  | "expired"
  | "released"
  | "output-restricted"
  | "output-downscaled"
  | "status-pending"
  | "internal-error";

export interface LuxKeyStatus {
  readonly keyId: string;
  readonly status: LuxKeyStatusName;
}

export interface LuxErrorDetail {
  readonly code: number;
  readonly category: number;
  readonly severity: number;
  readonly retryable: boolean;
  readonly context: readonly (readonly [string, string])[];
  readonly cause: LuxErrorDetail | {
    readonly truncated: true;
  } | null;
}

export interface LuxPlayError extends DOMException {
  readonly cause?: LuxMediaError;
  readonly detail?: LuxErrorDetail;
}

export type LuxOutputPath = "mse" | "webcodecs";

export interface LuxOutputCommittedDetail {
  type: "outputcommitted";
  path: LuxOutputPath;
}

export interface LuxPlayerCreateOptions {
  readonly video?: HTMLMediaElement;
}

export interface LuxModule {
  LuxRequestHook?: LuxRequestHook | null;
  LuxMediaOutputs?: object;
  LuxFrameOutputs?: object;
  readonly _lux_web_mse_operation?: (core: number, operation: number, trackId: number, outcome: number, ranges: number, count: number) => void;
  readonly _lux_web_mse_element?: (core: number, epoch: number, observedAt: number, currentTime: number, readyState: number, advancing: number, seeking: number, ended: number, totalFrames: number, droppedFrames: number, corruptedFrames: number, displayWidth: number, displayHeight: number, videoHeight: number) => void;
  readonly _lux_web_mse_buffered?: (core: number, trackId: number, ranges: number, count: number, trimmedEnd: number) => void;
  readonly _lux_web_mse_streaming?: (core: number, streaming: number) => void;
  readonly _lux_web_mse_error?: (core: number, kind: number, message: number) => void;
  readonly _lux_web_codec_event?: (core: number, event: number, configuration: number, a: number, b: number, c: number, d: number, e: number, f: number, g: number, h: number, payload: number) => void;
  readonly HEAPU8: Uint8Array;
  readonly HEAPU32: Uint32Array;
  readonly HEAPF64: Float64Array;
  readonly HEAPU64: BigUint64Array;
  readonly _malloc: (size: number) => number;
  readonly _free: (pointer: number) => void;
  readonly addFunction: (callback: (...args: number[]) => number | void, signature: string) => number;
  readonly removeFunction: (pointer: number) => void;
  readonly _lux_c_api_version: () => number;
  readonly _lux_negotiate_version: (info: number) => number;
  readonly _lux_player_create: (config: number, handle: number) => number;
  readonly _lux_player_destroy: (handle: bigint) => number;
  readonly _lux_http_request_respond: (request: bigint, response: number) => number;
  readonly _lux_http_request_receive: (request: bigint, data: number, size: number) => number;
  readonly _lux_http_request_finish: (request: bigint) => number;
  readonly _lux_http_request_fail: (request: bigint, failure: number) => number;
  readonly _lux_player_get_source: (handle: bigint, source: number, size: number) => number;
  readonly _lux_player_set_source: (handle: bigint, source: number, size: number) => number;
  readonly _lux_player_load: (handle: bigint) => number;
  readonly _lux_player_play: (handle: bigint) => number;
  readonly _lux_player_play_with_id: (handle: bigint, requestId: bigint) => number;
  readonly _lux_player_pause: (handle: bigint) => number;
  readonly _lux_player_fast_seek: (handle: bigint, seconds: number) => number;
  readonly _lux_player_can_play_type: (handle: bigint, type: number, typeSize: number, result: number) => number;
  readonly _lux_player_get_paused: (handle: bigint, value: number) => number;
  readonly _lux_player_get_ended: (handle: bigint, value: number) => number;
  readonly _lux_player_get_autoplay: (handle: bigint, value: number) => number;
  readonly _lux_player_set_autoplay: (handle: bigint, value: number) => number;
  readonly _lux_player_get_loop: (handle: bigint, value: number) => number;
  readonly _lux_player_set_loop: (handle: bigint, value: number) => number;
  readonly _lux_player_get_duration: (handle: bigint, value: number) => number;
  readonly _lux_player_seek_to_live: (handle: bigint, seeked: number) => number;
  readonly _lux_player_is_at_live_edge: (handle: bigint, value: number) => number;
  readonly _lux_player_get_live_latency: (handle: bigint, seconds: number, available: number) => number;
  readonly _lux_player_get_target_latency: (handle: bigint, seconds: number, available: number) => number;
  readonly _lux_player_get_content_time: (handle: bigint, seconds: number) => number;
  readonly _lux_player_seek_to_content_time: (handle: bigint, seconds: number, seeked: number) => number;
  readonly _lux_player_set_stitched_ad_breaks: (handle: bigint, breaks: number, count: number, ids: number, idsSize: number, accepted: number) => number;
  readonly _lux_player_set_server_guided_ad_breaks: (handle: bigint, breaks: number, count: number, ids: number, idsSize: number, accepted: number) => number;
  readonly _lux_player_set_client_side_ad_breaks: (handle: bigint, breaks: number, count: number, ids: number, idsSize: number, accepted: number) => number;
  readonly _lux_player_report_client_side_ad_break: (handle: bigint, id: number, idSize: number, time: number, accepted: number) => number;
  readonly _lux_player_end_client_side_ad_break: (handle: bigint) => number;
  readonly _lux_player_set_ad_time_mapping: (handle: bigint, mapping: number) => number;
  readonly _lux_player_set_timed_metadata_enabled: (handle: bigint, enabled: number) => number;
  readonly _lux_player_poll_timed_metadata: (handle: bigint, metadata: number, data: number, dataSize: number, available: number) => number;
  readonly _lux_player_ad_break_count: (handle: bigint, count: number) => number;
  readonly _lux_player_ad_break_at: (handle: bigint, index: number, adBreak: number, id: number, idSize: number) => number;
  readonly _lux_player_get_current_ad_break: (handle: bigint, adBreak: number, id: number, idSize: number, available: number) => number;
  readonly _lux_player_get_current_ad_break_time: (handle: bigint, seconds: number) => number;
  readonly _lux_player_can_skip_ad_break: (handle: bigint, canSkip: number) => number;
  readonly _lux_player_skip_ad_break: (handle: bigint, skipped: number) => number;
  readonly _lux_player_set_ad_restrictions_enabled: (handle: bigint, enabled: number) => number;
  readonly _lux_player_poll_ad_restriction: (handle: bigint, restriction: number, breakId: number, breakIdSize: number, available: number) => number;
  readonly _lux_player_get_start_date: (handle: bigint, milliseconds: number, available: number) => number;
  readonly _lux_player_date_at: (handle: bigint, seconds: number, milliseconds: number, available: number) => number;
  readonly _lux_player_get_preload: (handle: bigint, value: number) => number;
  readonly _lux_player_set_preload: (handle: bigint, value: number) => number;
  readonly _lux_player_get_default_playback_rate: (handle: bigint, value: number) => number;
  readonly _lux_player_set_default_playback_rate: (handle: bigint, value: number) => number;
  readonly _lux_player_get_preserves_pitch: (handle: bigint, value: number) => number;
  readonly _lux_player_set_preserves_pitch: (handle: bigint, value: number) => number;
  readonly _lux_player_get_time_ranges: (handle: bigint, kind: number, count: number) => number;
  readonly _lux_player_get_time_range: (handle: bigint, kind: number, index: number, start: number, end: number) => number;
  readonly _lux_player_get_current_time: (handle: bigint, value: number) => number;
  readonly _lux_player_set_current_time: (handle: bigint, value: number) => number;
  readonly _lux_player_get_seeking: (handle: bigint, value: number) => number;
  readonly _lux_player_get_volume: (handle: bigint, value: number) => number;
  readonly _lux_player_set_volume: (handle: bigint, value: number) => number;
  readonly _lux_player_get_muted: (handle: bigint, value: number) => number;
  readonly _lux_player_set_muted: (handle: bigint, value: number) => number;
  readonly _lux_player_set_video_output: (handle: bigint, nativeWindow: number) => number;
  readonly _lux_player_get_playback_rate: (handle: bigint, value: number) => number;
  readonly _lux_player_set_playback_rate: (handle: bigint, value: number) => number;
  readonly _lux_player_get_ready_state: (handle: bigint, value: number) => number;
  readonly _lux_player_get_network_state: (handle: bigint, value: number) => number;
  readonly _lux_player_get_statistics: (handle: bigint, statistics: number) => number;
  readonly _lux_player_get_error: (handle: bigint, info: number, message: number, size: number) => number;
  readonly _lux_player_poll_event: (handle: bigint, event: number, available: number) => number;
  readonly _lux_player_poll_entry: (handle: bigint, entry: number, available: number) => number;
  readonly _lux_player_poll_entry_with_detail: (handle: bigint, entry: number, detail: number, detailSize: number, available: number) => number;
  readonly _lux_settings_get: (handle: bigint, key: number, keySize: number, value: number, valueSize: number) => number;
  readonly _lux_settings_set: (handle: bigint, key: number, keySize: number, value: number, valueSize: number) => number;
  readonly _lux_settings_set_app: (handle: bigint, key: number, keySize: number, value: number, valueSize: number) => number;
  readonly _lux_settings_reset_user: (handle: bigint, key: number, keySize: number) => number;
  readonly _lux_player_text_track_count: (handle: bigint, count: number) => number;
  readonly _lux_player_text_track_at: (handle: bigint, index: number, track: number) => number;
  readonly _lux_player_add_text_track: (handle: bigint, kind: number, label: number, labelSize: number, language: number, languageSize: number, track: number) => number;
  readonly _lux_player_add_text_track_from_url: (handle: bigint, kind: number, url: number, urlSize: number, label: number, labelSize: number, language: number, languageSize: number, track: number) => number;
  readonly _lux_text_track_release: (track: bigint) => number;
  readonly _lux_text_track_get_kind: (track: bigint, kind: number) => number;
  readonly _lux_text_track_get_mode: (track: bigint, mode: number) => number;
  readonly _lux_text_track_set_mode: (track: bigint, mode: number) => number;
  readonly _lux_text_track_get_id: (track: bigint, id: number, size: number) => number;
  readonly _lux_text_track_get_label: (track: bigint, label: number, size: number) => number;
  readonly _lux_text_track_get_language: (track: bigint, language: number, size: number) => number;
  readonly _lux_text_track_active_cue_count: (track: bigint, count: number) => number;
  readonly _lux_text_track_active_cue_at: (track: bigint, index: number, cue: number, text: number, size: number) => number;
  readonly _lux_text_track_cue_count: (track: bigint, count: number) => number;
  readonly _lux_text_track_cue_at: (track: bigint, index: number, cue: number, runs: number, runCapacity: number, data: number, dataSize: number) => number;
  readonly _lux_text_track_add_cue: (track: bigint, cue: number, runs: number, data: number, dataSize: number, id: number, added: number) => number;
  readonly _lux_text_track_add_bitmap_cue: (track: bigint, cue: number, rgba: number, rgbaSize: number, id: number, added: number) => number;
  readonly _lux_text_track_remove_cue: (track: bigint, id: bigint) => number;
  readonly _lux_player_audio_track_count: (handle: bigint, count: number) => number;
  readonly _lux_player_audio_track_at: (handle: bigint, index: number, track: number, strings: number, stringsSize: number) => number;
  readonly _lux_player_select_audio_track: (handle: bigint, id: number, idSize: number, selected: number) => number;
  readonly _lux_player_video_track_count: (handle: bigint, count: number) => number;
  readonly _lux_player_video_track_at: (handle: bigint, index: number, track: number, strings: number, stringsSize: number) => number;
  readonly _lux_player_select_video_track: (handle: bigint, id: number, idSize: number, selected: number) => number;
  readonly _lux_player_clear_video_track_selection: (handle: bigint, cleared: number) => number;
  readonly _lux_ui_create?: (player: bigint, config: number, ui: number) => number;
  readonly _lux_ui_destroy?: (ui: bigint) => number;
  readonly _lux_ui_dispatch?: (ui: bigint, intent: number) => number;
  readonly _lux_ui_dispatch_key?: (ui: bigint, key: number, keySize: number, handled: number) => number;
  readonly _lux_ui_notify_presentation?: (ui: bigint, presentation: number) => number;
  readonly _lux_ui_report_gamut?: (ui: bigint, gamut: number) => number;
  readonly _lux_ui_report_presentation_available?: (ui: bigint, presentation: number, available: number) => number;
  readonly _lux_ui_report_ad_event?: (ui: bigint, event: number) => number;
  readonly _lux_ui_report_contexts?: (ui: bigint, contexts: number) => number;
  readonly _lux_ui_take_frame?: (ui: bigint, frame: number) => number;
  readonly _lux_ui_read_section?: (ui: bigint, section: number, json: number, size: number) => number;
  readonly _lux_ui_poll_effect?: (ui: bigint, effect: number, text: number, size: number, available: number) => number;
  readonly _lux_ui_get_time?: (ui: bigint, now: number) => number;
  readonly _lux_ui_register_control?: (ui: bigint, name: number, nameSize: number, labelKey: number, labelKeySize: number, iconToken: number, iconTokenSize: number, slot: number, controlId: number) => number;
  readonly _lux_ui_update_control?: (ui: bigint, name: number, nameSize: number, visible: number, enabled: number, pressed: number) => number;
  readonly _lux_theme_register?: (handle: bigint, registration: number, registered: number) => number;
  readonly _lux_theme_read_report?: (handle: bigint, json: number, jsonSize: number) => number;
  readonly _lux_player_take_caption_frame?: (handle: bigint, frame: number) => number;
  readonly _lux_player_read_caption_frame?: (handle: bigint, json: number, size: number) => number;
  readonly UTF8ToString: (pointer: number, maxBytesToRead?: number) => string;
  readonly stringToUTF8: (value: string, pointer: number, maxBytesToWrite: number) => number;
  readonly lengthBytesUTF8: (value: string) => number;
}

export type LuxRequestHook = (request: {
  readonly url: string;
  readonly init: RequestInit;
}) => void | {
  readonly url?: string;
  readonly init?: RequestInit;
};

export declare function setRequestHook(module: LuxModule, hook: LuxRequestHook | null): void;

export class LuxBindingError extends Error {
  readonly status: LuxStatus;
}

export interface LuxThemeDiagnostic {
  readonly severity: "error" | "warning";
  readonly rule: string;
  readonly file: string;
  readonly member: string;
  readonly message: string;
}

export interface LuxThemeReport {
  readonly operation: "registration" | "selection";
  readonly registered?: boolean;
  readonly version?: string;
  readonly applied: boolean;
  readonly id: string;
  readonly diagnostics: readonly LuxThemeDiagnostic[];
}

export interface LuxThemeRegistrationOptions {
  readonly digest?: string;
  readonly allowDowngrade?: boolean;
  readonly allowPublisherChange?: boolean;
}

export class LuxMediaError extends Error {
  readonly code: 1 | 2 | 3 | 4;
  readonly name: "MediaError";
  readonly detail?: LuxErrorDetail;
  readonly luxCode?: number;
}

export class LuxTextTrack {
  private constructor(module: LuxModule, handle: bigint);
  private readonly module: LuxModule;
  private readonly handle: bigint;
  dispose(): void;
  readonly kind: LuxTextTrackKind;
  mode: LuxTextTrackMode;
  readonly id: string;
  readonly label: string;
  readonly language: string;
  readonly activeCues: readonly LuxTextCue[];
  getActiveCues(): readonly LuxTextCue[];
  readonly cues: readonly LuxStyledCue[];
  getCues(): readonly LuxStyledCue[];
  addCue(cue: LuxStyledCueInit): bigint | null;
  addBitmapCue(cue: LuxBitmapCueInit): bigint | null;
  removeCue(id: bigint): void;
}

export interface LuxPlayerEventMap {
  loadstart: CustomEvent<LuxEventData<"loadstart">>;
  progress: CustomEvent<LuxEventData<"progress">>;
  suspend: CustomEvent<LuxEventData<"suspend">>;
  abort: CustomEvent<LuxEventData<"abort">>;
  error: CustomEvent<LuxEventData<"error">>;
  emptied: CustomEvent<LuxEventData<"emptied">>;
  stalled: CustomEvent<LuxEventData<"stalled">>;
  loadedmetadata: CustomEvent<LuxEventData<"loadedmetadata">>;
  loadeddata: CustomEvent<LuxEventData<"loadeddata">>;
  canplay: CustomEvent<LuxEventData<"canplay">>;
  canplaythrough: CustomEvent<LuxEventData<"canplaythrough">>;
  playing: CustomEvent<LuxEventData<"playing">>;
  waiting: CustomEvent<LuxEventData<"waiting">>;
  seeking: CustomEvent<LuxEventData<"seeking">>;
  seeked: CustomEvent<LuxEventData<"seeked">>;
  ended: CustomEvent<LuxEventData<"ended">>;
  durationchange: CustomEvent<LuxEventData<"durationchange">>;
  timeupdate: CustomEvent<LuxEventData<"timeupdate">>;
  play: CustomEvent<LuxEventData<"play">>;
  pause: CustomEvent<LuxEventData<"pause">>;
  ratechange: CustomEvent<LuxEventData<"ratechange">>;
  resize: CustomEvent<LuxEventData<"resize">>;
  volumechange: CustomEvent<LuxEventData<"volumechange">>;
  warning: CustomEvent<LuxEventData<"warning">>;
  liveedgechange: CustomEvent<LuxEventData<"liveedgechange">>;
  audiotrackadd: CustomEvent<LuxEventData<"audiotrackadd">>;
  audiotrackremove: CustomEvent<LuxEventData<"audiotrackremove">>;
  audiotrackschange: CustomEvent<LuxEventData<"audiotrackschange">>;
  videotrackadd: CustomEvent<LuxEventData<"videotrackadd">>;
  videotrackremove: CustomEvent<LuxEventData<"videotrackremove">>;
  videotrackschange: CustomEvent<LuxEventData<"videotrackschange">>;
  texttrackadd: CustomEvent<LuxEventData<"texttrackadd">>;
  texttrackremove: CustomEvent<LuxEventData<"texttrackremove">>;
  texttrackschange: CustomEvent<LuxEventData<"texttrackschange">>;
  keystatuschange: CustomEvent<LuxEventData<"keystatuschange">>;
  drmsessionupdate: CustomEvent<LuxEventData<"drmsessionupdate">>;
  outputcommitted: CustomEvent<LuxOutputCommittedDetail>;
}

export class LuxPlayer extends EventTarget {
  private constructor(module: LuxModule, handle: bigint, notifyPointer: number);
  private readonly module: LuxModule;
  private readonly handle: bigint;
  addEventListener<K extends keyof LuxPlayerEventMap>(type: K, listener: ((this: LuxPlayer, event: LuxPlayerEventMap[K]) => void) | { handleEvent(event: LuxPlayerEventMap[K]): void } | null, options?: boolean | AddEventListenerOptions): void;
  removeEventListener<K extends keyof LuxPlayerEventMap>(type: K, listener: ((this: LuxPlayer, event: LuxPlayerEventMap[K]) => void) | { handleEvent(event: LuxPlayerEventMap[K]): void } | null, options?: boolean | EventListenerOptions): void;
  static create(module: LuxModule, options?: LuxPlayerCreateOptions): LuxPlayer;
  get committedOutput(): LuxOutputPath | null;
  get src(): string;
  set src(source: string);
  get currentTime(): number;
  set currentTime(seconds: number);
  get seeking(): boolean;
  get paused(): boolean;
  get ended(): boolean;
  get autoplay(): boolean;
  set autoplay(value: boolean);
  get loop(): boolean;
  set loop(value: boolean);
  get duration(): number;
  get isAtLiveEdge(): boolean;
  get liveLatency(): number;
  get targetLatency(): number;
  get contentTime(): number;
  seekToContentTime(seconds: number): boolean;
  get adBreaks(): readonly LuxAdBreak[];
  get currentAdBreak(): LuxAdBreak | null;
  get currentAdBreakTime(): number;
  get buffered(): readonly LuxTimeRange[];
  get seekable(): readonly LuxTimeRange[];
  get audioTracks(): readonly LuxAudioTrack[];
  get videoTracks(): readonly LuxVideoTrack[];
  get preload(): LuxPreload;
  set preload(value: LuxPreload);
  get playbackRate(): number;
  set playbackRate(rate: number);
  get defaultPlaybackRate(): number;
  set defaultPlaybackRate(rate: number);
  get preservesPitch(): boolean;
  set preservesPitch(value: boolean);
  get volume(): number;
  set volume(value: number);
  get muted(): boolean;
  set muted(value: boolean);
  get readyState(): number;
  get networkState(): number;
  get error(): LuxMediaError | null;
  get faulted(): boolean;
  dispose(): void;
  load(): void;
  play(): Promise<void>;
  pause(): void;
  fastSeek(seconds: number): void;
  canPlayType(type: string): "" | "maybe" | "probably";
  setSource(source: string): void;
  getSource(): string;
  getCurrentTime(): number;
  setCurrentTime(seconds: number): void;
  isSeeking(): boolean;
  isPaused(): boolean;
  hasEnded(): boolean;
  getAutoplay(): boolean;
  setAutoplay(autoplay: boolean): void;
  getLoop(): boolean;
  setLoop(loop: boolean): void;
  getDuration(): number;
  getStartDate(): Date;
  dateAt(seconds: number): Date;
  seekToLive(): boolean;
  getBuffered(): readonly LuxTimeRange[];
  getSeekable(): readonly LuxTimeRange[];
  getPreload(): LuxPreload;
  setPreload(preload: LuxPreload): void;
  getVolume(): number;
  setVolume(volume: number): void;
  isMuted(): boolean;
  setMuted(muted: boolean): void;
  getPlaybackRate(): number;
  setPlaybackRate(rate: number): void;
  getDefaultPlaybackRate(): number;
  setDefaultPlaybackRate(rate: number): void;
  getPreservesPitch(): boolean;
  setPreservesPitch(preservesPitch: boolean): void;
  getReadyState(): number;
  getNetworkState(): number;
  getError(): LuxMediaError | null;
  getStatistics(): LuxStatistics;
  getAudioTracks(): readonly LuxAudioTrack[];
  getVideoTracks(): readonly LuxVideoTrack[];
  getAdBreaks(): readonly LuxAdBreak[];
  getCurrentAdBreak(): LuxAdBreak | null;
  setStitchedAdBreaks(breaks: readonly LuxStitchedAdBreak[]): boolean;
  setServerGuidedAdBreaks(breaks: readonly LuxServerGuidedAdBreak[]): boolean;
  setClientSideAdBreaks(breaks: readonly LuxClientSideAdBreak[]): boolean;
  reportClientSideAdBreak(id: string, time: number): boolean;
  endClientSideAdBreak(): void;
  setAdTimeMapping(mapping: LuxAdTimeMapping | null): void;
  setTimedMetadataListener(listener: ((metadata: LuxTimedMetadata) => void) | null): void;
  canSkipAdBreak(): boolean;
  skipAdBreak(): boolean;
  setAdRestrictionListener(listener: ((restriction: LuxAdRestriction) => void) | null): void;
  selectAudioTrack(id: string): boolean;
  selectVideoTrack(id: string): boolean;
  clearVideoTrackSelection(): boolean;
  getTextTracks(): LuxTextTrack[];
  addTextTrack(kind: LuxTextTrackKind, label: string, language: string): LuxTextTrack;
  addTextTrackFromUrl(url: string, kind: LuxTextTrackKind, label: string, language: string): LuxTextTrack;
  getSetting<K extends LuxSettingKey>(key: K): LuxSettingValues[K];
  setSetting<K extends LuxSettingKey>(key: K, value: LuxSettingValues[K]): void;
  setAppSetting<K extends LuxSettingKey>(key: K, value: LuxSettingValues[K]): void;
  resetUserSetting(key: LuxSettingKey): void;
  registerTheme(bundle: ArrayBuffer | ArrayBufferView, options?: LuxThemeRegistrationOptions): LuxThemeReport;
  getThemeReport(): LuxThemeReport | null;
}

export interface MediaPayloadCopyStats {
  readonly samples: number;
  readonly copies: number;
  readonly bytesCopied: number;
}

export interface LuxEncodedVideoChunkOptions {
  readonly type: "key" | "delta";
  readonly timestamp: number;
  readonly duration?: number;
}

export class MediaPayloadTransfer {
  appendBuffer(sourceBuffer: SourceBuffer, bytes: Uint8Array): void;
  copyForBrowser(bytes: Uint8Array): Uint8Array;
  createEncodedVideoChunk(EncodedVideoChunkType: new (options: LuxEncodedVideoChunkOptions & { readonly data: Uint8Array }) => unknown, init: LuxEncodedVideoChunkOptions, bytes: Uint8Array): unknown;
  readonly stats: MediaPayloadCopyStats;
  reset(): void;
}

export function mapMediaErrorCode(code: number): 1 | 2 | 3 | 4;
export function mapErrorCategory(category: string): 2 | 3 | 4;
