# 0052 — Record what a player presents in one log, identify frames by a stamp and check every port with one tool

- **Status:** Accepted
- **Date:** 2026-12-07
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #945

## Context

The first milestones cannot close because nothing on `main` can say what the player presented.

- **Seeking (#91)** asks that 200 random accurate seeks each present exactly the expected frame, that a storm of
  seeks leaves no stale frame, and that audio starts within one sample of the target.
- **Clock and synchronisation (#90)** asks for video-only and audio-only timing, for counted drops while audio
  continues, and for a `currentTime` that never decreases.
- **Playback rate (#92)** asks for synchronisation at 0.5× and 2×.
- **Adaptive playback (#104)** asks for a "golden frame log" with no duplicate or missing frame and no `waiting`
  event when a switch is forced at every segment boundary.
- **`lux-cli` (#99)** asks that the conformance clips play to the end.

What exists answers other questions:

- The `lux-cli` tests check the exit status, the elapsed time and the requests made. The page for the tool says of
  each group that it does "not check frame presentation".
- Decoder tests compare digests of decoded frames, below the player. They cannot see a frame that the player
  dropped, repeated or presented after a seek had replaced it.
- The synchronisation tooling of #93 (`AvSyncCapture`, `tools/av_sync`) measures the luminance of flashes and the
  level of beeps through capture sinks. It does not know which frame it saw.
- The statistics count dropped frames. A count cannot name a frame.

Each of those issues therefore ends with "evidence still missing", and each implementer would have to build a
private harness to close it. The web port has the same gap: its browser tests wait for `ended` and compare
`currentTime` (#147, #156).

Settled elsewhere and not reopened here:

- **Testing strategy** ([ADR-0021](0021-testing-strategy.md)). Clock ordering and timestamp assertions stay
  deterministic in-process tests, generated patterns come first, and actual synchronisation is measured by capture
  of the real outputs. Exact frame hashes are valid only for a decoder shown to be deterministic.
- **Presentation states** ([ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md)).
  The port owns decoding, pacing and presentation, and reports `kReady`, `kPresenting`, `kStarved` and
  `kEndOfStream`.
- **Present feedback** ([ADR-0050](0050-import-hardware-frames-in-the-presenter-and-build-the-native-metal-presenter.md)).
  A presenter that knows when a refresh reached the display reports it.
- **Observability** ([ADR-0020](0020-observability-logging-tracing-qoe-metrics.md)). Logs, traces and metrics have
  their own facade, sinks and privacy rules.

## Decision drivers

- One harness closes the open criteria of M1 and M2, not one per issue.
- The evidence comes from the real player: the shipped `lux-cli` binary with real decoders and sinks, and the real
  page in a browser.
- It runs in CI: headless, without a display, an audio device or capture hardware.
- It is safe on the audio thread and costs nothing when it is off.
- It never passes by accident. Lost data and a rule that could not be evaluated are failures.
- A frame keeps its identity through hardware decoding, scaling and a browser's pipeline.

## Considered options

### Where the evidence comes from

1. **A — Keep one harness per issue.** Exit codes, private capture sinks and counters, added as each issue needs.
2. **B — Capture the real outputs only.** Screen or HDMI capture and audio loopback, analysed offline.
3. **C — Extend the trace ring.** Add frame and audio events to `LUX_TRACE` and read the ring.
4. **D — A presentation log at the last software hop.** The port records what it hands to its outputs, and Umbra
   records the element's side, into one bounded log.

### How a frame is identified

1. **A — By its timestamp.**
2. **B — By a digest of its pixels.**
3. **C — By reading the counter that FFmpeg's `testsrc` draws.**
4. **D — By a machine-readable stamp in the picture.**

### How the log leaves the player

1. **A — The port writes a file.**
2. **B — A setting names a path.**
3. **C — Typed records through a public sink.**
4. **D — JSON Lines through one public sink, with a recorder in the port contract.**

## Decision

Chosen options: **D, D and D.** The records, clocks, invariants and rules are in
[playback evidence](../architecture/playback-evidence.md). The points that other documents depend on are these.

### Three levels of evidence

| Level | What it proves | Where |
|-------|----------------|-------|
| 1. Deterministic tests | A state machine or a parser in isolation, with a fake clock | GoogleTest (ADR-0021) |
| 2. Presentation log | What the real player handed to its outputs, and when | This decision |
| 3. Capture | What reached the display and the loudspeaker | `tools/av_sync` on real routes (ADR-0021) |

Level 2 is new. It does not replace level 3: a log cannot prove that a pixel was lit. Where a presenter reports
present feedback, the `video_displayed` record narrows that gap.

### The presentation log

- A player that is given a recorder writes **records**: fixed-size values with a kind, a ticket, a track, a media
  time, the media clock, a duration, a count and one value. `penumbra::EvidenceRecord` is the only record type.
- **The port writes** `port_attached`, `player_state`, `clock`, `video_presented`, `video_dropped`,
  `video_displayed`, `audio_rendered`, `audio_silence`, `audio_skipped` and `audio_latency`.
- **Umbra writes** `media_event`, `seek` and `rendition`.
- **The recorder writes** `lost`.
- `EvidenceRecorder::Record` takes no lock, allocates nothing and never calls back, so the audio device thread and
  the render thread call it directly.
- The recorder stamps every record on one monotonic clock unless the producer measured the instant itself.
  `EvidenceRecorder::NowNs` gives a producer that clock, so that it can place such an instant.
- A record carries the ticket under which its frame or span was accepted. On the audio device thread that ticket
  travels with the audio, because the thread reads no state that a seek changes and never waits for the clock.
- A headless port presents: its sink takes due frames on a timer, as a display would. Otherwise a headless run
  would report every frame as dropped.
- The log is bounded. A full log refuses the new record and reports how many it refused in a `lost` record. A log
  that contains a `lost` record fails every check.
- A port that does not record writes nothing. The log then holds no `port_attached` record, and the rules that need
  port records fail as not evaluated instead of passing on an empty set.

### The port contract

`PlayerConfig::evidence` is a `std::shared_ptr<EvidenceRecorder>` that is null by default. It is an additive value
field whose default preserves old behaviour, so `kApiVersion` stays at 16, as the versioning rule of the
[port contract](../architecture/port-contract.md) allows. A port either ignores the field or follows every
recording rule of the architecture page. The conformance kit gains a suite for ports that record.

### Frame stamps

Generated conformance clips carry a **frame stamp**: an 8 by 8 grid of light and dark cells over the top-left
quarter of the picture. The first 32 cells hold a 32-bit word, most significant bit first, and the last 32 hold its
complement. The word is the marker `10`, a six-bit stream number and a 24-bit frame index in presentation order.

- A reader compares each cell with its complement, so no threshold depends on the brightness, the range or the
  transfer function of the picture.
- A reader accepts a stamp only when every pair differs by a minimum contrast and the marker is present. A covered,
  blended or damaged stamp reads as no stamp, never as another number.
- The stream number tells renditions, periods and encodes apart, which is what a forced-switch test needs.
- The reference player reads the stamp of each frame that it presents or drops when a recorder is attached, from
  the luma plane, with 16 samples per cell.

### Format, sink and checker

- A log is JSON Lines: a header line with `"schema": 1`, then one object per record. Field names are part of the
  schema. A reader ignores fields and kinds that it does not know.
- `umbra::player::PlayerOptions` gains `evidence_sink`, a function that receives each line, the header first. Umbra
  creates the recorder, hands it to the port, drains it on a timer of the player's sequence and calls the sink
  there, a last time when the player is destroyed. The C ABI does not expose it. `lux-cli` gains
  `--evidence <path>`. Evidence is a creation option, not a setting: a test asks for it, and nothing else should be
  able to turn it on.
- A browser harness writes the same lines from `requestVideoFrameCallback`, the element's events and a canvas
  reading of the stamp.
- One checker, `tools/evidence/check.py`, reads a log and an expectation and reports each rule as passed, failed or
  not evaluated. A rule that the expectation requires and that could not be evaluated fails, and so does a log
  that is missing or cut short.
- An **expectation** is a JSON file that states what the content is, what the scenario allows and which rules
  decide the result. It is read strictly: an unknown field is an error.
- A **scenario** is a JSON list of steps (play, pause, seek, rate, selection) that `lux-cli --scenario <path>` and
  the browser harness apply through the public API. It is also read strictly.
- One golden log, `tools/evidence/testdata/golden_log.jsonl`, fixes the bytes of every kind for every producer and
  for the checker.

### What lands with this decision

The record types, the recorder interface, the bounded log, the line writer and the stamp codec are on `main` with a
test for each invariant, and the state machine hands a configured recorder to every port player. The checker is on
`main` with its reader, its expectation, its rule table and the rule about the log itself (C0); the other rules
arrive as modules. Nothing records yet, so behaviour is unchanged. The follow-ups below make the reference player record, expose the sink, generate
stamped clips and write the checker.

## Consequences

**Positive**
- The criteria of #90, #91, #92, #99 and #104 become assertions over a file that one tool evaluates.
- Desktop and web share the format and the checker, so a browser run and a `lux-cli` run are compared by the same
  rules.
- A failing run leaves an artefact that names the frame, the instant and the generation.
- The stamp survives hardware decoding and scaling, so the same clips serve VideoToolbox, the Metal presenter and
  the browser.
- With no recorder the cost is one null check at each recording site.

**Negative / costs**
- A second observation channel beside logs, traces and metrics. It is justified by its guarantees: fixed-size
  records, no overwrite and an explicit loss report, none of which the trace ring gives.
- Recording costs one clock read and one copy of 64 bytes per record, and 1024 luma samples per frame for the
  stamp. Performance measurements must run without a recorder.
- The stamp covers a quarter of the picture, so stamped clips are test content only.
- The log proves what was handed to the outputs, not what a person saw. Level 3 stays necessary for actual
  synchronisation.
- A browser cannot observe every composited frame. Its log records the frame counter of the callback so that the
  checker can tell an unobserved frame from a missing one.

**Follow-ups**
- The reference player records the port kinds and reads stamps.
- `PlayerOptions::evidence_sink`, Umbra's own records and `lux-cli --evidence`.
- Generators for stamped clips in MP4, MPEG-TS and WebM, and a stamped ladder for switch tests.
- The checker and its expectation format.
- A scenario runner that drives seeks, rate changes and track selection through the public API.
- Conformance playback tests that run `lux-cli` on each manifest entry and check the log.
- The browser producer and its use in the web conformance runs (#156).
- A conformance suite for ports that record.

## Pros and cons of the options

### Source A — One harness per issue

- Good, because nothing new is designed.
- Bad, because five issues need the same facts and would each observe them differently.
- Bad, because a private capture sink replaces the real sink, so the run is not the shipped player.

### Source B — Capture only

- Good, because it observes the true outputs.
- Bad, because CI has no display, no audio route and no capture device, so the criteria could never gate a change.
- Bad, because a capture cannot tell a frame that the player dropped from one that the display missed.

### Source C — The trace ring

- Good, because the facade, the categories and the sinks exist.
- Bad, because the ring overwrites its oldest events without a report, so an absent frame and an overwritten event
  look the same.
- Bad, because a trace event carries a name and one integer, and a frame needs a time, a clock, a ticket and a
  stamp.
- Bad, because tracing is compiled out of release builds, and evidence must come from the shipped binary.

### Source D — A presentation log

- Good, because it observes the real player at the last point that software controls.
- Good, because it runs headless and in a browser.
- Good, because loss is explicit and bounded.
- Bad, because each port must add recording sites and keep them correct. The conformance suite checks them.

### Identity A — Timestamp

- Good, because it needs no content.
- Bad, because the faults in question are timestamp faults: a rebase error after a discontinuity or a switch shows
  the wrong picture at the right time.

### Identity B — Pixel digest

- Good, because it identifies any content.
- Bad, because a digest is exact only for a decoder shown to be deterministic (ADR-0021), and fails for hardware
  decoders, scaled output and browsers.
- Bad, because it needs a reference digest per clip, decoder and build.

### Identity C — The `testsrc` counter

- Good, because the existing frame-numbered clip already carries it.
- Bad, because reading drawn digits is recognition, with thresholds that depend on scale and coding.
- Bad, because it carries no stream number.

### Identity D — A stamp

- Good, because reading it is 64 comparisons, with no threshold tied to brightness.
- Good, because it rejects damage instead of misreading it.
- Good, because it names the rendition as well as the frame.
- Bad, because clips must be generated for it. FFmpeg's `geq` filter draws it from the frame number.

### Exit A — The port writes a file

- Good, because Umbra is not involved.
- Bad, because Umbra's records (events, seeks, renditions) would need a second file and a second clock.
- Bad, because `lux-cli` links only the public API and cannot configure a port.

### Exit B — A setting

- Good, because every binding already carries settings.
- Bad, because a setting can be changed by anything that can change settings, and Umbra would have to write files.

### Exit C — Typed public records

- Good, because an embedder can process records without parsing.
- Bad, because every record field becomes public API and C ABI surface that must stay stable.

### Exit D — JSON Lines through one sink

- Good, because the public surface is one function and the schema is versioned in one place.
- Good, because the browser harness writes the same lines without the C ABI.
- Bad, because the embedder parses text to use a record. The only consumers are test tools.

## References

- [Playback evidence](../architecture/playback-evidence.md), [presentation flow](../architecture/presentation-flow.md),
  [port contract](../architecture/port-contract.md), [observability](../architecture/observability.md)
- [ADR-0020](0020-observability-logging-tracing-qoe-metrics.md), [ADR-0021](0021-testing-strategy.md),
  [ADR-0024](0024-media-clock-and-av-sync.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
  [ADR-0050](0050-import-hardware-frames-in-the-presenter-and-build-the-native-metal-presenter.md)
- [HTMLVideoElement.requestVideoFrameCallback](https://wicg.github.io/video-rvfc/)
- [FFmpeg `geq` filter](https://ffmpeg.org/ffmpeg-filters.html#geq)
- [Bounded MPMC queue, Dmitry Vyukov](https://sites.google.com/site/1024cores/home/lock-free-algorithms/queues/bounded-mpmc-queue)
