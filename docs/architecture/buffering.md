# Buffer goals and sample accounting

[ADR-0034](../adr/0034-buffer-model-and-memory-budgets.md) sets time goals and byte limits for the loader and
sample queue. `BufferManager` is the scheduler boundary in `umbra::pipeline`: every `NeedsData` grant is checked
against the forward goal and the per-media-type byte estimate before Umbra asks a source for samples. The port's
grant remains the maximum write size.

## Configuration

The `buffer.*` schema is in [`settings/schema/buffer.toml`](../../settings/schema/buffer.toml). Its live values map
to the same-named `BufferManager::Config` fields. `SetBufferConfig` applies a validated replacement immediately;
the next `NeedsData` decision observes it. A port pressure notification is posted to the control sequence and
reduces the active byte caps and forward goal while the signal is active. Moderate pressure uses three quarters
of each value and critical pressure uses one half, with a one-second minimum forward goal. These pressure
reductions are provisional until they are measured on constrained devices.

The initial defaults are 30 seconds forward, 10 seconds behind, a one-second start threshold and a four-second
rebuffer threshold. The provisional desktop caps are 128 MiB video and 16 MiB audio. They are configuration
starting points; constrained ports can supply lower config values.

## Accounting and eviction

The ledger records each accepted sample's media interval and owned byte length by track, then totals audio and
video independently. It estimates the next grant's bytes from the highest observed per-track byte rate. A grant is
held when its projected bytes exceed the cap, except while the buffered forward range is below the rebuffer
threshold; the port still limits the resulting write to its grant. Samples behind the configured back goal are
evicted first, retaining the last keyframe at or before the cutoff. If that does not reach the active cap, the
manager removes the furthest samples beyond the rebuffer threshold. Samples at or after the playhead within that
threshold are protected.

The current Penumbra sample API has no callback reporting sample release or a method to evict samples already
written to a port. The ledger therefore tracks its scheduling estimate, but cannot prove allocator residency or
free samples already held inside a port. An actual port quota response and HLS/DASH segment-level admission need
the segment scheduler and quota integration work described by ADR-0034.

## Held grants

A port grants one write per stream and asks again only after that write, so a `NeedsData` that the forward goal or
byte cap holds back must not be dropped: the port would never ask again and the stream would stall at the goal.
`PlaybackStateMachine` keeps the held grant on the track (`deferred_grant`) and checks it every
`kRefillIntervalMs` (100 ms) while playback is not paused, ended or failed. The first check that passes the
forward goal and byte cap issues the source request, with the original maximum, on the same ticket. A paused
player does not poll; `Play` arms the check again. A seek, a flush, a port recreation and a new load discard held
grants, because the port issues new ones for the new generation.

This also covers the end of the stream. A clip whose length equals the forward goal has its final request, the one
that returns end of stream, held at position zero, and releases it once the playhead moves.

## Sample store

[ADR-0049](../adr/0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) gives the
forward and back buffers a single owner, `umbra::pipeline::SampleStore`, described in
[presentation flow](presentation-flow.md#sample-store-and-ready-state). The store holds the samples themselves, so
its byte totals are real and its buffered end does not depend on what a port has accepted. Fetching follows the
goals above and port grants only drain the store. `EvictBefore` implements the back goal with the keyframe rule of
this page and never removes unread samples, so memory pressure evicts the back buffer and stops fetching; it does
not remove media ahead of the playhead. The store is on main with its tests. The state machine still forwards
grants to the source, holds the ones the goals refuse as described above and keeps the ledger until it adopts the
store. A recorded grant and the fill loop then replace the refill check.

## State and events

The start threshold controls the initial transition to `HAVE_FUTURE_DATA`; the rebuffer threshold controls the
same transition after playback has begun. Existing `readyState` transitions continue to derive `waiting`,
`canplay` and `canplaythrough` in one place in `PlaybackStateMachine`. The configured forward goal caps further
source requests independently of the port's needs-data grants.

## Tests

`BufferManagerTest` covers accounting, the forward goal, byte caps, the rebuffer exception, pressure reductions,
back-buffer eviction and live config changes. `MachineTest` covers held grants: one track, every track, the end of
the stream at the goal, no polling while paused, and a seek discarding them. Pipeline tests use the fake port and fake source, with no wall-clock
delays.
