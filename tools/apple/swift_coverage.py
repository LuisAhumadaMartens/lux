import argparse
import pathlib
import re
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
PLAYER_HEADER = ROOT / "umbra/player/include/umbra/player/player.h"
EVENTS_HEADER = ROOT / "umbra/player/include/umbra/player/events.h"
ABI_HEADER = ROOT / "umbra/c_api/include/umbra/c_api/abi.h"
SWIFT_HEADER = ROOT / "tools/apple/swiftpm-consumer/Sources/LuxConsumer/LuxPlayer.swift"
PLAYER_BINDINGS = {
    "Create": ("LuxPlayer.init", "Bound through lux_player_create."),
    "~Player": ("LuxPlayer.deinit", "Bound through lux_player_destroy."),
    "Player(const Player&)": (None, "Excluded because Swift classes use reference semantics and do not clone player handles."),
    "operator=(const Player&)": (None, "Excluded because Swift classes use reference semantics and do not assign player handles."),
    "src": ("LuxPlayer.source", "Bound through the C ABI source getter."),
    "set_src": ("LuxPlayer.source", "Bound through the C ABI source setter."),
    "Load": ("LuxPlayer.load", "Bound."),
    "CanPlayType": ("LuxPlayer.canPlayType", "Bound as LuxCanPlayTypeResult."),
    "network_state": ("LuxPlayer.networkState", "Bound."),
    "Play": ("LuxPlayer.play", "Bound."),
    "Pause": ("LuxPlayer.pause", "Bound."),
    "paused": ("LuxPlayer.isPaused", "Bound."),
    "ended": ("LuxPlayer.hasEnded", "Bound."),
    "autoplay": ("LuxPlayer.autoplay", "Bound."),
    "set_autoplay": ("LuxPlayer.setAutoplay", "Bound."),
    "loop": ("LuxPlayer.loop", "Bound."),
    "set_loop": ("LuxPlayer.setLoop", "Bound."),
    "current_time": ("LuxPlayer.currentTime", "Bound."),
    "set_current_time": ("LuxPlayer.currentTime", "Bound."),
    "FastSeek": ("LuxPlayer.fastSeek", "Bound through the C ABI's configured snap mode."),
    "seeking": ("LuxPlayer.isSeeking", "Bound."),
    "duration": ("LuxPlayer.duration", "Bound."),
    "buffered": ("LuxPlayer.buffered", "Bound as an array of LuxTimeRange values."),
    "seekable": ("LuxPlayer.seekable", "Bound as an array of LuxTimeRange values."),
    "ready_state": ("LuxPlayer.readyState", "Bound."),
    "preload": ("LuxPlayer.preload", "Bound as LuxPreload."),
    "set_preload": ("LuxPlayer.setPreload", "Bound as LuxPreload."),
    "playback_rate": ("LuxPlayer.playbackRate", "Bound."),
    "set_playback_rate": ("LuxPlayer.playbackRate", "Bound."),
    "default_playback_rate": ("LuxPlayer.defaultPlaybackRate", "Bound."),
    "set_default_playback_rate": ("LuxPlayer.setDefaultPlaybackRate", "Bound."),
    "preserves_pitch": ("LuxPlayer.preservesPitch", "Bound."),
    "set_preserves_pitch": ("LuxPlayer.setPreservesPitch", "Bound."),
    "volume": ("LuxPlayer.volume", "Bound."),
    "set_volume": ("LuxPlayer.volume", "Bound."),
    "muted": ("LuxPlayer.isMuted", "Bound."),
    "set_muted": ("LuxPlayer.isMuted", "Bound."),
    "error": ("LuxPlayer.mediaError", "Bound as a Swift error value."),
    "text_tracks": (None, "Excluded because the Swift wrapper does not expose text-track handles."),
    "AddTextTrack": (None, "Excluded because the Swift wrapper does not expose text-track handles."),
    "AddTextTrackFromUrl": (None, "Excluded because the C ABI has no entry point that loads a text track from a URL."),
    "audio_tracks": (None, "Excluded because the C ABI has no audio track list entry point."),
    "video_tracks": (None, "Excluded because the C ABI has no video track list entry point."),
    "SelectAudioTrack": (None, "Excluded because the C ABI has no audio track selection entry point."),
    "SelectVideoTrack": (None, "Excluded because the C ABI has no video rendition selection entry point."),
    "ClearVideoTrackSelection": (None, "Excluded because the C ABI has no video rendition selection entry point."),
    "GetStartDate": ("LuxPlayer.startDate", "Bound as an optional Date that is absent without a wall-clock mapping."),
    "DateAt": ("LuxPlayer.date(at:)", "Bound as an optional Date that is absent without a wall-clock mapping."),
    "Statistics": (None, "Excluded because the C ABI has no statistics entry point."),
    "settings": ("LuxPlayer.setting/setSetting", "Bound through the C ABI settings getters and setters."),
    "DispatchEvents": ("LuxPlayer.drainEvents", "Bound as main-actor event draining."),
    "AddEventListener": ("LuxPlayer.events", "Bound as a main-actor AsyncStream."),
}
EVENT_TYPES = [
    "LoadStartEvent", "ProgressEvent", "SuspendEvent", "AbortEvent", "ErrorEvent",
    "EmptiedEvent", "StalledEvent", "LoadedMetadataEvent", "LoadedDataEvent",
    "CanPlayEvent", "CanPlayThroughEvent", "PlayingEvent", "WaitingEvent",
    "SeekingEvent", "SeekedEvent", "EndedEvent", "DurationChangeEvent",
    "TimeUpdateEvent", "PlayEvent", "PauseEvent", "RateChangeEvent", "ResizeEvent",
    "VolumeChangeEvent", "WarningEvent",
]
EXCLUDED_EVENT_TYPES = [
    "AudioTrackAddEvent", "AudioTrackRemoveEvent", "AudioTracksChangeEvent",
    "VideoTrackAddEvent", "VideoTrackRemoveEvent", "VideoTracksChangeEvent",
    "TextTrackAddEvent", "TextTrackRemoveEvent", "TextTracksChangeEvent",
]
EXTRA_PUBLIC_TYPES = {
    "PlayerOptions": "Excluded because the C ABI owns task-runner configuration and does not accept C++ callbacks.",
    "FastSeekSnap": "Excluded because the C ABI does not expose a fast-seek snap configuration.",
    "NetworkState": "Bound as the numeric LuxPlayer.networkState value.",
    "ReadyState": "Bound as the numeric LuxPlayer.readyState value.",
    "Preload": "Bound as LuxPreload.",
    "MediaErrorCode": "Bound as LuxMediaError.code.",
    "MediaError": "Bound as LuxMediaError; catalogue detail fields are absent from the current C ABI.",
    "PlayResultCode": "Excluded because play completion results are not exposed by the current C ABI.",
    "PlayResult": "Excluded because the current C ABI discards the C++ Play callback result.",
    "PlayCallback": "Excluded because callback completion values are not exposed by the current C ABI.",
    "ElementState": "Excluded because the C ABI event payload contains only sequence, current time and duration.",
    "EventType": "Bound as LuxEvent cases.",
    "Subscription": "Excluded because Swift AsyncStream owns event observation lifetime.",
    "CanPlayTypeResult": "Bound as LuxCanPlayTypeResult.",
    "TimeRange": "Bound as LuxTimeRange.",
    "TimeRanges": "Bound as arrays of LuxTimeRange values.",
    "TextTrackKind": "Excluded because text tracks are not exposed by the Swift wrapper.",
    "TextTrackMode": "Excluded because text tracks are not exposed by the Swift wrapper.",
    "TextTrackListEventType": "Excluded because text-track list events are not exposed by the C ABI.",
    "StyledTextRun": "Excluded because text cues are not exposed by the C ABI.",
    "TextCue": "Excluded because text cues are not exposed by the C ABI.",
    "BitmapCue": "Excluded because text cues are not exposed by the C ABI.",
    "TextTrack": "Excluded because text tracks are not exposed by the Swift wrapper.",
    "TextTrackList": "Excluded because text tracks are not exposed by the Swift wrapper.",
    "MetricStability": "Excluded because statistics are not exposed by the current C ABI.",
    "Statistic": "Excluded because statistics are not exposed by the current C ABI.",
    "UnstableDebugStatistics": "Excluded because statistics are not exposed by the current C ABI.",
    "StatisticsSnapshot": "Excluded because statistics are not exposed by the current C ABI.",
}


def declarations(header):
    content = header.read_text(encoding="utf-8")
    if header == PLAYER_HEADER:
        content = content.split(" public:", 1)[-1].split(" private:", 1)[0]
    return set(re.findall(
        r"\b(?:void|bool|char|short|int|long|float|double|size_t|"
        r"u?int(?:8|16|32|64)_t|std::\w+(?:<[^;{}]+>)?|[A-Z]\w+)"
        r"(?:(?:\s*[*&]\s*)+|\s+)(\w+)\s*\(", content))


def report():
    player_declarations = declarations(PLAYER_HEADER)
    missing = sorted(player_declarations - set(PLAYER_BINDINGS) - {"Create", "Player"})
    if missing:
        raise RuntimeError("Unclassified Player declarations: " + ", ".join(missing))
    unparsed = {"~Player", "Player(const Player&)", "operator=(const Player&)"}
    stale = sorted(set(PLAYER_BINDINGS) - player_declarations - unparsed)
    if stale:
        raise RuntimeError("Stale Player classifications: " + ", ".join(stale))
    event_declarations = set(re.findall(r"struct (\w+Event)\s*\{", EVENTS_HEADER.read_text(encoding="utf-8")))
    if event_declarations != set(EVENT_TYPES) | set(EXCLUDED_EVENT_TYPES):
        raise RuntimeError("Event type inventory differs from events.h")
    abi = ABI_HEADER.read_text(encoding="utf-8")
    swift = SWIFT_HEADER.read_text(encoding="utf-8")
    abi_events = set(re.findall(r"LUX_EVENT_\w+", abi))
    swift_events = set(re.findall(r"LUX_EVENT_\w+", swift))
    if abi_events != swift_events:
        raise RuntimeError("C ABI and Swift event inventories differ")
    if "umbra::" in swift or "std::" in swift or '#include "umbra/' in swift:
        raise RuntimeError("Swift SDK declarations must not expose C++ types")
    lines = [
        "# Swift binding coverage",
        "",
        "Generated by `tools/apple/swift_coverage.py` from the installed C++ player headers.",
        "",
        "## Player declarations",
        "",
        "| C++ declaration | Swift surface | Status | Reason |",
        "|---|---|---|---|",
    ]
    for name in sorted(PLAYER_BINDINGS):
        surface, reason = PLAYER_BINDINGS[name]
        status = "Bound" if surface else "Excluded"
        surface_text = surface if surface else "—"
        lines.append(f"| `Player::{name}` | {surface_text} | {status} | {reason} |")
    lines.extend(["", "## Events", "", "| C++ event | Swift surface | Status |", "|---|---|---|"])
    for event in EVENT_TYPES:
        lines.append(f"| `{event}` | `LuxEvent` case | Bound |")
    for event in EXCLUDED_EVENT_TYPES:
        lines.append(f"| `{event}` | — | Excluded |")
    lines.extend([
        "",
        "Track list events are excluded because the C ABI has no audio, video or text track list events.",
        "Each `events` stream receives subsequent events independently. Cancelling one stream does not cancel",
        "others. `close()` finishes all streams and releases the player; streams created after close finish",
        "immediately. Destruction also finishes streams. Player operations are confined to the main actor.",
    ])
    lines.extend(["", "## Public types", "", "| C++ type | Status | Reason |", "|---|---|---|"])
    for name, reason in sorted(EXTRA_PUBLIC_TYPES.items()):
        status = "Bound" if reason.startswith("Bound") else "Excluded"
        lines.append(f"| `{name}` | {status} | {reason} |")
    lines.extend([
        "",
        "Event payload members other than sequence, current time and duration are excluded because the current C",
        "event struct does not carry them. This includes `ErrorEvent.error` and `WarningEvent.detail`.",
    ])
    lines.extend([
        "",
        "## Settings and Penumbra registration",
        "",
        "Settings get and set are bound through `lux_settings_get` and `lux_settings_set`.",
        "Penumbra registration is excluded: the current C ABI creates the reference player with an unavailable",
        "factory, and no Apple port registration entry point exists in the dependency branch. The Swift wrapper",
        "exposes player creation and reports unsupported operations through `LuxError.unsupported`.",
        "",
    ])
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", type=pathlib.Path)
    parser.add_argument("--output", type=pathlib.Path)
    arguments = parser.parse_args()
    result = report()
    if arguments.check:
        if arguments.check.read_text(encoding="utf-8") != result:
            raise SystemExit("Swift binding coverage report is stale")
    elif arguments.output:
        arguments.output.write_text(result, encoding="utf-8")
    else:
        sys.stdout.write(result)


if __name__ == "__main__":
    main()
