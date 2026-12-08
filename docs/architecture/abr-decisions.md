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
| `OnComplete(transfer, timing)` | The transfer is busy from the earlier of its response start and its first chunk, never before the window start, until its completion. A sample is returned when the window holds at least the minimum. |
| `OnComplete` with `cache_hit` | The transfer's bytes leave the window, and it adds no busy time. |
| `OnAbandoned(transfer, at)` | The transfer is busy until `at`. Its bytes stay, because they crossed the link. |
| `Reset()` | A new load. |

Invariants:

- **M1.** Busy time is the length of the union of the transfers' busy intervals inside the window. Overlap is
  counted once.
- **M2.** Every byte reported by `OnBytes` is in exactly one sample or still pending, unless its transfer was a
  cache hit or the meter was reset.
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

## Forward depth

The source's fetch window for each stream ends at the playhead plus `buffer.forward_goal_ms`. The playhead is the
sink's `PlaybackPosition` for the current ticket, or the last position it reported, or the seek target before the
first report.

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

## Status

| Part | State | Work item |
|---|---|---|
| `LinkMeter` with tests | On `main` with this design | #1036 |
| `SampleSink::OnMediaDelivered`, `DeliveredMedia`, `DeliveryAccounting` with tests | On `main` with this design | #1036 |
| The fetcher feeds the meter; the source estimates from link samples; one media request per stream | Not started | #1040 |
| The estimator is per player and configured from settings; startup decision | Not started | #1041 |
| Calibrated BOLA, the throughput floor and an unknown buffer level | Not started | #1042 |
| Fetch window at the playhead plus the forward goal; buffer level as defined | Not started | #1043 |
| The source reports deliveries; the state machine accounts them into the player's statistics | Not started | #1044 |
| Web transport timing from Resource Timing | Not started | #1045 |
| ABR simulator scenarios and a browser check of the demo presets | Not started | #1046 |

Two defects found by the same browser runs are tracked separately: an automatic switch that leaves a hole of one or
two segments (#1047), and a web playhead that freezes at a hole without `waiting` (#1048).
