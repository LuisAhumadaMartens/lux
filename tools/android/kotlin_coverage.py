import argparse
import pathlib
import re
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/web"))

from js_coverage import check_classified, declarations


PLAYER_INCLUDE = ROOT / "umbra/player/include/umbra/player"
PLAYER_HEADER = PLAYER_INCLUDE / "player.h"
TEXT_TRACK_HEADER = PLAYER_INCLUDE / "text_track.h"
EVENTS_HEADER = PLAYER_INCLUDE / "events.h"
C_API_HEADER = ROOT / "umbra/c_api/include/umbra/c_api/c_api.h"
JNI_DIRECTORY = ROOT / "antumbra/android/core/src/main/cpp"
KOTLIN_API = ROOT / "antumbra/android/core/api/lux-core.api"
COVERAGE_REPORT = ROOT / "docs/api/kotlin/bindings-coverage.md"

PLAYER_BINDINGS = {
    "Create": (["LuxPlayer.<init>"], "Bound through lux_player_create."),
    "src": (["LuxPlayer.source"], "Bound."),
    "set_src": (["LuxPlayer.source="], "Bound."),
    "Load": (["LuxPlayer.load", "LuxPlayer.prepare"], "Bound. `prepare` also sets the source and suspends until its metadata is loaded."),
    "CanPlayType": (["LuxPlayer.canPlayType"], "Bound as LuxCanPlayType."),
    "network_state": (["LuxPlayer.networkState"], "Bound as the numeric value."),
    "Play": (["LuxPlayer.play", "LuxPlayer.awaitPlay"], "Bound. `awaitPlay` suspends until the request settles."),
    "Pause": (["LuxPlayer.pause"], "Bound."),
    "paused": (["LuxPlayer.paused"], "Bound."),
    "ended": (["LuxPlayer.ended"], "Bound."),
    "autoplay": (["LuxPlayer.autoplay"], "Bound."),
    "set_autoplay": (["LuxPlayer.autoplay="], "Bound."),
    "loop": (["LuxPlayer.loop"], "Bound."),
    "set_loop": (["LuxPlayer.loop="], "Bound."),
    "current_time": (["LuxPlayer.currentTime"], "Bound."),
    "set_current_time": (["LuxPlayer.currentTime="], "Bound."),
    "FastSeek": (["LuxPlayer.fastSeek"], "Bound."),
    "seeking": (["LuxPlayer.seeking"], "Bound."),
    "duration": (["LuxPlayer.duration"], "Bound."),
    "buffered": (["LuxPlayer.buffered"], "Bound as a list of LuxTimeRange values."),
    "seekable": (["LuxPlayer.seekable"], "Bound as a list of LuxTimeRange values."),
    "ready_state": (["LuxPlayer.readyState"], "Bound as the numeric value."),
    "preload": (["LuxPlayer.preload"], "Bound as LuxPreload."),
    "set_preload": (["LuxPlayer.preload="], "Bound as LuxPreload."),
    "playback_rate": (["LuxPlayer.playbackRate"], "Bound."),
    "set_playback_rate": (["LuxPlayer.playbackRate="], "Bound."),
    "default_playback_rate": (["LuxPlayer.defaultPlaybackRate"], "Bound."),
    "set_default_playback_rate": (["LuxPlayer.defaultPlaybackRate="], "Bound."),
    "preserves_pitch": (["LuxPlayer.preservesPitch"], "Bound."),
    "set_preserves_pitch": (["LuxPlayer.preservesPitch="], "Bound."),
    "volume": (["LuxPlayer.volume"], "Bound."),
    "set_volume": (["LuxPlayer.volume="], "Bound."),
    "muted": (["LuxPlayer.muted"], "Bound."),
    "set_muted": (["LuxPlayer.muted="], "Bound."),
    "error": (["LuxPlayer.error"], "Bound as LuxPlayerError with the catalogue code."),
    "text_tracks": (["LuxPlayer.textTracks"], "Bound as LuxTextTrack snapshots."),
    "AddTextTrack": (["LuxPlayer.addTextTrack"], "Bound."),
    "AddTextTrackFromUrl": (["LuxPlayer.addTextTrackFromUrl"], "Bound."),
    "audio_tracks": (["LuxPlayer.audioTracks"], "Bound as LuxAudioTrack snapshots."),
    "video_tracks": (["LuxPlayer.videoTracks"], "Bound as LuxVideoTrack snapshots."),
    "SelectAudioTrack": (["LuxPlayer.selectAudioTrack"], "Bound."),
    "SelectVideoTrack": (["LuxPlayer.selectVideoTrack"], "Bound."),
    "ClearVideoTrackSelection": (["LuxPlayer.clearVideoTrackSelection"], "Bound."),
    "GetStartDate": (["LuxPlayer.startDateMillis"], "Bound; null without a wall-clock mapping."),
    "DateAt": (["LuxPlayer.dateAtMillis"], "Bound; null without a wall-clock mapping."),
    "SeekToLive": (["LuxPlayer.seekToLive"], "Bound."),
    "is_at_live_edge": (["LuxPlayer.isAtLiveEdge"], "Bound."),
    "live_latency": (["LuxPlayer.liveLatency"], "Bound; null when the presentation is not live."),
    "target_latency": (["LuxPlayer.targetLatency"], "Bound; null when the presentation is not live."),
    "content_time": (["LuxPlayer.contentTime"], "Bound."),
    "SeekToContentTime": (["LuxPlayer.seekToContentTime"], "Bound."),
    "SetStitchedAdBreaks": (["LuxPlayer.setStitchedAdBreaks"], "Bound."),
    "SetServerGuidedAdBreaks": (["LuxPlayer.setServerGuidedAdBreaks"], "Bound."),
    "SetClientSideAdBreaks": (["LuxPlayer.setClientSideAdBreaks"], "Bound."),
    "ReportClientSideAdBreak": (["LuxPlayer.reportClientSideAdBreak"], "Bound."),
    "EndClientSideAdBreak": (["LuxPlayer.endClientSideAdBreak"], "Bound."),
    "ad_breaks": (["LuxPlayer.adBreaks"], "Bound as LuxAdBreak snapshots."),
    "current_ad_break": (["LuxPlayer.currentAdBreak"], "Bound; null outside a break."),
    "current_ad_break_time": (["LuxPlayer.currentAdBreakTime"], "Bound; NaN outside a break."),
    "CanSkipAdBreak": (["LuxPlayer.canSkipAdBreak"], "Bound."),
    "SkipAdBreak": (["LuxPlayer.skipAdBreak"], "Bound."),
    "SetAdTimeMapping": (["LuxPlayer.setAdTimeMapping"], "Bound."),
    "AddAdRestrictionListener": (["LuxPlayer.adRestrictions"], "Bound as a Flow of LuxAdRestriction values."),
    "AddTimedMetadataListener": (["LuxPlayer.timedMetadata"], "Bound as a Flow of LuxTimedMetadata values."),
    "Statistics": (["LuxPlayer.statistics"], "Bound as a LuxStatistics snapshot."),
    "settings": (["LuxPlayer.getSetting", "LuxPlayer.setSetting", "LuxPlayer.setAppSetting", "LuxPlayer.resetUserSetting"], "Bound with string keys and the generated typed keys."),
    "AddEventListener": (["LuxPlayer.events", "LuxPlayer.listener="], "Bound as a SharedFlow and a listener."),
    "DispatchEvents": ([], "The player drains the event queue itself on its application Looper."),
    "SetVideoOutput": (None, "Excluded until the Android Penumbra port can take a Surface (#185)."),
}

TEXT_TRACK_BINDINGS = {
    "kind": (["LuxTextTrack.kind"], "Bound."),
    "label": (["LuxTextTrack.label"], "Bound."),
    "language": (["LuxTextTrack.language"], "Bound."),
    "id": (["LuxTextTrack.id"], "Bound."),
    "mode": (["LuxTextTrack.mode"], "Bound."),
    "set_mode": (["LuxPlayer.setTextTrackMode"], "Bound."),
    "AddCue": (["LuxPlayer.addCue"], "Bound."),
    "AddBitmapCue": (["LuxPlayer.addBitmapCue"], "Bound."),
    "RemoveCue": (["LuxPlayer.removeCue"], "Bound."),
    "cues": (["LuxPlayer.cues"], "Bound as LuxTextCue snapshots."),
    "CueCount": (["LuxPlayer.cues"], "Bound through the cue snapshot."),
    "CueAt": (["LuxPlayer.cues"], "Bound through the cue snapshot."),
    "active_cues": (["LuxPlayer.activeCues"], "Bound as LuxActiveCue snapshots."),
    "ActiveCueCount": (["LuxPlayer.activeCues"], "Bound through the active cue snapshot."),
    "ActiveCueAt": (["LuxPlayer.activeCues"], "Bound through the active cue snapshot."),
    "bitmap_cues": (["LuxPlayer.takeCaptionFrame"], "Bitmap cues that are showing are part of the caption frame."),
    "ActiveBitmapCues": (["LuxPlayer.takeCaptionFrame"], "Bitmap cues that are showing are part of the caption frame."),
    "LoadSubRip": (None, "Excluded because addTextTrackFromUrl loads and decodes SubRip files inside the engine."),
    "LoadSubRipWithConverter": (None, "Excluded because the player supplies its port converter when loading SubRip tracks."),
    "SetEncodingOverride": (None, "Excluded because the text.encoding_override setting reaches it through setSetting."),
    "TextEncoding": (None, "Excluded because the C ABI does not carry the detected encoding."),
    "TextEncodingConfidence": (None, "Excluded because the C ABI does not carry the detection confidence."),
    "Update": (None, "Excluded because the player updates its own tracks from the media time."),
    "memory_usage_bytes": (None, "Excluded because the text track memory budget is internal to the engine."),
    "MemoryBudgetBytes": (None, "Excluded because the text track memory budget is internal to the engine."),
    "AddCueChangeListener": (None, "Excluded because text track events and the caption frame report cue changes."),
}

PUBLIC_TYPES = {
    "AdBreakInfo": (["LuxAdBreak"], "Bound."),
    "AdRestriction": (["LuxAdRestriction"], "Bound."),
    "AdRestrictionKind": (["LuxAdRestrictionKind"], "Bound."),
    "AdTimeMapping": (["LuxAdTimeMapping"], "Bound."),
    "AssCuePlacement": (["LuxAssCuePlacement"], "Bound."),
    "AudioTrack": (["LuxAudioTrack"], "Bound."),
    "AudioTrackKind": (["LuxAudioTrackKind"], "Bound."),
    "BitmapCue": (["LuxBitmapCue"], "Bound."),
    "CanPlayTypeResult": (["LuxCanPlayType"], "Bound."),
    "ClientSideAdBreak": (["LuxClientSideAdBreak"], "Bound."),
    "CueRegionMode": (["LuxCueRegion"], "Bound as part of LuxCueRegion."),
    "DrmSessionInfo": (["LuxQueueEntry$Event.detail"], "Bound as JSON in the event detail."),
    "ElementState": (["LuxEvent.currentTime", "LuxEvent.duration"], "Bound on every event; the other members are player properties."),
    "EventType": (["LuxEventType"], "Bound."),
    "FastSeekSnap": (None, "Excluded because the C ABI does not expose a fast-seek snap configuration."),
    "InterstitialAdBreak": (["LuxServerGuidedAdBreak"], "Bound."),
    "KeyStatus": (["LuxQueueEntry$Event.detail"], "Bound as JSON in the event detail."),
    "KeyStatusEntry": (["LuxQueueEntry$Event.detail"], "Bound as JSON in the event detail."),
    "LogLevel": (None, "Excluded because the C ABI does not carry engine logs."),
    "LogRecord": (None, "Excluded because the C ABI does not carry engine logs."),
    "LogSink": (None, "Excluded because the C ABI does not carry engine logs."),
    "MediaError": (["LuxPlayerError"], "Bound."),
    "MediaErrorCode": (["LuxMediaErrorCode"], "Bound."),
    "MetricStability": (None, "Excluded because the C ABI carries no stability marker."),
    "NetworkState": (["LuxPlayer.networkState"], "Bound as the numeric value."),
    "PlayCallback": (["LuxPlayer.awaitPlay"], "Bound as a suspending call."),
    "PlayResult": (["LuxPlayResult", "LuxPlayException"], "Bound."),
    "PlayResultCode": (["LuxPlayResult"], "Bound."),
    "PlaybackPathKind": (["LuxPlaybackPath"], "Bound."),
    "PlaybackPathReason": (["LuxPlaybackPathReason"], "Bound."),
    "Player": (["LuxPlayer"], "Bound."),
    "PlayerOptions": (None, "Excluded because the C ABI owns task-runner configuration and does not accept C++ callbacks."),
    "Preload": (["LuxPreload"], "Bound."),
    "ReadyState": (["LuxPlayer.readyState"], "Bound as the numeric value."),
    "RenditionCapReason": (["LuxRenditionCapReason"], "Bound."),
    "SettingValue": (["LuxSettingValue", "LuxSettingKey"], "Bound as typed setting keys."),
    "Settings": (["LuxPlayer.getSetting", "LuxPlayer.setSetting"], "Bound."),
    "SharedBitmapCue": (["LuxPlayer.takeCaptionFrame"], "Bound as part of the caption frame."),
    "Statistic": (["LuxStatistics"], "Bound as nullable values."),
    "StatisticsSnapshot": (["LuxStatistics"], "Bound."),
    "StitchedAdBreak": (["LuxStitchedAdBreak"], "Bound."),
    "StyledTextRun": (["LuxTextRun"], "Bound."),
    "Subscription": (["LuxPlayer.events", "LuxPlayer.listener="], "Flow collection and the listener property own event observation."),
    "TextCue": (["LuxTextCue"], "Bound."),
    "TextTrack": (["LuxTextTrack"], "Bound as snapshots; the player holds the operations."),
    "TextTrackKind": (["LuxTextTrackKind"], "Bound."),
    "TextTrackList": (["LuxPlayer.textTracks"], "Bound as a list."),
    "TextTrackListEventType": (["LuxTextTrackAddEvent", "LuxTextTrackRemoveEvent", "LuxTextTracksChangeEvent"], "Bound as events."),
    "TextTrackMode": (["LuxTextTrackMode"], "Bound."),
    "TimeRange": (["LuxTimeRange"], "Bound."),
    "TimeRanges": (["LuxPlayer.buffered", "LuxPlayer.seekable"], "Bound as lists."),
    "TimedMetadata": (["LuxTimedMetadata"], "Bound."),
    "TimedMetadataKind": (["LuxTimedMetadataKind"], "Bound."),
    "TraceCategory": (None, "Excluded because the C ABI does not carry engine traces."),
    "TracePhase": (None, "Excluded because the C ABI does not carry engine traces."),
    "TraceRecord": (None, "Excluded because the C ABI does not carry engine traces."),
    "TraceSink": (None, "Excluded because the C ABI does not carry engine traces."),
    "UnstableDebugStatistics": (["LuxStatistics"], "Bound with the members the C ABI carries."),
    "VideoOutputResult": (None, "Excluded until the Android Penumbra port can take a Surface (#185)."),
    "VideoTrack": (["LuxVideoTrack"], "Bound."),
    "VideoTrackKind": (["LuxVideoTrackKind"], "Bound."),
}

HTTP_EXCLUSION = "Excluded until Android networking supplies the HTTP transport (#189)."
C_API_EXCLUSIONS = {
    "lux_http_request_fail": HTTP_EXCLUSION,
    "lux_http_request_finish": HTTP_EXCLUSION,
    "lux_http_request_receive": HTTP_EXCLUSION,
    "lux_http_request_respond": HTTP_EXCLUSION,
    "lux_player_poll_entry": "Superseded by lux_player_poll_entry_with_detail, which the bindings call.",
    "lux_player_poll_event": "Superseded by lux_player_poll_entry_with_detail, which the bindings call.",
    "lux_player_set_video_output": "Excluded until the Android Penumbra port can take a Surface (#185).",
}


def public_types(directory):
    names = set()
    for header in sorted(directory.glob("*.h")):
        content = header.read_text(encoding="utf-8")
        names.update(re.findall(
            r"^(?:class|struct|enum class|enum) ([A-Z]\w*)(?: final)?(?: : [^{;\n]+)? \{", content, re.M))
        names.update(re.findall(r"^using ([A-Z]\w*)\s*=", content, re.M))
    return {name for name in names if name == "EventType" or not name.endswith("Event")}


def kotlin_api(path):
    classes = {}
    members = None
    for line in path.read_text(encoding="utf-8").splitlines():
        declared = re.match(r"public [\w ]*?(?:class|interface) cat/lux/(?:core/)?([\w$]+)", line)
        if declared:
            members = classes.setdefault(declared[1], set())
        elif line == "}":
            members = None
        elif members is not None:
            member = re.match(r"\tpublic [\w ]*?(?:fun|field) (\S+)", line)
            if member:
                members.add(member[1])
    return classes


def is_reachable(surface, classes):
    owner, _, member = surface.partition(".")
    if owner not in classes:
        return False
    if not member:
        return True
    name = member.removesuffix("=")
    accessor = name[:1].upper() + name[1:]
    if member.endswith("="):
        return f"set{accessor}" in classes[owner]
    return name in classes[owner] or f"get{accessor}" in classes[owner]


def check_surfaces(kind, bindings, classes):
    missing = sorted({
        surface
        for surfaces, _ in bindings.values()
        for surface in surfaces or []
        if not is_reachable(surface, classes)
    })
    if missing:
        raise RuntimeError(f"{kind} bindings name missing Kotlin API: " + ", ".join(missing))


def jni_identifiers(directory):
    names = set()
    for source in sorted(directory.iterdir()):
        if source.suffix in (".cc", ".h"):
            content = re.sub(r'"(?:\\.|[^"\\\n])*"', '""', source.read_text(encoding="utf-8"))
            names.update(re.findall(r"\blux_\w+", content))
    return names


def check_c_api():
    functions = set(re.findall(r"^\w[\w ]*?\b(lux_\w+)\(", C_API_HEADER.read_text(encoding="utf-8"), re.M))
    called = jni_identifiers(JNI_DIRECTORY) & functions
    stale = sorted(set(C_API_EXCLUSIONS) - (functions - called))
    if stale:
        raise RuntimeError("Stale C ABI exclusions: " + ", ".join(stale))
    unbound = sorted(functions - called - set(C_API_EXCLUSIONS))
    if unbound:
        raise RuntimeError("C ABI functions neither bound by JNI nor excluded: " + ", ".join(unbound))
    return len(called)


def table(title, column, prefix, bindings):
    lines = ["", f"## {title}", "", f"| {column} | Kotlin surface | Status | Reason |", "|---|---|---|---|"]
    for name, (surfaces, reason) in sorted(bindings.items()):
        status = "Excluded" if surfaces is None else "Bound" if surfaces else "Internal"
        surface = ", ".join(f"`{item.removesuffix('=')}`" for item in surfaces or []) or "—"
        lines.append(f"| `{prefix}{name}` | {surface} | {status} | {reason} |")
    return lines


def report():
    classes = kotlin_api(KOTLIN_API)
    check_classified("Player", declarations(PLAYER_HEADER, "Player") - {"Player"}, PLAYER_BINDINGS)
    check_classified("TextTrack", declarations(TEXT_TRACK_HEADER, "TextTrack") - {"TextTrack"}, TEXT_TRACK_BINDINGS)
    check_classified("public type", public_types(PLAYER_INCLUDE), PUBLIC_TYPES)
    check_surfaces("Player", PLAYER_BINDINGS, classes)
    check_surfaces("TextTrack", TEXT_TRACK_BINDINGS, classes)
    check_surfaces("Public type", PUBLIC_TYPES, classes)
    events = re.findall(r"^struct (\w+Event) \{", EVENTS_HEADER.read_text(encoding="utf-8"), re.M)
    unbound = sorted(event for event in events if f"Lux{event}" not in classes)
    if unbound:
        raise RuntimeError("Events without a Kotlin class: " + ", ".join(unbound))
    called = check_c_api()

    lines = [
        "# Kotlin binding coverage",
        "",
        "Generated by `tools/android/kotlin_coverage.py` from the installed C++ player headers, the C ABI header,",
        "the JNI sources and the Kotlin binary-compatibility baseline.",
        "",
        "A bound surface is a public class or member listed in `antumbra/android/core/api/lux-core.api`.",
        "The report records what an application can call, not what plays on Android today.",
    ]
    lines.extend(table("Player declarations", "C++ declaration", "Player::", PLAYER_BINDINGS))
    lines.extend(table("Text track declarations", "C++ declaration", "TextTrack::", TEXT_TRACK_BINDINGS))
    lines.extend(["", "## Events", "", "| C++ event | Kotlin class | Status |", "|---|---|---|"])
    lines.extend(f"| `{event}` | `Lux{event}` | Bound |" for event in events)
    lines.extend([
        "",
        "Every event carries its sequence, current time and duration. Error and warning events add the error code.",
        "Track events carry the track identifier and DRM session events the session as JSON, both in",
        "`LuxQueueEntry.Event.detail`. The C ABI does not carry the remaining payload members.",
    ])
    lines.extend(table("Public types", "C++ type", "", PUBLIC_TYPES))
    lines.extend([
        "",
        "## C ABI functions",
        "",
        f"The JNI sources call {called} C ABI functions. These are not called.",
        "",
        "| C ABI function | Reason |",
        "|---|---|",
    ])
    lines.extend(f"| `{name}` | {reason} |" for name, reason in sorted(C_API_EXCLUSIONS.items()))
    lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--output", action="store_true")
    arguments = parser.parse_args()
    result = report()
    if arguments.check:
        if COVERAGE_REPORT.read_text(encoding="utf-8") != result:
            raise SystemExit("Kotlin binding coverage report is stale; run tools/android/kotlin_coverage.py --output")
    elif arguments.output:
        COVERAGE_REPORT.write_text(result, encoding="utf-8")
    else:
        sys.stdout.write(result)


if __name__ == "__main__":
    main()
