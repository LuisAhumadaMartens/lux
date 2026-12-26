# Porting guide

A Penumbra port implements the [interface v1 contract](port-contract.md) for one platform. This page explains how a
port proves it with the **port conformance kit** (#71), the executable definition of "done" for a port under
[ADR-0021](../adr/0021-testing-strategy.md). The kit is the Lux counterpart of Cobalt's NPLB: one set of
parameterised GoogleTest suites that every port, desktop now and web, Android and Apple later, instantiates with
its own factory.

## Kit placement

The kit lives in `test/penumbra_conformance/` and is **test-only**. It is not installed and is not part of the
exported CMake package, for these reasons:

- It needs GoogleTest, Abseil and the non-installed `internal_include/` Penumbra headers. Installed public headers
  stay exactly C++20 with no Abseil ([ADR-0013](../adr/0013-cpp-language-standard.md), [ADR-0018](../adr/0018-error-model-and-recovery.md));
  installing the kit would break that boundary.
- Ports are in-tree and rebuild together with the core under one toolchain (see
  [Placement and versioning](port-contract.md#placement-and-versioning)), so every port's test binary can link the
  kit from the source tree.
- It follows the C++20-only feature policy in [C++ feature policy](../cpp-features.md).

| CMake target | Contents |
|--------------|----------|
| `penumbra::conformance_support` | Static library with `ControlRunnerAdapter`, which wraps Umbra's `SequencedTaskRunner` as the contract's `ControlTaskRunner`. Safe to link into any test. |
| `penumbra::conformance_kit` | Object library with the parameterised suites, the fixture and the report listener. |
| `penumbra::conformance_main` | Object library with `main`, which installs the report listener. |

The kit and main targets are object libraries on purpose: a static library would let the linker drop suites that
nothing references, and an unreferenced suite would silently not run.

## Running the kit against a port

A port provides one `PortHarness` and one `PortCase`, then instantiates the suites.

1. Subclass `penumbra::conformance::PortHarness`. It owns the port under test and returns it from `UnderTest()`. The
   constructor-side factory receives the `ControlTaskRunner` that the kit drives with Umbra's virtual clock
   (`TestTaskEnvironment`); the port must run its control sequence on it. All other virtual methods are optional
   hooks that default to `kUnimplemented`:

   | Hook | What it must do | Capability |
   |------|-----------------|------------|
   | `AdaptPlayerConfig` | Change the player configuration that a suite is about to pass to `CreatePlayer`, for example to give the kit's synthetic streams the codec configuration and output mode that the port needs. Defaults to leaving it unchanged. | none |
   | `RequestData` | Make the player emit `NeedsData{track, max_samples}` for the current ticket, and return the `OnEvent` delivery status. A port that issues grants itself leaves it unimplemented. | `kDataRequestHook` |
   | `RequestDecoderData` | The same for a granular `Decoder`. | `kDataRequestHook` |
   | `LoadDecoderVideoFixture` | Return a video configuration, encoded samples, expected presentation times and dimensions for CPU-readable I420 output. Optionally supply reference frame digests and a digest function. | `kDecoderVideoFixture` |
   | `LoadDecoderAudioFixture` | Return an audio configuration, encoded samples, expected buffer timestamps, frame counts, and format. Optionally supply reference PCM digests and a digest function. | `kDecoderAudioFixture` |
   | `InjectError` | Make the player report the given `PortError` through its callbacks. | `kErrorInjection` |
   | `AdvancePlayback` | Let the given amount of playback time pass for the player (a test-only clock step). The clock cases start playback at rate 1 and use a video-only player, because an audio master holds the media clock while its sink has nothing to play. The presentation suite calls it only when the fixture says the clock is steppable. | `kClockAdvance` |
   | `DriveVsync` | Make a started `VideoSink` call `TakeDueFrame` once, as its vsync thread would, and return the frame. | `kVsyncDrive` |
   | `DriveVideoOutput` | Make the video sink that the port created for the player take the frame that is due at the given media time, as its vsync thread would, and either present it or, for `FrameFate::kRefuse`, have the presenter refuse it. Return the presentation time of the frame that was taken, or nothing when no frame was due. For the evidence suite, the fixture's video preroll must decode at least two frames with the clock held. | `kVideoOutputDrive` |
   | `DriveAudioRender` | Make a started `AudioSink` fill one buffer from its source, as its audio thread would. | `kAudioRenderDrive` |
   | `ServeHttp` | Make an `HttpFixture` (a status and body chunks, or an unreachable peer) available to the port's transport and return the URL that requests it. A fake scripts its transport; a real port serves the fixture from a loopback server that the harness owns. | `kHttpFixture` |
   | `StepTransport` | Deliver at most the given number of pending transport callbacks and return how many were delivered. Only for a transport that delivers nothing on its own. | `kTransportStep` |
   | `LoadFallbackClip` | Return the bytes and name hint of a small clip that the port's fallback demuxer plays, with at least one audio or video stream and a few samples in each. | `kFallbackDemuxer` |
   | `LoadByteStreamFixture` | Make a nonempty, sized byte stream available through a registered provider and return its URL, exact contents and seekability. | `kByteStreamFixture` |
   | `LoadByteStreamRangeFixture` | Make a seekable, sized byte stream of at least four bytes available through a registered provider and return its URL, exact contents, and seekability. | `kByteStreamRangeFixture` |
   | `LoadByteStreamHttpRangeFixture` | Make the same range fixture available through an HTTP provider. | `kByteStreamHttpRangeFixture` |
   | `LoadByteStreamErrorFixture` | Provide a URL through a registered byte stream provider that reports `kNotFound` asynchronously. | `kByteStreamErrorFixture` |
   | `StepByteStream` | Deliver at most the given number of pending byte stream callbacks. Only for a provider that delivers nothing on its own. | `kByteStreamStep` |
   | `LoadElementaryStreamFixture` | Make an elementary stream available through a registered provider and return its URL, stream configurations, and expected samples in delivery order. Include at least two samples for the cancellation test. | `kElementaryStreamFixture` |
   | `LoadElementaryStreamErrorFixture` | Provide a URL through a registered elementary stream provider that reports `kNotFound` asynchronously without samples. | `kElementaryStreamErrorFixture` |
   | `StepElementaryStream` | Deliver at most the given number of pending elementary stream callbacks and return how many were delivered. Only for a provider that delivers nothing on its own. | `kElementaryStreamStep` |
   | `LoadPresentationFixture` | Return a `PresentationFixture`: one video and one audio `StreamConfig` with distinct track identifiers, their encoded samples in decode order, how many leading samples of each stream preroll it (at least 200 ms of audio, at least one displayed frame), the end of the last output of each stream, the indices of the video samples that are access points (`video_access_points`; only index 0 when empty), and whether `AdvancePlayback` steps the port's presentation clock. A port that decodes real media returns a short clip whose two streams end at about the same time, and uses one decoder thread so that the first frame needs no more input than the preroll count. | `kPresentationFixture` |
   | `LoadUrlPlayerFixture` | Return a `UrlPlayerFixture`: a URL that the port's URL player plays, a URL that cannot be loaded (or an empty string, which skips that case), the duration of the stream when it is finite, and how far the reported clock may lie from a requested position. | `kUrlPlayerFixture` |
   | `AdvanceUrlPlayback` | Let the URL player run for the given time: step a modelled player, or wait for a platform player. | `kUrlPlayerFixture` |
   | `InjectUrlError` | Make the URL player report the given `PortError` under its current ticket. | `kUrlPlayerFixture` with `kErrorInjection` |

   Four more capabilities are declarations without a hook. `kAsyncGrants` says that the port issues its own
   `NeedsData` grants from decoder worker threads, so the kit waits (up to 30 seconds, by yielding rather than
   sleeping) for a grant, creates players with `allow_preroll` set, and sends the synthetic payloads to the port's
   real decoders. It needs no `RequestData` hook; a port may claim it instead of `kDataRequestHook`. `kCoarseHttpTiming` says that the transport reports
   `coarse_timing` in its metrics, as a `fetch` transport does; a port that does not claim it must report exact
   chunk arrival times. `kFallbackDemuxer` also says that the port fills the optional fallback-demuxer slot; a port
   that does not claim it must answer `kUnimplemented` from both calls of the slot.
   `kEvidence` says that the port records what it presents: it takes the recorder of `PlayerConfig::evidence` and
   follows every [recording rule](playback-evidence.md#recording-rules). A port that does not claim it is checked
   to write nothing to a recorder it was given.

2. Describe the port with a `PortCase`: a `name` (letters, digits and underscores; it becomes the GoogleTest
   parameter name and the port name in the report), the `factory`, the set of `Capability` values the port
   claims, and `capability_query_budget`, the maximum mean repeated-query time for the fastest measured batch
   (1 ms unless the port sets another value).
3. Write a test binary that links `penumbra::conformance_kit`, `penumbra::conformance_main` and the port, and
   instantiate every suite with one macro:

   ```cpp
   #include "penumbra_conformance/conformance.h"

   namespace {
   const std::vector<penumbra::conformance::PortCase>& Cases();
   }

   LUX_INSTANTIATE_PORT_CONFORMANCE(Conformance, Cases());
   ```

   The macro instantiates every suite. GoogleTest fails a binary that defines a parameterised suite and never
   instantiates it, so a port cannot skip a suite by leaving it out.
4. Register the binary with `gtest_discover_tests` and run it in CI on every platform leg where the port builds
   ([ADR-0021](../adr/0021-testing-strategy.md) requires target-executable kit runs against fake and actual ports).
   `test/penumbra_interface/` is the worked example: `fake_harness.*` is the harness, and
   `fake_port_conformance_test.cc` the instantiation. `test/penumbra_desktop/desktop_conformance_test.cc` is the
   example for a real port: it serves the HTTP fixtures from an in-process loopback server, loads the fallback
   clip from `test/fixtures/fallback_demux/`, and demuxes a video fixture from `test/fixtures/decode/`.

Player and component tests run on a deterministic in-process control sequence with a fake clock. Capability
performance uses a monotonic wall clock. The transport and fallback-demuxer suites call the port from the test thread and
record the callbacks that the port makes on its own threads. Against a stepped transport they are fully
deterministic. Against a real port they wait on a condition variable for the next callback, with a 60 second
deadline that only a failing port reaches, and use nothing beyond the loopback interface.
The synthetic player streams match the shape of the `frame-numbered-h264-mp4` and `tone-1khz-2khz-aac-m4a` clips of the
[conformance manifest](../../test/conformance/README.md) (640x360 H.264 and 48 kHz stereo AAC); the payload bytes
are synthetic because the kit exercises the port contract, not codecs.

## Capability gates and skips

The presentation, truncation and evidence suites need `kPresentationFixture` and a grant source (the evidence suite also needs `kEvidence`, and still runs one case for a port that lacks it); the truncation suite also needs a port that declares a truncation guard, and the modelled fake port declares one of 100 ms through `FakePort::SetTruncationGuard`. A port with real threads leaves the fixture's `steppable_clock` unset. The kit then waits for events: each wait moves the fake time of the control sequence forward by the wall time that passed, so that the port's delayed control tasks (its output poll) run, and nothing sleeps. A port that sets `steppable_clock` is driven through `AdvancePlayback` in steps of 10 ms. The fake port claims `kClockAdvance` in its scripted mode and `kPresentationFixture` in its modelled mode, never both, because a model that derives its states from data has no free-running clock.

A test that needs a hook or an optional path begins with `LUX_PORT_REQUIRE(capability)`. A test that only needs a
grant to exist begins with `LUX_PORT_REQUIRE_GRANTS()`, which passes for a port that claims `kDataRequestHook` or
`kAsyncGrants`. Such a test never asserts that a grant is absent outside one control-sequence task, because a port
that grants on its own may already have issued it. It checks the rule inside a single task, in which no event is
processed, instead. Tests that must observe the absence of a grant, count the grants issued, or inject a failing receiver
(a write before any grant, `DeliveryFailureIsObservable`) still need `kDataRequestHook`.
`GrantNamesAKnownTrackWithAPositiveMaximum`, `EventsQueuedBeforeASeekAreNeverDelivered`,
`EventsAreDeliveredInsideACallbackScope` and `NoEventIsDeliveredAfterStop` also run for a port with `kAsyncGrants`.
They then wait for the grants the port issues itself, accept more than the minimum number of events, and compare
each event count against a snapshot taken at the seek or the stop. When the port does not
claim the capability, the test reports **skipped** (GoogleTest `GTEST_SKIP`, shown as `[  SKIPPED ]` and mapped to
a skipped CTest result), never passed. Claim a capability only when the hook works: an overclaim fails tests, an
underclaim shows up as skips in the report. Tests that make no assumption about hooks run for every port.

Some tests also skip on a property of the port: the instance-limit test skips when `max_players` is too large to
exhaust, the supported-streams test skips when the port does not decode the synthetic clip codecs, and the test for a
port without the fallback-demuxer slot skips on a port that claims `kFallbackDemuxer`.

The fake port has two modes. In the scripted mode, which the state-machine tests use, a test emits every event itself
and the clock runs freely when `Advance` is called. In the modelled mode, selected through the `fake_modelled` port
case, `FakePlayer` derives `kReady`, `kPresenting`, `kStarved` and `kEndOfStream` from the samples written, the rate and
`Advance`, with the preroll of 200 ms of audio or one displayed frame and the watermark of one second that
[presentation flow](presentation-flow.md) gives. The model is independent of `PresentationController` on purpose: the
suite then checks the contract and not the reference player.

## Suites

| Suite | Covers |
|-------|--------|
| `LifecycleConformance` | Limits and API version, create and destroy, terminal idempotent `Stop`, destruction with pending work, creation failure at the instance limit without retained callbacks, invalid configuration, unsupported codec. |
| `FlowControlConformance` | Grants name a known track with a positive maximum, one write per grant, invalid writes (including a batch larger than the grant) keep the grant, per-track and aggregate end of stream, fragment input. |
| `SeekTicketConformance` | Strictly increasing tickets for Seek and Flush, a failed Seek leaving the generation unchanged, clock reset on Seek and preserved on Flush, counters reset, stale and future tickets, grants and end of stream reset, late events filtered. |
| `ClockConformance` | Media time never decreases while playing, a paused player holds its position, Seek and Flush after playback. The snapshot's audio output latency is the unknown sentinel or a finite, non-negative duration when the player is new, playing, held, sought and flushed. |
| `CallbackThreadingConformance` | Delivery inside a `CallbackScope`, no events after `Stop`, control-sequence delivery through `CallbackDispatcher`, observable delivery failure. |
| `ErrorReportingConformance` | `PortError` keeps status, category and recovery hint; Status payloads survive; OK is never reported as an error; errors carry the current ticket. |
| `CapabilityConformance` | Unsupported is `false` and not an error, repeated queries agree, queries allocate no player, a repeated query answers within the port's budget, `CanChangeType` is stable, false across stream types and consistent with `config_change` writes. A port that offers a [subtitle character converter](port-contract.md#subtitle-character-conversion) decodes Shift_JIS and GB18030 and rejects malformed input. |
| `OutputConformance` | Bounds only on punch-out video, current frame only on texture video, playback rate and volume validation, initial counters, [output conditions](port-contract.md#output-conditions) that are well formed and start without an overload, also after a Flush, and no [frame sampling](port-contract.md#frame-sampling) on texture video from the write of a sample that Umbra decrypted, also after a Flush. |
| `ComponentConformance` | Video and audio sink lifecycle, vsync pulls only due frames and stops at the barrier, short audio reads fill with silence, output latency, decoder grants, flush tickets, and output lifetime after destruction. Fixture-backed video and audio decodes check grants, end of stream, output timestamps, format and storage; where supplied, reference digests check decoded data after decoder destruction. Restart cases write the first half of a fixture, flush with a new ticket, then decode the whole fixture again and require exactly the fixture's output, so a decoder that keeps input, reorder state or output across a flush fails. Output carrying the old ticket is discarded as stale, as the receiver would. |
| `TransportConformance` | One shared transport, invalid requests rejected without a callback, the head before the body and exactly one completion, an HTTP error status as a response, a transport failure as exactly one error, concurrent requests, arrival times that never decrease and metrics ordered from request start to completion, the declared timing precision, idempotent `Cancel`, handle destruction as cancellation, `Pause` and `Resume` without loss or duplication and `kFailedPrecondition` once the request ended, and `Stop` as the barrier after which no callback begins and `Start` is rejected. |
| `StreamProviderConformance` | The byte and elementary stream provider catalogue registers with Umbra's scheme registry. Schemes must be valid and unique across providers; an empty catalogue is permitted. Byte stream fixtures are opened through registered providers and checked for callback order, metadata, exact bytes, monotonic arrival times, and a terminal missing-resource error. Elementary fixtures check stream metadata, ordered samples, monotonic arrival times, and a terminal error. Stepped providers also exercise cancellation, pausing, and resuming with pending callbacks. |
| `PresentationConformance` | The presentation states of [port contract](port-contract.md#presentation-states) with a fixture of one video and one audio stream: `kReady` arrives once after preroll at a rate of zero and holds the clock (and not before the audio stream is prerolled); `kPresenting` never precedes `kReady`, also when the rate was set first; `kStarved` arrives when the master runs out and holds the clock; `kReady` precedes `kPresenting` after starvation; a video stream without data never starves playback while audio plays; the track-less `kEndOfStream` arrives only after the clock reached the end of the last output, follows both track events and is last; after `Seek` the new generation reports nothing until a presentable output and prerolls again; output that was not late is never counted as dropped. |
| `FallbackDemuxerConformance` | A port without the slot answers `kUnimplemented` and retains no recipient. A port with it recognises its clip and rejects unknown bytes, rejects a missing recipient or a zero ticket, reports distinct playable streams, answers one grant with one delivery of at most the granted samples, follows the ticket rules for grants and seeks, ends every track exactly once, reports unknown bytes with one `kInvalidArgument` error, and makes no callback after `Stop`, which also releases the recipients. |
| `TruncationConformance` | `Player::TruncateTrack` for a port whose limits declare a `truncation_guard`; a port without one is checked for `kUnimplemented` and for playing on unharmed. With a guard, the suite checks that a position at or after the media time plus the guard succeeds, withdraws the track's outstanding grant, is followed by `NeedsData` and accepts an access point written at the position, which then presents to the end; that a position inside the guard gives `kOutOfRange` and leaves the grant and every sample in place; that the call reports no `StateChanged`, keeps the media time and lets the other track go on presenting; that an end of stream that was written and not yet reported is taken back, so `kEndOfStream` for the track arrives only after a second one; that a stale ticket returns OK and discards nothing; that a future ticket, an unknown track and a non-finite position give `kInvalidArgument` without changing anything; and that a track whose end was reported gives `kFailedPrecondition`. The suite needs a presentation fixture whose `video_access_points` lists the video samples that are access points, at least one of them beyond the guard. |
| `EvidenceConformance` | The recording rules of [playback evidence](playback-evidence.md#recording-rules) for a port that claims `kEvidence`, with the presentation fixture and a collecting recorder. R1: `port_attached` is the first record, written while the player is created, with the initial ticket and `kApiVersion`, and only once. R2 and R3: every frame of the fixture ends as `video_presented` or `video_dropped` exactly once; a frame that was refused has both records. The suite takes the expected frames from the fixture and states one assumption, which it checks: each video sample decodes to one frame at the time of its presentation timestamp, and those times are distinct. Order is held where it is defined. The `video_presented` records are in the order that the sink took the frames, because one consumer takes them. The output poll and the sink can both end frames, in different threads, so the suite compares their records for each frame only, and requires the drops to be in order when the sink took nothing. The case `ASinkTakeAndARefusalLeaveTheirRecords`, which needs `kVideoOutputDrive`, takes a known frame through the sink and checks its `video_presented` record, takes the next one and has the presenter refuse it, checks the `video_presented` and `video_dropped` records with the reason `refused`, and then lets the sink take the rest while the player ends. The other case runs for a harness that never polls the video sink, as the desktop harness does not outside that case, and sees every frame end as dropped. R4: the `audio_rendered` spans of a ticket state a time, a duration and a rate, and each starts where the one before it ended, within two sample periods; a gap shows as `audio_silence` or `audio_skipped`. R5: no `audio_silence` record is written while the clock is held. R6: a `clock` record follows the start, a change of rate and a hold. R7: a `player_state` record with the same state, track and ticket exists before each `StateChanged` event reaches the receiver. R10: after a seek, every `player_state`, `clock` and `audio_skipped` record carries the new ticket. Once the new generation records its presenting state, all subsequent records must carry that ticket. The test also requires a video record for the new ticket. R11: a recreated player writes `port_attached` again with the ticket it was given and no record falls below it. A port without a recorder writes nothing, and a port that does not claim `kEvidence` writes nothing to a recorder it was given: that case runs for every port. The suite needs `kPresentationFixture` and a grant source for the cases that play; it does not sleep. |
| `UrlPlayerConformance` | The [URL player](port-contract.md#url-player) of a port that claims `kUrlPlayerFixture`: self-consistent capabilities, configuration validation without retained callbacks, the instance limit, the media description before the first `kReady`, a held clock while ready and the rate rule, a start position, strictly increasing seek tickets, a seek that moves the clock and prerolls under the new ticket, a fast seek that reports where it landed, one end of stream per generation, rate, volume and bounds validation, optional calls that match the declared features, audio selection reflected in the description, a fatal error for a URL that cannot be loaded, errors that keep status, category, hint and ticket, and no event after `Stop`. A port without the fixture must declare no URL player and answer `kUnimplemented` without retaining the callbacks. |

### Capability query speed

`RepeatedQueriesAnswerWithinTheBudget` is the counterpart of NPLB's `ValidatePerformance` for
`SbMediaCanPlayMimeAndKeySystem`. It asks each of three requests once, so that a port may fill its cache, then times
five batches of 64 rounds on the monotonic clock and compares the fastest batch's mean time for one query with
`PortCase::capability_query_budget`. Taking the fastest batch keeps scheduling noise out of the result, because
noise only adds time. The measured mean is recorded as the GoogleTest property `mean_query_nanoseconds`. The desktop
port answers a cached query in under a microsecond, so the default budget of 1 ms fails only a port that probes a
decoder or does I/O on every query.

## Machine-readable report

Run the test binary with `--conformance_report=<path>` to write JSON for the
future conformance dashboard (#268):

```json
{
  "schema": 1,
  "interface_version": 1,
  "ports": [
    {
      "name": "fake",
      "interface_version": 1,
      "tests": [
        {"suite": "LifecycleConformance", "test": "StopIsTerminalAndIdempotent", "result": "passed"}
      ]
    }
  ]
}
```

`result` is `passed`, `failed` or `skipped`. `interface_version` is `penumbra::kApiVersion` at build time. The
`penumbra_conformance_report` CTest runs the fake port and validates this shape, and
`penumbra_desktop_conformance_report` does the same for the desktop port. `check_report.py` also takes
`--skipped PORT:SUITE` and `--ran PORT:SUITE`, which require every case of the suite to be reported as skipped or as
passed for that port, and accepts `PORT:SUITE:CASE` to name one case. The fake report uses them to show that the scripted fake reports all of `PresentationConformance`
as skipped, and the modelled fake runs all of it. The modelled fake also runs all of `EvidenceConformance`, and the scripted fake skips it, apart from the case that needs no `kEvidence`.
An empty or unwritable report path makes the test process fail instead of silently omitting the report.

## Proving the kit detects broken ports

`penumbra_broken_port_conformance_test` instantiates the kit over deliberately broken fake ports, and CTest registers
each named expectation as `WILL_FAIL`, so the kit regresses loudly if it stops detecting one:

| Broken port | Named test that must fail |
|-------------|---------------------------|
| `broken_reentrant_callback` (delivers events outside a `CallbackScope`, so receivers cannot detect re-entry) | `CallbackThreadingConformance.EventsAreDeliveredInsideACallbackScope` |
| `broken_ignored_seek_ticket` (accepts Seek and Flush without advancing its generation) | `SeekTicketConformance.SeekRequiresAStrictlyIncreasingTicket`, `SeekTicketConformance.FlushRequiresAStrictlyIncreasingTicket`, `SeekTicketConformance.StaleWriteIsDiscardedWithoutConsumingTheGrant` |
| `broken_non_monotonic_audio_position` (media clock steps backwards) | `ClockConformance.MediaTimeNeverDecreasesWhilePlaying` |
| `broken_decoder_flush_retains_grant` (retains a decoder grant after Flush) | `ComponentConformance.DecoderFlushInvalidatesOutstandingGrant` |
| `broken_decoder_audio_timestamps` (decoded audio buffers carry shifted presentation times) | `ComponentConformance.DecoderProducesFixtureAudio` |
| `broken_decoder_flush_leaks_output` (a flushed decoder emits a pre-flush output again under the new ticket) | `ComponentConformance.DecoderRestartsFixtureVideoAfterFlush`, `ComponentConformance.DecoderRestartsFixtureAudioAfterFlush` |
| `broken_transport_callback_after_stop` (the transport's `Stop` succeeds but pending callbacks still arrive) | `TransportConformance.StopIsTheCallbackBarrier` |
| `broken_transport_arrival_regresses` (chunk arrival times decrease) | `TransportConformance.ArrivalTimesNeverDecrease` |
| `broken_fallback_retains_recipients` (answers `kUnimplemented` but keeps the source and the callbacks) | `FallbackDemuxerConformance.APortWithoutTheSlotAnswersUnimplemented` |
| `broken_elementary_samples_before_streams` (delivers samples before stream metadata) | `StreamProviderConformance.ElementaryStreamDeliversFixtureInOrder` |
| `broken_elementary_duplicate_error` (delivers an error twice) | `StreamProviderConformance.ElementaryStreamReportsFixtureErrorOnce` |
| `broken_elementary_ignores_pause` (delivers samples while paused) | `StreamProviderConformance.ElementaryStreamPauseAndResumePreserveDelivery` |
| `broken_ready_before_preroll` (modelled; reports `kReady` once any stream holds data) | `PresentationConformance.ReadyArrivesOnceAfterPrerollAndHoldsTheClock` |
| `broken_presenting_without_ready` (modelled; reports `kPresenting` without `kReady`) | `PresentationConformance.PresentingNeverPrecedesReady` |
| `broken_end_before_last_output` (modelled; ends when the input ends, before the last output is presented) | `PresentationConformance.EndOfStreamFollowsTheLastOutput` |
| `broken_half_known_display` (the snapshot reports a display width with no height) | `OutputConformance.OutputConditionsAreWellFormedAndStartWithoutOverload` |
| `broken_url_ready_before_description` (the URL player reports `kReady` before its first `MediaChanged`) | `UrlPlayerConformance.TheDescriptionPrecedesReadiness` |
| `broken_url_presents_after_end` (the URL player reports `kPresenting` after `kEndOfStream`) | `UrlPlayerConformance.PlaybackEndsOnceAndASeekStartsAgain` |
| `broken_url_stale_ticket_after_seek` (the URL player keeps its first ticket on events after a seek) | `UrlPlayerConformance.SeekMovesTheClockAndPrerollsUnderTheNewTicket` |
| `broken_url_selects_without_feature` (the URL player selects an audio track without declaring `audio_selection`) | `UrlPlayerConformance.OptionalCallsMatchTheDeclaredFeatures` |
| `broken_evidence_no_attach` (modelled; records but never writes `port_attached`) | `EvidenceConformance.ThePortIsAttachedFirstWithTheInitialTicket` |
| `broken_evidence_frame_twice` (modelled; records one frame as presented twice) | `EvidenceConformance.EveryFrameEndsAsPresentedOrDroppedOnceInOrder` |
| `broken_evidence_take_unrecorded` (modelled; the sink takes a frame and no `video_presented` record is written) | `EvidenceConformance.ASinkTakeAndARefusalLeaveTheirRecords` |
| `broken_evidence_refusal_unpaired` (modelled; a refused frame has `video_presented` and no `video_dropped` record) | `EvidenceConformance.ASinkTakeAndARefusalLeaveTheirRecords` |
| `broken_evidence_audio_gap` (modelled; one audio span starts 10 ms late with no silence between) | `EvidenceConformance.AudioSpansAreContiguousBetweenSilenceAndSkips` |
| `broken_evidence_silence_while_held` (modelled; records silence while the clock is held) | `EvidenceConformance.SilenceIsNotRecordedWhileTheClockIsHeld` |
| `broken_evidence_clock_unrecorded` (modelled; the clock changes with no `clock` record) | `EvidenceConformance.TheClockRecordFollowsStartRateChangeAndHold` |
| `broken_evidence_state_unrecorded` (modelled; delivers `kReady` with no `player_state` record) | `EvidenceConformance.EveryStateEventHasARecordWrittenBeforeIt` |
| `broken_evidence_stale_ticket` (modelled; keeps writing the ticket of its first generation after a seek) | `EvidenceConformance.AfterASeekNoControlRecordCarriesTheOldTicket` |

A filter that matches no test makes GoogleTest exit successfully, which fails a `WILL_FAIL` test, so renaming a test
without updating the table is caught.

## Not covered yet

Each of these is tracked on #71:

- **Direct data requests for a port that issues its own grants.** The desktop port claims `kAsyncGrants`
  and `kErrorInjection`, so the flow-control, stale-write, grant-invalidation, end-of-stream and error-reporting cases
  run against its reference player and real decoders, with the synthetic payloads: the decoder reports errors for
  them, which these cases ignore. It no longer claims `kClockAdvance`: its clock runs only while the player reports
  `kPresenting`, which needs a decoded frame, and the clock cases start playback without any output (the presentation
  states suite of #903 covers the clock with real fixtures). The desktop harness replaces the reference player's monotonic
  clock with the steady clock plus an offset that `AdvancePlayback` moves, and `InjectError` reaches the player through a test-only hook.
  The callback-scope, stop-barrier, grant-naming and seek-ticket cases that used to require `kDataRequestHook` now
  run against the desktop player too. A write before any grant and `DeliveryFailureIsObservable` still need the hook
  and report skipped for desktop, because its player issues the first grant on its own.
- **Desktop video sink.** The desktop harness claims `kVsyncDrive` and `kVideoOutputDrive`. It creates the port's video sinks through
  `DesktopPortOptions::video_sink_factory` as real `DesktopVideoSink` objects over a recording presenter, and
  `DriveVsync` runs one `RunFrame` and returns the frame that reached the presenter. `DriveVideoOutput` does the same for the sink that the player created, and a refusal makes the recording presenter turn the frame down. The windowed sink therefore runs
  the lifecycle and due-frame cases without a GPU. A dedicated lifecycle test covers the headless port's video sink.
  The audio sink is not yet driven, so `AudioShortfallIsFilledWithSilenceUntilStop`
  still reports skipped for desktop.
- **Further decoder data paths.** Fixture-backed component tests cover desktop H.264 video, including reordered
  frames and reference pixel digests, desktop FLAC audio against a reference decode, and the synthetic fake decoder.
  The same fixtures check a decoder restarting after a mid-stream flush. Other codecs and decoder error cases are
  not covered by these tests. They wait for decoder callbacks with a bounded 20-second deadline; the fake uses its
  explicit grant hook while desktop supplies grants itself.
- **Refresh-rate reporting** ([ADR-0024](../adr/0024-media-clock-and-av-sync.md)). The contract has no refresh-rate
  query: the desktop port reports the rate through its own presenter interface, which the kit cannot reach. A
  conformance case needs a contract addition first.
- **Further stream provider data paths.** The kit exercises successful and missing-resource byte streams and ranges
  on seekable fixtures, including desktop `file` and HTTP providers. Cancellation and pause are checked only for
  stepped providers. Elementary stream fixtures cover delivery and errors, and stepped providers cover cancellation,
  pausing, and resuming. Real elementary providers and other errors remain untested. The desktop `file` and HTTP
  providers are also covered by `penumbra_desktop_file_test` and `penumbra_desktop_http_test`.
- **Scoped transport and demuxer callbacks.** The suites do not require a `CallbackScope` around transport or
  fallback-demuxer callbacks, because the desktop transport and demuxer do not set one.
- **Real transport cancellation and pause barriers.** The absence of callbacks after cancellation, and while paused,
  is verified with the stepped fake transport. Desktop-specific loopback tests hold a callback in flight and
  write another body chunk from the server. They check that `Stop` cannot succeed until the callback finishes and
  that no later callback is delivered before the stopped transport releases the recipient, while the transport
  remains alive. Cancellation is also checked while another request completes. A pause during an in-flight callback
  suppresses later callbacks while another request completes, and resuming delivers the complete body without loss
  or duplication. These tests do not establish that the second chunk reached the client before `Stop` or while
  paused, so they do not prove the client-queue barriers.
