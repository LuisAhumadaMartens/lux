# Bandwidth estimation

[ADR-0033](../adr/0033-abr-algorithm-and-bandwidth-estimation.md) fixes the network estimate as dual fast and slow
EWMAs with a separate TTFB estimate. The internal interface is in `umbra/abr/`; it has no dependency on a concrete
HTTP implementation.

`BandwidthEstimatorConfig` uses the same field names and units as the `abr.*` settings. The defaults are 1 Mbps for
the initial estimate, 2 seconds for the fast half-life, 5 seconds for the slow half-life and 16 KiB for the minimum
sample size. These numeric defaults were not selected by ADR-0033, so #122 should tune them against the simulation
traces.

[ADR-0056](../adr/0056-measure-the-link-calibrate-the-policy-and-let-one-window-own-forward-depth.md) changes
what a sample is: `LinkMeter` measures the bytes that every transfer of a source carried while at least one was
active, so overlapping requests no longer each report a share of the link. [ABR decisions](abr-decisions.md) has
the model and the status of that change; until the fetcher feeds the meter, the text below describes `main`.

The estimator accepts either a whole-request sample or a sample whose active transfer duration was measured
separately. The adaptive source currently supplies whole-request samples for video media requests, including
encoder-paced requests. Such a sample can underestimate available capacity because its transfer time includes
waiting for the encoder. On web `fetch`, ADR-0033 specifies whole-request timing because chunk timing is coarse.
TTFB is supplied separately in both cases. Samples below the configured size, samples with invalid timing and
requests identified as cache hits are ignored. The adaptive source sets the minimum size from
`abr.bandwidth.min_sample_bytes`, the value that the link meter uses.

`MeasureActiveTransfer` provides a building block for encoder-paced requests. Given a caller-supplied maximum
inter-arrival gap and minimum burst size, it groups adjacent chunks into bursts. It excludes the first chunk of
each burst because its transfer duration is unknown, and combines only qualifying bursts. Invalid, non-increasing
timestamps and arithmetic overflow reject the measurement. A request with insufficient evidence produces no
measurement; it must not be treated as an ordinary request merely because burst measurement failed. Timestamp
gaps alone cannot distinguish encoder pauses from network stalls, and callbacks may combine bytes; this heuristic
needs calibration before it can reliably estimate capacity.

The helper is not wired into playback. Low-latency request classification, policy and threshold selection,
coarse-timing behaviour, settings and real transport validation remain work for #220. The synthetic ABR test
demonstrates a capacity increase with multiple callbacks per burst; it is not an LL-HLS or LL-DASH playback test.

Before a qualifying sample, `GetEstimate` returns the configured initial estimate and zero samples. After each
accepted sample it reports the lower of the fast and slow estimates, TTFB and the accepted sample count. Each
accepted result is also sent to `umbra::observability` as `BandwidthEstimateMetric` for QoE statistics.

## Ownership and configuration

Each `umbra::player::Player` owns one estimator for its lifetime. `SourceRouter` hands it to every
`AdaptiveSource` of that player through `AdaptiveSourceConfig::bandwidth_estimator`, so a second load starts from
what the first measured and a new player starts from the setting. A source built without an estimator, as in unit
tests, creates its own. No estimator is process-global.

The configuration of a load comes from its settings snapshot: `abr.default_bandwidth_bps`,
`abr.estimator.fast_half_life_ms`, `abr.estimator.slow_half_life_ms` and `abr.bandwidth.min_sample_bytes`.
`ReadBandwidthEstimatorConfig` reads them. `BandwidthEstimator::Reconfigure` applies the half-lives and the minimum
sample size of a new load and keeps the estimate and its sample count. The default bandwidth is the estimate until
the first sample, so a change reaches a player that has not measured anything yet. `ReadAbrPolicyConfig` reads
`abr.switch_buffer_ms` for the policy of each source.

## Startup

When `abr.enabled` is true and the active switching set has two or more automatic candidates, `AdaptiveSource`
asks the policy for a startup decision before the first video request. The decision runs with no current
rendition, so the ADR-0033 rule applies: the highest rendition at or below 0.70 of the estimate, or the lowest
rendition when none fits. The user and data-saver filters and the capability results apply. Manifest order only
breaks ties. With the default 1 Mbit/s, a ladder listed highest first starts on the highest rung at or below
700 kbit/s; with `abr.default_bandwidth_bps` at 10 Mbit/s it starts at or below 7 Mbit/s.

The output caps of ADR-0054 come from the port through a seek ticket, which exists only after the first request.
The startup decision therefore does not apply them; the first automatic decision after a delivered segment does.

Tests use synthetic durations and do not wait on a clock. `ctest --preset debug -R umbra_abr_unittests` runs the
estimator suite.

## Rendition policy

The internal `AbrPolicy` consumes a snapshot of bandwidth, buffer, current selection and candidate renditions. It
passes candidate descriptors, capability results and filter inputs to `FilterRenditions`, then gives only the
eligible candidates to its selection rules. The filter applies decoder, viewport, user, data-saver, CMSD and
decode-late caps and returns their exclusion reasons. The resulting `AbrDecision` includes those reasons alongside
the selected rendition and ABR reason. The selection rules keep frame rate fixed unless a caller explicitly
forces a change. Below the low-buffer threshold it uses a conservative throughput
budget: the highest rendition at or below 0.85 of the estimate. At or above the threshold the proposal is the higher
of that throughput choice and the choice of a calibrated BOLA rule, with HLS `SCORE` resolving equal choices, so a
healthy buffer never pulls quality below what the link carries.

BOLA is calibrated as in the BOLA paper and dash.js. The utility of rendition `i` is `uᵢ = ln(rᵢ / r₀) + 1`, with
`r₀` the lowest bit rate. With `B_min` the low-buffer threshold and `B_target` the target buffer,
`γp = (u_max − 1) / (B_target / B_min − 1)` and `V = B_min / γp`. The score at buffer level `Q` is
`(V·(uᵢ + γp) − Q) / rᵢ`, and the highest score wins. The rule chooses the lowest rendition at `B_min` and the
highest at `B_target`, and its choice never falls as the buffer grows. When the target is not above the low-buffer
threshold the rule has no slope to calibrate, so it chooses the highest rendition once the buffer reaches the target.

An unknown buffer level (a negative `buffer_ms`) uses the throughput rule alone and skips both the emergency rule
and the up-switch gate. A known level of zero is not unknown: it still blocks up-switches.

A switch cooldown and a minimum buffer for up-switches limit oscillation. The `abr.switch_buffer_ms` setting gates
only switches to a higher rendition; it does not choose between throughput and buffer-based selection and does not
gate down-switches. That split is controlled by the policy's low-buffer threshold. The default up-switch threshold
is 8000 ms. If the current segment is projected to outlast the buffer and a lower rendition is projected to finish
sooner, the decision requests abandonment.

`abr.max_height` and `abr.max_bitrate_bps` have `next_load` apply semantics. The caller takes a settings snapshot
when a load starts and supplies its values to each decision for that load. `abr.cap_to_viewport` is live; the
caller supplies its current value and viewport height for each decision, so resizing can change the eligible set
without refreshing the other caps.

`AbrPolicyConfig` and `BandwidthEstimatorConfig` are still built with their defaults: no `abr.*` setting reaches
them yet. ADR-0056 builds both from the settings snapshot of the load. The decision returns a stable reason
string for switch diagnostics and the filter exclusions for diagnostics or source errors. The policy has no
platform or manifest dependency; the caller supplies candidates and capability results from the active presentation
combination.
