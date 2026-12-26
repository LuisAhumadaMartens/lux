# Seek generations

A generation is everything that happens under one `SeekTicket`. `PlaybackStateMachine` starts one on `Load`, on
every seek, and when it recreates the port. Whatever belonged to the previous ticket is discarded where it lies: in
a source's queue, in a posted task, in the `SampleStore`, in the port. This page states what each layer may rely on
across that boundary. The decision is
[ADR-0055](../adr/0055-make-each-seek-generation-self-describing.md);
[ADR-0058](../adr/0058-seek-the-element-before-clearing-buffers-that-do-not-hold-the-destination.md) sets the order
of a reset in the MSE driver, and
[ADR-0081](../adr/0081-empty-the-buffers-of-a-seek-ahead-only-after-the-element-announces-the-seek.md) says when a
reset that moved the playhead first may start its removals.

The rule behind every section: **nothing a generation needs may be carried only by something an earlier generation
could have discarded.**

## Who discards what

| Place | What is discarded on a new ticket |
|-------|-----------------------------------|
| `AdaptiveSource` | Samples that arrive while the seek is pending, queued samples, samples that overlap the previous segment |
| `ProgressiveSource` | Queued samples |
| `PlaybackStateMachine` | Deliveries and end-of-stream notices with an older ticket |
| `SampleStore` | Every stored sample (`Clear`), unless the seek stays inside stored media and rewinds |
| Port | Queued and decoded media; an MSE port removes every buffered range |

## Configuration: stated on every sample

Between a source and the sink, `EncodedSample::config_change` is the configuration in effect for that sample.

| Invariant | Held by |
|-----------|---------|
| Every sample delivered after the source knows the stream's configuration states it | `AdaptiveSource`, `ProgressiveSource` |
| Consecutive samples of one rendition state the same pointer | The sources |
| What the demuxer announced is recorded before the source decides to keep or drop the sample | The sources |
| A sample is stored with the configuration it states, or with the last one stated for its track | `SampleStore::Append` |
| The port is told a configuration on the first sample that needs another one, and only then | `SampleStore::Read` |

The last row means that `config_change` is a level on the source side of the store and an edge on the port side.
The port contract is unchanged: a port still sees a configuration exactly where it has to reconfigure.

`AdaptiveSource` keeps three values for each stream type:

- the announcement its demuxer made most recently for the track, recorded even when the sample is dropped;
- the announcement it applied last, so that one announcement is evaluated once;
- the configuration in effect, which is what every sample states.

An announcement equal to the configuration in effect, or continuous with it across a period boundary, leaves the
configuration in effect as it is. Otherwise it replaces it, starting with the first sample that survives.

A source test reads a change as "this sample states another configuration than the one before it". It must not
read `config_change != nullptr` as a change.

A sample that reaches the store before any statement takes the opening description's configuration. `SampleStore::Clear`
forgets the configuration last stated, so the first sample of the next generation has to state one.
`SampleStore::Append` rejects a batch whose first sample states none while none is known for the track, and stores
nothing from it. `PlaybackStateMachine::OnSourceSamples` turns that rejection into a fatal `kPlayerInternal` error
whose context names the track, and the port receives no sample from the delivery. A replacement already needed a
statement before it joined (`SampleStore::AppendReplacement`).

## Timeline: given to the port

Contract version 18 adds `penumbra::Timeline` (a duration and an optional seekable range),
`PlayerConfig::timeline` and `Player::SetTimeline`. The state machine owns the value and forwards every change of
the duration or of the seekable range.

| Invariant | Held by |
|-----------|---------|
| A port is created with the current timeline and told every change | `PlaybackStateMachine` |
| The media source has a duration, or a live seekable range, before the first append | MSE player and driver |
| A position inside the timeline is seekable in the element whether or not it is buffered | Follows from the row above |

A port that decodes itself ignores the timeline.

## Snapshots: only from the element's generation

The MSE driver reports the element's state in snapshots stamped with an epoch, which is the ticket.

| Invariant | Held by |
|-----------|---------|
| A reset drains every queue before it judges the destination | Driver |
| A reset moves the playhead before it empties the buffers only when the destination is seekable and no track has buffered media within half a second of it | Driver |
| A reset that moved the playhead first empties no buffer until the element dispatches `seeking` | Driver |
| A seek ahead that ends with no `seeking` event counts as not taken once an element event or the snapshot timer finds the element no longer seeking: the reset empties the buffers and assigns the position again | Driver |
| A reset that is replaced or closed while it waits for `seeking` empties nothing | Driver |
| Otherwise a reset empties every buffer before it moves the playhead | Driver |
| A reset assigns the position once, and a second time after the removals only when the element did not start seeking | Driver |
| The driver adopts the new epoch for snapshots after it assigned the position and emptied every buffer | Driver |
| Until a snapshot shows the generation's position, or one the player moved the element to, a snapshot updates frame counters only | MSE player |
| `kReady` needs a snapshot of this generation that is not seeking and holds the current frame, and a settled append on every open track | MSE player |

The start-of-timeline move remains for streams whose first timestamp is not zero.

The two orders exist because engines disagree about the held case. An element that seeks to a position old media
still covers can complete the seek on that media, so the buffers are emptied first. WebKit's GStreamer ports keep
the pipeline's running time when a removal is followed at once by a seek, so the element seeks first wherever
nothing can complete the seek early. An assignment of `currentTime` only queues the seek inside the element, and
a removal issued in the same turn can reach the pipeline before it, which is the same faulty sequence. The reset
therefore waits for `seeking`, which every engine queues once the seek has begun and before it waits for media. On
those ports a seek to a held destination still reports a position that is ahead by the time played since the
previous seek. The browser tests check the completion position on Linux WebKit only for destinations that were free
when the seek was issued, and for those they also check the time the element itself reports at `seeked`.

## Recovery: refilled by progress

| Invariant | Held by |
|-----------|---------|
| A recreation counts against `Config::max_recreate_attempts` (2) | `PlaybackStateMachine` |
| The count returns to zero when the playhead is `Config::recreate_progress_ms` (1000) or more away from the position of the last recreation, and on `Load` | `PlaybackStateMachine` |
| `kPresenting` does not refill the count | `PlaybackStateMachine` |
| A spent budget ends in one `error` with the code of the port error's category | `PlaybackStateMachine` |

The distance is measured in either direction, so a viewer who seeks away from a damaged region starts with a full
budget at the new position.

## State of the implementation

| Part | State |
|------|-------|
| Configuration stated on every sample (`AdaptiveSource`, `ProgressiveSource`) | Implemented with ADR-0055 |
| A delivery that states no configuration is an error (`SampleStore`, `PlaybackStateMachine`) | Implemented with #1033 |
| Recreate budget refilled by progress | Implemented with ADR-0055 |
| Contract version 18 and the state machine side of the timeline (`PlaybackStateMachine`, `FakePlayer`, conformance case) | Implemented with #1030 |
| MSE port timeline and seek snapshot admission | Implemented with #1031 |
| Seek ahead of the removals for a free destination (MSE driver) | Implemented with ADR-0058 |
| Removals of a seek ahead wait for `seeking` (MSE driver) | Implemented with ADR-0081 |
| Browser tests for seeks into unbuffered media, bursts of seeks, and seeks during a switch | Chromium and WebKit in the WebAssembly job |

## Tests

- The Chromium and WebKit MSE tests use a local two-rendition DASH fixture with numbered frames. They check the
  completion position captured in the Lux `seeked` event. Playback can advance before JavaScript receives the event.
  The tests also match the element's seek target to the request and use rule C3 to check the first presented frame
  after forward, backward, paused, burst, and near-end seeks. For each destination whose position they check, the
  element's own time at `seeked` must be within two frames of the target, which fails whenever WebKit's GStreamer
  clock runs ahead. A wait for playback after a seek counts only frames painted after `seeked`. On Linux WebKit
  the evidence check allows one frame of the old position after `seeked`
  ([playback evidence](playback-evidence.md), `allow.old_frames_after_seeked`).
- The seek matrix records whether old media held each destination. Forward and backward seeks must be free, and
  the near-end seek must be held, so both reset orders run in both browsers.
- `media_source_driver.test.mjs` holds the order for a free destination, a destination held by one track, the
  half-second margin, an append that lands media while it drains, a reset replaced while it drains, a reset replaced
  after it sought ahead, an element that does not start seeking and a destination outside the seekable range. For a
  seek ahead it also holds that the removals wait for `seeking` through other element events, that a reset replaced
  or closed during the wait removes nothing, and that a seek which ends unannounced is found by the next element
  event or timer tick and assigned again after the removals. A seek that the element announced, ended early and
  played on from is not assigned again.
- The switch test seeks into unbuffered media after the engine accepts the lower rendition while the last presented
  frame still carries the higher rendition's stamp. The suite also checks playback after the end and the terminal
  error at a damaged keyframe.
- `AdaptiveSourceTest.SamplesAfterASeekStateAnUnchangedConfiguration` and
  `SamplesAfterASeekStateTheConfigurationSoughtTo`: every sample after each of three seeks across two periods states
  the configuration of the period sought to.
- `AdaptiveSourceTest.MixedCodecPeriodsPlayOnOneContinuousTimeline`: all 600 samples of three periods state their
  period's codec, and the statement changes at the two boundaries only.
- `ProgressiveSourceTest`: every sample of the MP4, WebM, MPEG-TS, FLV, and MP3 fixtures states a configuration.
  `ProgressiveSeekResolutionTest.EverySampleAfterASeekStatesTheConfigurationInEffect`,
  `TransportStreamSeekProbesBeforeDeliveringVideo` and
  `TransportStreamScanTest.ASeekAfterAScanStillDeliversFromTheKeyFrame`: every sample after a seek states the
  configuration of its own track, though the demuxer announced it only before the seek.
- `SampleStoreSpliceTest.AStatementOnEverySampleIsAnnouncedOnce`,
  `ALostSampleCannotMislabelTheOnesThatFollow` and `ARepeatedStatementWithAnEqualValueChangesNothing`: the store
  turns statements into one announcement per change, also when the first sample of a rendition never arrived.
- `MachineTest.PresentingAloneDoesNotRefillTheRecreationBudget`, `AFaultThatRecursAtOnePositionEndsInOneError`,
  `ProgressRefillsTheRecreationBudget`, `AFaultElsewhereAfterASeekBackHasAFreshBudget` and
  `ProgressShortOfTheConfiguredDistanceDoesNotRefill`.
- `SampleStoreTest.ClearForgetsTheConfigurationLastStated` and `ABatchWhoseFirstSampleStatesNothingIsRejectedWhole`, and
  `MachineTest.ASourceThatStatesNoConfigurationAfterASeekFailsOnce`: the first delivery after a seek that states no
  configuration is one error and writes nothing to the port.
