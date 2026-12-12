# ABR decisions

[ADR-0056](../adr/0056-measure-the-link-calibrate-the-policy-and-let-one-window-own-forward-depth.md) fixes what the
automatic rendition decision is given and when its result reaches the port. This page is the model that the source,
the fetcher, the estimator, the policy and the statistics follow. [ADR-0033](../adr/0033-abr-algorithm-and-bandwidth-estimation.md)
chose the algorithm, [adaptation limits](adaptation-limits.md) the caps, and [track switching](track-switching.md)
the manual choices.

## Data flow

```text
transport ── chunks, timing ──▶ SegmentFetcher ── OnBytes / OnComplete / OnAbandoned ──▶ LinkMeter
                                                                                          │ LinkSample
                                                                                          ▼
SampleSink::PlaybackPosition ──▶ AdaptiveSource ◀── estimate ── BandwidthEstimator (one per Player)
SampleSink::AdaptationLimitsFor ─┘     │
                                       │ AbrSnapshot ──▶ AbrPolicy ──▶ AbrDecision
                                       │ SelectTrack (next segment)
                                       ▼
                         SampleSink::OnMediaDelivered ──▶ DeliveryAccounting ──▶ StatisticsModel
                                                     └──▶ rendition evidence (#966)
```

## Owners

| Quantity | Owner | Others read it through |
|---|---|---|
| Link throughput samples | `LinkMeter`, one per `AdaptiveSource` | `AdaptiveSource::OnTransferSample` |
| Bandwidth estimate | `BandwidthEstimator`, one per `Player`, shared by its loads | `GetEstimate` |
| Forward depth | The state machine (`buffer.forward_goal_ms`, ADR-0049) | The source's fetch window, `position + forward_goal` |
| Playhead | The port snapshot | `SampleSink::PlaybackPosition` |
| Caps | The state machine (ADR-0054) | `SampleSink::AdaptationLimitsFor` |
| The rendition of delivered media | `AdaptiveSource` | `SampleSink::OnMediaDelivered` |
| Switch and bit rate statistics | `DeliveryAccounting`, one per load | `StatisticsModel` |

## The link meter

`umbra::abr::LinkMeter` (`umbra/abr/internal_include/umbra/abr/link_meter.h`) sees every non-manifest transfer of
a source. It keeps one open window, which starts where the previous sample ended:

| Call | Effect |
|---|---|
| `OnBytes(transfer, bytes, arrival)` | Adds the bytes to the window. A transfer seen for the first time is busy from `arrival`. |
| `OnComplete(transfer, timing)` | Measures busy time using the network interval when available. Delivery timing runs from the earlier of the response start and first chunk to completion. The window counts the union of the intervals. |
| `OnComplete` with `cache_hit` | The transfer's bytes leave the open window and every closed window that holds them, and it adds no busy time to any of them. |
| `OnAbandoned(transfer, at)` | The transfer is busy until `at`. Its bytes stay, because they crossed the link. It no longer holds a closed window back. |
| `Reset()` | A new load. |

Once a window reaches the minimum byte count, a completion with a measured interval or coarse chunk timing waits
for the other transfers that have already contributed bytes. This lets the meter include their final network
times. A request that first delivers bytes during the wait can join the sample if it finishes in time.
An unfinished request keeps its bytes for the next window. If a pending body's measured interval starts before
that window, the meter uses delivery timing for its busy time and retains its measured time to first byte.

Invariants:

- **M1.** Busy time is the length of the union of the transfers' busy intervals inside the window. Overlap is
  counted once.
- **M2.** Every byte reported by `OnBytes` is in exactly one sample or still pending, unless its transfer was a
  cache hit or the meter was reset. The transport reports a cache hit only when the transfer completes, so a sample
  is released only when no transfer that contributed bytes to it is still active. A cache hit that completes
  late takes its bytes and its busy time out of the window that held them, and a window that falls below the
  minimum after that joins the next one.
- **M3.** A sample has at least the minimum number of bytes and a positive busy time. A smaller window stays open.
- **M4.** No interval reaches before the end of the previous sample, so no time is counted twice.
- **M5.** The meter has no clock of its own. Every time comes from the transport, so tests are exact.

## The policy

| Buffer level | Rule |
|---|---|
| Unknown (−1) | Throughput: the highest rung at or below 0.85 of the estimate. No emergency rule, no up-switch gate. |
| Below `low_buffer_ms` | Throughput, with the emergency rule and the `abr.switch_buffer_ms` up-switch gate. |
| At or above `low_buffer_ms` | The higher of the throughput choice and the calibrated BOLA choice, with the same emergency rule and gates. |

The ADR-0033 startup rule (the highest rung within 0.70 of the estimate) chooses the first rendition of a load.
Calibrated BOLA uses `uᵢ = ln(rᵢ / r₀) + 1`, `γp = (u_max − 1) / (B_target / B_min − 1)`, `V = B_min / γp` and
the score `(V·(uᵢ + γp) − Q) / rᵢ`. It chooses the lowest rung at `B_min` and the highest at `B_target`.

Invariants:

- **P1.** With a known buffer of at least `low_buffer_ms`, the policy never chooses a rung below the throughput
  choice.
- **P2.** The first rendition of a load is the startup choice, after the caps. Manifest order only breaks ties.
- **P3.** A decision is made at the start of a load and after each link sample. No decision is skipped for want of
  a position.

### Simulator effect

The throughput floor changes the committed synthetic results (`test/umbra/abr/baseline.csv`). The policy climbs to
the highest rung the estimate carries as soon as the up-switch gate opens, instead of waiting for the buffer rule.

| Trace | Rebuffer ratio | Bitrate efficiency | Switches per minute |
|---|---|---|---|
| `oscillation` | 0.00236, unchanged | 0.537 to 0.599 | 1.00, unchanged |
| `outage` | 0.0038 to 0.0290 | 0.842 to 0.863 | 1.15 to 1.47 |
| `ramp` | 0.0232, unchanged | 0.667 to 0.673 | 2.25 to 2.00 |
| `step_drop` | 0.0029 to 0.0029 (slightly lower) | 0.752 to 0.780 | 1.07 to 2.11 |

The `outage` trace stalls more because the 3 Mbit/s top rung of the simulator ladder is inside 0.85 of the 4 Mbit/s
link, so the buffer is 18.5 s when the 20 s outage starts instead of more than 20 s. Invariant P1 forbids choosing
a lower rung there, so the baseline records the new result rather than the policy hiding it.
`step_drop` switches more often because the buffer rule lifts the rung above a 1 Mbit/s link while the buffer is
above 20 s, then returns to the rung the link carries as the buffer falls.

## Forward depth

The source's fetch window for each stream ends at the playhead plus `buffer.forward_goal_ms`. The playhead is the
sink's `PlaybackPosition` for the current ticket, or the last position it reported, or the seek target before the
first report. Across a DASH period gap, the default window skips the time for which that stream has no media.
The remaining goal applies on the far side of the gap.

- **D1.** The fetch frontier is at most one segment beyond the playhead plus the forward goal.
- **D2.** Each stream has at most one media request in flight (`FetchConfig::max_media_requests_per_stream`,
  default 1).

## Delivery reports

`SampleSink::OnMediaDelivered(ticket, track_id, DeliveredMedia)` reports each segment when its first sample reaches
the sink. `umbra::pipeline::DeliveryAccounting` (`umbra/pipeline/internal_include/umbra/pipeline/delivery_accounting.h`)
turns the reports into metrics:

- **R1.** A `RenditionUpdate` is emitted when a track's rendition differs from the one delivered before it on that
  track, across tickets. The first rendition of a load emits none.
- **R2.** A `BitrateSample` (bits and media duration) is emitted for each video segment, or for each audio segment
  when the presentation has no video. Text emits nothing.
- **R3.** `StatisticsModel` counts a switch only when the bit rate changes, so two renditions with equal declared
  bit rates do not add to `renditionSwitchCount`.

## Where deliveries come from

`AdaptiveSource` marks each fetched media segment when it demuxes it and queues the mark with the segment's first
sample that survives trimming. When that sample is handed to the sink, the source calls `OnMediaDelivered` first and
`OnSamples` second, so a batch that spans several segments reports each of them before the samples. A segment whose
samples are all trimmed or dropped reports nothing, and a seek or a track restart discards the marks of the samples it
discards.

- **S1.** `DeliveredMedia` carries the stream type of the track's queue, the track identifier as `rendition_id`, the
  declared bit rate (`Track::bandwidth_bps`, else the average, else 0), the size of the fetched segment in bytes, and
  the segment's start and duration on the presentation timeline, clipped to the end of the period.
- **S2.** Muxed audio inside a video segment is not reported; the video segment carries the report.
- **S3.** `PlaybackStateMachine` owns one `DeliveryAccounting` per load, reset when the source opens with `has_video`
  taken from the opened streams. It ignores reports whose ticket is not the current source ticket and passes each
  metric through `Config::on_metric`, which the player routes to its statistics model. A seek that resumes in another
  rendition therefore counts one switch, and the bit rate statistics include media that a later seek discards.
- **S4.** A progressive source never reports, so `renditionSwitchCount` stays 0 and both bit rate statistics stay
  absent.

## Status

| Part | State | Work item |
|---|---|---|
| `LinkMeter` with tests | On `main` with this design | #1036 |
| `SampleSink::OnMediaDelivered`, `DeliveredMedia`, `DeliveryAccounting` with tests | On `main` with this design | #1036 |
| The fetcher feeds the meter; the source estimates from link samples; one media request per stream | Done, with the meter holding a sample until its transfers are classified and the fetcher holding a stream's next media slot until the decision applies | #1040 |
| The estimator is per player and configured from settings; startup decision | On `main` | #1041 |
| Calibrated BOLA, the throughput floor and an unknown buffer level | On `main`; the simulator baseline moved (see "Simulator effect") | #1042 |
| Fetch window at the playhead plus the forward goal; buffer level as defined | On `main` | #1043 |
| The source reports deliveries; the state machine accounts them into the player's statistics | On `main` (see "Where deliveries come from") | #1044 |
| Web transport timing from Resource Timing | The link meter uses the network interval when available (see [web networking](web-networking.md)) | #1045 |
| ABR simulator scenarios and a browser check of the demo presets | Not started | #1046 |

Two defects found by the same browser runs are tracked separately: an automatic switch that leaves a hole of one or
two segments (#1047), and a web playhead that freezes at a hole without `waiting` (#1048).
