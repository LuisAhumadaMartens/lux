# 0056 — Measure the link, calibrate the policy, and let one window own forward depth

- **Status:** Accepted
- **Date:** 2026-12-08
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #1036

## Context

[ADR-0033](0033-abr-algorithm-and-bandwidth-estimation.md) chose a hybrid policy over a dual-EWMA estimator, and
every part of it exists in `umbra/abr/`. [ADR-0054](0054-publish-output-conditions-in-the-port-snapshot-and-let-the-source-pull-its-adaptation-limits.md)
gave the policy its caps, and #1010 connects them. What the policy is given, and when its answer reaches the
screen, still do not fit together. On 8 December 2026, with the web demo built from `main` and run in Chromium on
a fast connection:

- Big Buck Bunny (DASH) played 1024×576 for 20 s, dropped to 320×180, and stayed there for the next 60 s.
- Tears of Steel (DASH) started on its lowest rendition and never climbed.
- Apple's BipBop stepped down twice in its first 7 s although every response arrived in about 20 ms.
- `renditionSwitchCount` read 0 and both bit rate statistics stayed absent throughout.

Reading the code behind those runs gives seven causes:

1. **Each sample measures a share of the link.** The fetcher keeps up to four media requests in flight
   (`FetchConfig::max_media_requests`), and each completed request becomes its own sample, measured from its own
   first byte to its own last byte. During a fill, four requests share the link, so each sample is about a
   quarter of what the link carries. On the web, timestamps are taken when JavaScript reads the stream on the main
   thread, and the engine's task pump runs there too, so engine work stretches every transfer it overlaps.
2. **The start is manifest order.** `PickTrack` selects the first `Representation` or variant. The ADR-0033 startup
   rule (the highest rung within a conservative fraction of `abr.default_bandwidth_bps`) only runs when the
   current rendition becomes ineligible.
3. **BOLA ignores throughput and is calibrated against the wrong scale.** Above `low_buffer_ms` (10 s) the policy
   moves from the throughput rule to `BolaChoice`. Its objective, `b·ln(r/r₀) − (1 − b)(r/r₀ − 1)` with
   `b = buffer / 30 s`, chooses the lowest rendition until the buffer reaches about two-thirds of the target,
   whatever the link carries. Crossing 10 s therefore replaces the throughput choice with the lowest rung. This
   is the Big Buck Bunny drop.
4. **The source fetches twice the forward goal.** The sample store asks for media up to the playhead plus
   `buffer.forward_goal_ms`. `AdaptiveSource` also sets its own fetch window to the end of what it has delivered
   plus the same goal. The fetch frontier therefore runs 30 to 60 s ahead of the playhead, and any decision,
   which only affects segments not yet requested, reaches the screen that much later.
5. **The buffer level is guessed.** `buffer_ms` is the end of the furthest demuxed video sample minus the port's
   position. It is clamped to 0 when the position is past that end, and no decision is made at all when the
   position is unknown. A level of 0 fires the emergency down-switch on every decision.
6. **Nothing reports a switch.** `StatisticsModel` counts `RenditionUpdate` and averages `BitrateSample`, but no
   production code emits either, on any platform.
7. **The estimator and policy ignore their settings.** `AdaptiveSource` creates both with default
   configurations. #1010 hands the source the settings snapshot of the load, but nothing builds
   `BandwidthEstimatorConfig` or `AbrPolicyConfig` from it.

The same faults apply on desktop. They show first on the web because its demo uses public ladders on a fast link.

## Decision drivers

- A viewer on a fast link sees the best rendition the caps allow within seconds, and never sees a drop the link
  did not cause.
- An estimate means one thing: what the link carries while it is busy. It must not depend on how many requests
  the fetcher overlaps or on how busy the main thread is.
- A decision takes effect at the next segment, not one forward buffer later.
- One owner per quantity. The state machine owns forward depth (ADR-0049); the policy owns the choice; the
  source owns the identity of what it delivers.
- Statistics and the evidence log observe real switches, from the same point.
- Deterministic and testable on the fake clock and in the ABR simulator (#122).

## Considered options

For samples:

- **S1.** Keep a sample per request and add a concurrency correction (multiply by the number of overlapping
  requests).
- **S2.** Measure the link: count bytes from every transfer as they arrive, and divide by the time at least one
  transfer was active (the ExoPlayer `DefaultBandwidthMeter` model).

For requests in flight per stream:

- **R1.** Keep up to four media requests per stream.
- **R2.** One media request in flight per stream; audio and video still overlap.

For the steady rule:

- **P1.** Keep the BOLA objective and tune its constants.
- **P2.** Calibrate BOLA as its authors and dash.js do, and never choose below the throughput choice once the
  buffer is healthy.
- **P3.** Throughput only, with BOLA removed.

For forward depth:

- **D1.** Keep the source's own window and shorten it.
- **D2.** The source fetches up to the playhead plus the forward goal, the same window the store fills.

## Decision

Chosen: **S2, R2, P2 and D2**, with the start, buffer level, cadence, reporting and settings rules below.

### A sample is what the link carried while it was busy

`umbra::abr::LinkMeter` (`umbra/abr/internal_include/umbra/abr/link_meter.h`) turns overlapping transfers into
samples. The fetcher feeds it every non-manifest transfer of the source (media, initialisation and key requests,
for audio and video alike) because they share one link:

- `OnBytes(transfer, bytes, arrival)` for each body chunk, with the transport's arrival time;
- `OnComplete(transfer, request_start, response_start, completion, cache_hit)` once the body is complete;
- `OnAbandoned(transfer, at)` when a request fails or is cancelled.

The meter keeps an open window that starts where the previous sample ended. A transfer is busy from the later of
its response start and the window start until it completes. Before its response start is known, it is busy from
its first chunk. The window's busy time is the length of the union of those intervals, so four transfers sharing
one second count as one second, not four. When a transfer completes and the window holds at least
`abr.bandwidth.min_sample_bytes`, the meter returns a `LinkSample` (bytes, busy time, and that transfer's time to
first byte) and opens a new window at the completion time. A smaller window stays open, so short segments merge
into one sample instead of being dropped. The transport reports a cache hit only when the transfer completes, so
the meter releases a closed window as a sample once every transfer that delivered bytes into it has completed or
been abandoned. Bytes and busy time of a transfer the transport marks as a cache hit are removed from the window
that holds them, whenever it completes. Timestamps that go backwards are clamped to the window start, and a window with no busy time
yields no sample.

The estimator keeps its dual EWMA, its time-to-first-byte estimate and its weighting by sample duration. Busy time
is the duration a sample covers, so weighting by it now weighs each second of link use equally.

### One media request in flight per stream

`FetchConfig` gains `max_media_requests_per_stream`, default 1. Audio and video still fetch in parallel, as do
initialisation segments and prefetches. With one request per stream, each decision applies to the next segment,
and the ADR-0033 abandonment rule has a single request to abandon. hls.js and Shaka Player fetch one segment per
stream in the same way. Segments of 2 s or more amortise the round trip; for shorter low-latency parts, #220
revisits the limit.

### The first rendition comes from the policy

Before requesting the first video segment of a load, `AdaptiveSource` asks the policy for a startup decision:

- the candidates are the active switching set after the ADR-0054 caps;
- the estimate is the estimator's current value: `abr.default_bandwidth_bps` before any sample;
- `startup_safety_factor` (0.70) applies.

Manifest order only breaks ties. The estimator belongs to the player, not to the load. Each `AdaptiveSource` of a
`Player` receives the same estimator, so the second load on a player starts from what the first one measured.
The estimator is never process-global.

### The steady rule never voluntarily goes below the link

Below `low_buffer_ms` the policy keeps the throughput rule (the highest rung at or below 0.85 of the estimate). At
or above it, the choice is the higher of the throughput choice and the BOLA choice. BOLA is calibrated with the
utilities and parameters of the BOLA paper and the dash.js implementation:

- the utility of rung `i` is `uᵢ = ln(rᵢ / r₀) + 1`, so the lowest rung has utility 1;
- with `B_min = low_buffer_ms` and `B_target = target_buffer_ms`, `γp = (u_max − 1) / (B_target / B_min − 1)` and
  `V = B_min / γp`;
- the score of rung `i` at buffer level `Q` is `(V·(uᵢ + γp) − Q) / rᵢ`, and BOLA chooses the highest score.

With this calibration BOLA chooses the lowest rung at `B_min` and the highest at `B_target`, and in between it
climbs with the buffer. Taking the higher of the two choices lets a healthy buffer carry a rendition the estimate
alone would not, and never trades a rendition the link carries for buffer. The up-switch gate
(`abr.switch_buffer_ms`), the 3 s switch interval and the emergency rule stay as ADR-0033 defined them.

### One window owns forward depth

`AdaptiveSource` stops extending its fetch window from what it has delivered. Its window for each stream ends at
the playhead plus `buffer.forward_goal_ms`, the same goal the state machine fills the sample store to. The
playhead is the sink's `PlaybackPosition` for the current ticket, or the last position it reported, or the seek
target before the first report. The fetch frontier is then at most one segment beyond the goal, and a decision
reaches the screen after at most the forward goal. ADR-0053 still replaces buffered media for manual choices.
Automatic switches do not replace media, by design.

### The buffer level is measured or unknown

The level the policy sees is the end of the video media the source holds contiguously from the playhead (in the
port, in the sample store or in its own queue) minus the playhead. Before the first position of a generation it
is unknown, and the snapshot carries −1. On an unknown level the policy uses the throughput rule and skips both
the emergency rule and the up-switch gate. A decision is never skipped for want of a position, because the last
known one is used.

### When a decision is taken

At the start of a load and after each sample from the link meter. With one request per stream, that is before
each video segment request.

### What the source delivered is reported once, at delivery

`SampleSink::OnMediaDelivered(ticket, track_id, DeliveredMedia)` reports each segment when its first sample
reaches the sink. `DeliveredMedia` carries the stream type, the rendition's track identifier and declared bit rate,
the segment's bytes, and its presentation start and duration on the timeline the port sees. The default
implementation ignores it, so other sources and test sinks are unaffected.

`umbra::pipeline::DeliveryAccounting` turns those reports into the metrics `StatisticsModel` already counts:

- a `RenditionUpdate` (previous and new declared bit rate) whenever a track's rendition differs from the one
  delivered before it on the same track, across tickets, so a seek that resumes in another rendition counts;
- a `BitrateSample` per segment of the video track, or of the audio track when the presentation has no video;
- nothing for the first rendition of a load.

The state machine owns one accounting per load and hands its metrics to the player's statistics. The `rendition`
evidence record of #966 is written from the same delivery point. "Average playback bit rate" therefore means the
bit rate of the media delivered to the port, which includes media a later seek discards; the statistics reference
says so.

### Settings

The estimator's configuration comes from the load's settings snapshot (`abr.default_bandwidth_bps`,
`abr.estimator.fast_half_life_ms`, `abr.estimator.slow_half_life_ms`, `abr.bandwidth.min_sample_bytes`), and so
does the policy's `switch_buffer_ms` (`abr.switch_buffer_ms`). The meter uses the same minimum sample size. This
uses the snapshot that #1010 introduces. Because the estimator outlives a load, a new load applies the new
half-lives and minimum size but keeps the estimate.

### Timing on the web

The web transport takes `responseStart` and `responseEnd` from the request's `PerformanceResourceTiming` entry when
the browser exposes one, since the network stack stamps those regardless of the main thread. It sets
`cache_hit` when the entry's `transferSize` is 0 and its `decodedBodySize` is not. Without an entry it keeps the
stream-read timestamps. Cross-origin responses without `Timing-Allow-Origin` still expose `startTime` and
`responseEnd`, which bound the busy interval.

## Consequences

**Positive**

- Samples stop depending on how many requests overlap, and on the web they stop depending on engine work.
- The first segment already reflects the estimate and the caps. On a fast link the top allowed rung is reached
  once `abr.switch_buffer_ms` is buffered.
- A healthy buffer never pulls quality below what the link carries, so the Big Buck Bunny drop cannot occur.
- Automatic decisions reach the screen within one forward goal instead of two.
- `renditionSwitchCount`, `averagePlaybackBitrateKbps` and `averageSegmentBitrateBps` mean something on every
  platform, and they match the evidence log.

**Negative / costs**

- One request per stream lowers fill throughput on links with a long round trip and short segments. A fill after
  a seek takes longer than with four requests.
- The fetch window halves, so the source holds less media ahead. That is what `buffer.forward_goal_ms` always
  promised.
- The ABR simulator's baselines change with the policy, and #122's CSV baseline is regenerated with the policy
  change.
- Statistics count delivered media, not played media.

**Follow-ups**
- #1040 link samples and one media request per stream; #1041 startup decision and a per-player estimator;
  #1042 policy calibration; #1043 forward window and buffer level; #1044 delivery reports into the statistics;
  #1045 web timing from Resource Timing; #1046 simulator and browser checks.

## Pros and cons of the options

### S1. Per-request samples with a concurrency correction

- Good, because it is a small change to `RecordTransferSample`.
- Bad, because overlapping requests rarely share the link evenly, so multiplying by the number in flight guesses.
- Bad, because a request that starts as another ends is counted as fully shared.

### S2. Measure the link

- Good, because the result does not depend on scheduling. One request or four, a sample is what crossed the link.
- Good, because small transfers merge instead of being discarded.
- Bad, because it is new state in the fetch path, and active transfers need bookkeeping.

### R1. Up to four requests per stream

- Good, because a fill after a seek is faster on long round trips.
- Bad, because a decision applies only after the requests already in flight, which here meant 20 s of the start
  rendition.

### R2. One request per stream

- Good, because decisions apply to the next segment, and abandonment is well defined.
- Bad, because it adds a round trip per segment.

### P1. Keep the objective and tune it

- Good, because it is the smallest change.
- Bad, because no tuning of that objective makes it consult throughput, so it can still drop on a fast link.

### P2. Calibrated BOLA, never below throughput

- Good, because it follows the published algorithm and the dash.js reference.
- Good, because the buffer can lift quality and can never lower it below what the link carries.
- Bad, because the BOLA choice can sit above the throughput choice with a buffer that later drains, which the
  emergency rule must catch.

### P3. Throughput only

- Good, because it is simple.
- Bad, because ADR-0033 chose the hybrid for stability, and nothing measured here argues against that choice.

### D1. Keep and shorten the source's window

- Good, because it is local to the source.
- Bad, because two owners of one quantity drift again the next time either changes.

### D2. The source fetches the store's window

- Good, because ADR-0049 already makes the state machine the owner of forward depth.
- Bad, because the source must know the playhead, which it already pulls for its decisions.

## References

- [ADR-0033](0033-abr-algorithm-and-bandwidth-estimation.md), [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
  [ADR-0053](0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md),
  [ADR-0054](0054-publish-output-conditions-in-the-port-snapshot-and-let-the-source-pull-its-adaptation-limits.md)
- [BOLA: Near-optimal bitrate adaptation for online videos](https://arxiv.org/abs/1601.06748)
- [dash.js `BolaRule`](https://github.com/Dash-Industry-Forum/dash.js/blob/development/src/streaming/rules/abr/BolaRule.js)
- [ExoPlayer `DefaultBandwidthMeter`](https://developer.android.com/reference/androidx/media3/exoplayer/upstream/DefaultBandwidthMeter)
- [W3C Resource Timing](https://www.w3.org/TR/resource-timing/)
