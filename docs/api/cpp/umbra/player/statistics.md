\file umbra/player/statistics.h
Stable values returned by a Player's QoE statistics model.

\enum umbra::player::MetricStability
Stability label attached to every statistic. `kStable` is part of the supported snapshot contract; `kUnstable` marks diagnostic values whose meaning may change.

\var umbra::player::MetricStability::kStable
The metric has a stable documented contract.

\var umbra::player::MetricStability::kUnstable
The metric is diagnostic and may change without a stable API guarantee.

\struct umbra::player::Statistic
An optional metric value and its stability label. An empty value means that no applicable sample exists.

\struct umbra::player::StatisticsSnapshot
Event-derived statistics owned by one Player and shared by that player's API consumers and debug overlays. CTA-2066 fields use its public names and formulas. Other fields use the Lux-specific definitions below.

The statistics model is owned for the lifetime of its Player and is destroyed with that Player.

\enum umbra::player::RenditionCapReason
The limit behind the rendition height cap in force at the last automatic decision.

\var umbra::player::RenditionCapReason::kDisplay
The size of the box that shows the video, when `abr.cap_to_viewport` is on.

\var umbra::player::RenditionCapReason::kDecode
A decoder overload during this load.

\var umbra::player::RenditionCapReason::kSetting
The `abr.max_height` setting of the load.

\enum umbra::player::PlaybackPathKind
The playback path that a load took, as decided by `playback.path` and the rules of ADR-0045.

\var umbra::player::PlaybackPathKind::kPipeline
The sample-buffer pipeline: Lux fetches, demuxes and decodes, and the port renders.

\var umbra::player::PlaybackPathKind::kUrlPlayer
The platform URL player, which fetches and decodes the URL itself.

\enum umbra::player::PlaybackPathReason
Why a load took its playback path.

\var umbra::player::PlaybackPathReason::kDefault
`playback.path` is `auto` and nothing required the URL player.

\var umbra::player::PlaybackPathReason::kRequested
`playback.path` named the path.

\var umbra::player::PlaybackPathReason::kExternalPlayback
The load needed external playback, which only the URL player offers.

\var umbra::player::PlaybackPathReason::kInterstitials
The load needed HLS interstitials, which only the URL player offers.

\var umbra::player::PlaybackPathReason::kNoUrlPlayer
The port declares no URL player, so the pipeline took the load.

\var umbra::player::PlaybackPathReason::kUnsupportedSource
The URL player cannot play the source type, so the pipeline took the load.

\struct umbra::player::UnstableDebugStatistics
Explicitly unstable diagnostics returned only when the owning Player caller opts in through Statistics(true).

\var umbra::player::UnstableDebugStatistics::events_received
Number of metric events accepted by the current model; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::last_event_timestamp_ms
Timestamp of the latest accepted metric event in milliseconds; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::display_width
Width in pixels of the box that shows the video. Absent until the port reports a display box and after a new load; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::display_height
Height in pixels of the box that shows the video. Absent whenever `display_width` is absent; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::overload_height
Lowest video height at which the decoder chain overloaded during this load. Absent when no overload was reported; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::rendition_cap_height
Height of the tallest rendition that the lowest height limit admits at the last automatic decision. Absent when no limit excludes a rendition, when selection is manual, and after a new load; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::rendition_cap_reason
The limit that sets `rendition_cap_height`: the display box, a decoder overload or `abr.max_height`. Equal heights are attributed to the display first, then the overload. Absent with `rendition_cap_height`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::live_target_latency_ms
The effective live target latency in milliseconds, after the manifest signals and the live latency settings, such as `live.target_latency_ms`, are combined. Absent for non-live playback and after a new load; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::live_min_latency_ms
The lower bound of the live latency band in milliseconds that the catch-up controller keeps the playhead inside. Absent with `live_target_latency_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::live_max_latency_ms
The upper bound of the live latency band in milliseconds. Absent with `live_target_latency_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::playback_path
The path that the last load took. Absent before the first load of a source, when the load failed because the requested path was unavailable, and after the source is cleared; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::playback_path_reason
Why the last load took `playback_path`. Absent with `playback_path`; unstable diagnostic value.

\var umbra::player::StatisticsSnapshot::unstable_debug
Absent unless a caller explicitly requests the unstable debug extension.

\var umbra::player::StatisticsSnapshot::average_initial_startup_time_s
CTA-2066 Average Initial Startup Time: arithmetic mean of successful initial startup durations in seconds. A startup failure has no startup-time sample, and a seek or resumed playback does not count as a startup.

\var umbra::player::StatisticsSnapshot::startup_failures
`startup_failures` counts failures explicitly marked as occurring before the first playback start. It is not CTA-2066 Playback Failure Percentage.

\var umbra::player::StatisticsSnapshot::playback_failure_percentage
`playback_failure_percentage` is CTA-2066 Playback Failure Percentage: the percentage of completed playback sessions with at least one playback failure. Multiple failure events in one session count once.

\var umbra::player::StatisticsSnapshot::average_playback_stalled_count
`average_playback_stalled_count` is CTA-2066 Average Playback Stalled Count: the mean stall count across all playback sessions, represented as a fractional value when needed. A stall is a buffering interruption after startup; startup buffering and seeking are excluded.

\var umbra::player::StatisticsSnapshot::average_stalled_time_percentage
`average_stalled_time_percentage` is CTA-2066 Average Stalled Time Percentage: total stall duration divided by total watched time across playback sessions, expressed as a percentage. Startup buffering and seeking duration are excluded by the event producer.

\var umbra::player::StatisticsSnapshot::average_playback_bitrate_kbps
`average_playback_bitrate_kbps` is CTA-2066 Average Playback Bitrate in kbit/s: total `bitsPlayed` divided by total session media time. Bits are counted for media delivered to the port, including media that a later seek discards. The value is absent for a source that fetches no media segments, such as a progressive file.

\var umbra::player::StatisticsSnapshot::average_segment_bitrate_bps
`average_segment_bitrate_bps` is the Lux-specific unweighted arithmetic mean in bit/s of one bitrate sample per successfully completed media segment. Failed, retried and initialisation segments are excluded. This metric is not CTA-2066 Average Playback Bitrate.

\var umbra::player::StatisticsSnapshot::rendition_switch_count
`rendition_switch_count` counts rendition updates whose old and new bitrates differ. Repeated updates to the same bitrate are excluded; this is an Lux aggregate, not a CTA-2066 metric.

\var umbra::player::StatisticsSnapshot::dropped_frames
`dropped_frames` is the cumulative number of video frames the port reported dropped instead of presented. It does not decrease on a seek. It is an Lux-specific count.

\var umbra::player::StatisticsSnapshot::live_latency_ms
`live_latency_ms` is the most recently reported live-edge-to-playhead distance in milliseconds. For a DASH stream whose segments can be fetched before they are complete, it is measured from the synchronised wall clock. It is absent for non-live playback and is an Lux-specific metric.

\var umbra::player::Statistic::value
Optional metric value. An empty value means that no applicable sample exists.

\var umbra::player::Statistic::stability
Stability contract for the metric value.

\var umbra::player::UnstableDebugStatistics::transport_round_trip_ms
Round-trip time in milliseconds that the live protocol transport measured at its last report, such as SRT's smoothed RTT. Absent when the source has no transport figures, which is every source other than SRT today, and after a new load; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::transport_latency_ms
Receive latency in milliseconds that the transport negotiated with the sender. Absent with `transport_round_trip_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::transport_packets_received
Packets that the transport has received since the stream connected. A reconnect starts the count again. Absent with `transport_round_trip_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::transport_packets_lost
Packets that the transport detected as lost since the stream connected, before any retransmission recovered them. Absent with `transport_round_trip_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::transport_packets_retransmitted
Retransmitted packets that the transport received since the stream connected. Absent with `transport_round_trip_ms`; unstable diagnostic value.

\var umbra::player::UnstableDebugStatistics::transport_packets_dropped
Packets that arrived too late for the negotiated latency and were dropped since the stream connected. Absent with `transport_round_trip_ms`; unstable diagnostic value.
