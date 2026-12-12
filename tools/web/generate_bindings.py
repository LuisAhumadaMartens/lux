import argparse
import json
import pathlib
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = ROOT / "web/bindings.json"
OUTPUT = ROOT / "web/lux.d.ts"
HEADER = """import type { LuxSettingKey, LuxSettingValues } from "./generated/settings.mjs";

export type { LuxSettingKey, LuxSettingKind, LuxSettingValues } from "./generated/settings.mjs";

export type LuxStatus = 0 | 1 | 2 | 3 | 4 | 5;
export type LuxTextTrackKind = 0 | 1 | 2 | 3 | 4;
export type LuxTextTrackMode = 0 | 1 | 2;
export type LuxPreload = 0 | 1 | 2;

export interface LuxTextCue {
  readonly id: bigint;
  readonly startTime: number;
  readonly endTime: number;
  readonly text: string;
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
}

export interface LuxErrorDetail {
  readonly code: number;
  readonly category: number;
  readonly severity: number;
  readonly retryable: boolean;
  readonly context: readonly (readonly [string, string])[];
  readonly cause: LuxErrorDetail | { readonly truncated: true } | null;
}

export interface LuxPlayError extends DOMException {
  readonly cause?: LuxMediaError;
  readonly detail?: LuxErrorDetail;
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
  readonly addFunction: (callback: (userData: number) => void, signature: string) => number;
  readonly removeFunction: (pointer: number) => void;
  readonly _lux_c_api_version: () => number;
  readonly _lux_negotiate_version: (info: number) => number;
  readonly _lux_player_create: (config: number, handle: number) => number;
  readonly _lux_player_destroy: (handle: bigint) => number;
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
  readonly _lux_ui_create?: (player: bigint, config: number, ui: number) => number;
  readonly _lux_ui_destroy?: (ui: bigint) => number;
  readonly _lux_ui_dispatch?: (ui: bigint, intent: number) => number;
  readonly _lux_ui_dispatch_key?: (ui: bigint, key: number, keySize: number, handled: number) => number;
  readonly _lux_ui_notify_presentation?: (ui: bigint, presentation: number) => number;
  readonly _lux_ui_take_frame?: (ui: bigint, frame: number) => number;
  readonly _lux_ui_read_section?: (ui: bigint, section: number, json: number, size: number) => number;
  readonly _lux_ui_poll_effect?: (ui: bigint, effect: number, text: number, size: number, available: number) => number;
  readonly _lux_ui_get_time?: (ui: bigint, now: number) => number;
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
}

"""
TAIL = """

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
"""


def render_event_map(events):
    entries = "\n".join(
        f"  {name}: CustomEvent<LuxEventData<\"{name}\">>;" for name in events)
    return f"export interface LuxPlayerEventMap {{\n{entries}\n}}\n\n"


def render_listener_methods(class_name):
    listener = (f"((this: {class_name}, event: LuxPlayerEventMap[K]) => void)"
                " | { handleEvent(event: LuxPlayerEventMap[K]): void } | null")
    return (
        f"  addEventListener<K extends keyof LuxPlayerEventMap>(type: K, listener: {listener}, options?: boolean | AddEventListenerOptions): void;\n"
        f"  removeEventListener<K extends keyof LuxPlayerEventMap>(type: K, listener: {listener}, options?: boolean | EventListenerOptions): void;"
    )


def render():
    spec = json.loads(SPEC.read_text())
    methods = "\n".join(f"  {name}{signature};" for name, signature in spec["methods"])
    event_map = render_event_map(spec["events"])
    listeners = render_listener_methods(spec["class"])
    return f"{HEADER}{event_map}export class {spec['class']} extends EventTarget {{\n  private constructor(module: LuxModule, handle: bigint, notifyPointer: number);\n  private readonly module: LuxModule;\n  private readonly handle: bigint;\n{listeners}\n{methods}\n}}{TAIL}"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    generated = render()
    if args.check:
        if OUTPUT.read_text() != generated:
            print(f"{OUTPUT.relative_to(ROOT)} is stale", file=sys.stderr)
            return 1
        return 0
    OUTPUT.write_text(generated)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
