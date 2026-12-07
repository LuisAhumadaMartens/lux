# Playback evidence

[ADR-0052](../adr/0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md) decides how Lux
shows what a player presented: which frame, which audio, at what time and in which generation. This page is the
model: the records, their writers and threads, the clocks, the stamp that names a frame, the wire format and the
rules that a checker applies. Code comments are not used in Lux, so the rules live here.

## Flow

```text
port: sink thread ──┐
port: audio thread ─┤                      drain on the          one line
port: control ──────┼─▶ EvidenceRecorder ─▶ player sequence ─▶ per record ─▶ sink ─▶ file ─▶ checker
Umbra: control ─────┘   (bounded log)       (Umbra)             (JSON)      (embedder)
```

| Piece | Where | Responsibility |
|-------|-------|----------------|
| `penumbra::EvidenceRecord`, `EvidenceKind` | `penumbra/interface/include/penumbra/interface/evidence.h` | The only record type, and the frame stamp word |
| `penumbra::EvidenceRecorder` | The same header | What a port writes to. `PlayerConfig::evidence` carries it |
| Record builders | `penumbra/interface/internal_include/penumbra/interface/evidence_records.h` | One function per port kind, so that every port fills the fields alike |
| `umbra::observability::EvidenceLog` | `umbra/observability/internal_include/umbra/observability/evidence_log.h` | The bounded recorder that Umbra creates, and its drain |
| `FormatEvidenceHeader`, `FormatEvidenceRecord` | `umbra/observability/internal_include/umbra/observability/evidence_format.h` | The wire format, and the builders for Umbra's kinds |
| `ReadFrameStamp`, `DrawFrameStamp` | `penumbra/reference_player/internal_include/penumbra/reference_player/frame_stamp.h` | The stamp in pixels |

Evidence is a creation option. Without a recorder a recording site costs one null check, and no record is built.

## Records

Every record has the same fields. A field that a kind does not use holds `kEvidenceUnknown`, or zero for `count`
and `detail`.

| Field | Meaning |
|-------|---------|
| `kind` | What happened |
| `detail` | An enumerator of the kind: a `PlayerState`, a `VideoDropReason`, an `AudioSilenceReason`, an `EvidenceSeekMode` or an element event |
| `track_id` | The stream, for kinds about one stream |
| `ticket` | The port ticket of the generation that the record belongs to |
| `monotonic_ns` | The instant, on the log's monotonic clock. The recorder fills it unless the producer measured it |
| `media_time_us` | A position on the presentation timeline: the presentation time of a frame, the first frame of an audio span, a seek target or `currentTime` |
| `clock_time_us` | The media clock when the record was written |
| `duration_us` | A media duration: of a frame, of an audio span, or the output latency |
| `count` | A number of units: audio frames, lost records, a rendition index |
| `value` | One number of the kind: a stamp word, a sample rate, a rate, a bit rate, a contract version |

### Kinds

| Kind | Writer | Thread | `media_time_us` | `duration_us` | `count` | `value` | `detail` |
|------|--------|--------|-----------------|---------------|---------|---------|----------|
| `port_attached` | Port | Control | | | | `kApiVersion` | |
| `player_state` | Port | Control | | | 1 when the event names a track | | `PlayerState` |
| `clock` | Port | Control | | | | Rate in millionths, zero when held | |
| `video_presented` | Port | Sink | Presentation time | Frame duration | | Stamp word | |
| `video_dropped` | Port | Sink or control | Presentation time | Frame duration | | Stamp word | `VideoDropReason` |
| `video_displayed` | Port | Presenter | Presentation time | | | | |
| `audio_rendered` | Port | Audio device | First frame of the span | Media duration of the span | Output frames | Output sample rate | |
| `audio_silence` | Port | Audio device | Where audio was due, if known | | Silent frames | Output sample rate | `AudioSilenceReason` |
| `audio_skipped` | Port | Control | First skipped frame | | Skipped frames | Sample rate | |
| `audio_latency` | Port | Any | | Output latency | | | |
| `media_event` | Umbra | Control | `currentTime` | | | | Element event |
| `seek` | Umbra | Control | Target | | | | `EvidenceSeekMode` |
| `rendition` | Umbra | Control | First sample of the new rendition | | Index in the track's list | Bit rate | |
| `lost` | Recorder | Drain | | | Records refused | | |

`clock`, `video_presented`, `video_dropped`, `audio_rendered`, `audio_silence` and `player_state` also carry
`clock_time_us`. `video_displayed` carries the display instant in `monotonic_ns`, converted to the log's clock by
the presenter's host-time bridge.

### Clocks

- **Monotonic time** orders the log and measures real time. One log has one monotonic clock, with an arbitrary
  origin. Records of one thread are in order; records of different threads can interleave by the length of one
  `Record` call, so a reader sorts by `t` with a stable sort.
- **Media time** is the presentation timeline in microseconds, as the port receives it in samples.
- **The media clock** is the port's clock of [ADR-0024](../adr/0024-media-clock-and-av-sync.md). Comparing a
  frame's media time with the clock at the moment it was taken gives its lateness without any wall clock.
- **The ticket** separates generations. A record always carries the ticket that was current for its producer.

## Recording rules

A port that accepts a recorder follows every rule. A port that does not record ignores the field and writes
nothing.

| | Rule |
|-|------|
| R1 | The first record of a player is `port_attached` with its initial ticket, written during `CreatePlayer` |
| R2 | `video_presented` is written when the sink takes a frame for display, once per frame, in the order taken |
| R3 | A decoded frame that entered the output queue ends as exactly one of: presented, dropped, or discarded by a later ticket. Only a discarded frame leaves no record. A frame before the seek position, which the player discards on arrival, never enters the queue. A frame that the output poll expires because no sink took it is dropped as `late`. A frame that the sink took and the presenter then refused has both records, `video_presented` and `video_dropped` with the reason `refused`, and counts as dropped |
| R4 | `audio_rendered` is written for each device read that carried media, with the media time of its first frame. Two consecutive spans of a generation are contiguous unless an `audio_silence` or `audio_skipped` record lies between them |
| R5 | Silence that the device played while the player was presenting is `audio_silence`. Silence while the clock is held is not recorded |
| R6 | `clock` is written whenever the clock starts, stops, changes rate or jumps |
| R7 | `player_state` is written for every `StateChanged` event, before the event is delivered |
| R8 | The stamp of a frame is read when its luma is readable without a copy. Otherwise the value is unknown |
| R9 | A recording site calls `Record` and nothing else: no lock, no allocation and no log line on the device thread |

Umbra follows three rules of its own on the control sequence:

| | Rule |
|-|------|
| V1 | `media_event` is written when an element event is queued, with the `currentTime` of that moment |
| V2 | `seek` is written when a seek is issued, with the new ticket, the mode and the target |
| V3 | `rendition` is written when the first sample of another rendition is written to the port |

## The log

`EvidenceLog` is a bounded queue with many producers and one consumer. Its default capacity is 4096 records, about
20 seconds of a 60 frames per second stream with audio, and Umbra drains it on every `timeupdate` tick.

| | Invariant | Test (`EvidenceLogTest`) |
|-|-----------|--------------------------|
| L1 | A record without a time is stamped on entry, and a time that the producer measured is kept | `StampsARecordThatHasNoTime`, `KeepsATimeThatTheProducerMeasured` |
| L2 | The records of one producer drain in the order written | `DrainsInTheOrderRecordsEntered`, `ConcurrentProducersKeepTheirOrderAndEveryRecordIsCounted` |
| L3 | A full log refuses the new record and never replaces a stored one | `ARefusedRecordNeverReplacesAStoredOne` |
| L4 | Every refused record is counted in a `lost` record of the next drain, exactly once | `AFullLogCountsWhatItRefusesAndReportsItOnce`, `ConcurrentProducersKeepTheirOrderAndEveryRecordIsCounted` |
| L5 | The log keeps accepting records after it was full and after any number of drains | `AcceptsRecordsAgainAfterADrain` |

`Record` claims a cell with one compare-and-swap, copies the record and publishes it. It reads the monotonic clock
once and does nothing else, so it is safe on a real-time thread. `Drain` runs on one sequence only.

The state machine hands the recorder of its configuration to every port player that it creates, also after a
recreation (`MachineTest.TheRecorderIsHandedToEveryPortPlayer`), and hands none when none was configured
(`APortPlayerGetsNoRecorderUnlessOneIsConfigured`).

## Frame stamp

A stamp names a frame in the picture itself.

```text
┌───────────────┬───────────────┐
│ 8 × 8 cells   │               │   cells  0–31: the word, most significant bit first
│ rows 0–3 word │               │   cells 32–63: the complement of the word
│ rows 4–7 ~word│    picture    │   light cell = 1 in the word half, 0 in the complement half
├───────────────┘               │
│                               │   word = 10 | stream (6 bits) | frame (24 bits)
└───────────────────────────────┘
```

- **Geometry.** The grid covers the top-left quarter of the picture. Cell `k` is in row `k / 8` and column
  `k % 8`, and each cell is one sixteenth of the width by one sixteenth of the height. A writer may round a cell
  boundary either way.
- **Levels.** A writer uses luma 235 for light and 16 for dark, and neutral chroma.
- **Word.** `PackFrameStamp` builds it: the two top bits are `10`, then the stream number (0 to 63), then the frame
  index (0 to 16 777 215) in presentation order, starting at zero.
- **Reading.** A reader averages 16 luma samples in the central part of each cell, at 5, 7, 9 and 11 sixteenths of
  its width and height. Bit `i` is one when cell `i` is lighter than cell `i + 32`. The stamp is valid only when
  every pair differs by at least 48 of 255 and the word carries the marker.
- **Size.** A picture below 64 by 64 has no stamp.
- **Formats.** `ReadFrameStamp` reads the luma plane of `kI420`, `kNv12`, `kP010` and `kI010` frames. An opaque
  frame has no stamp until its surface is mapped.

| | Invariant | Test |
|-|-----------|------|
| S1 | A word that is drawn reads back at every size from 64 by 64, with padded rows and odd dimensions | `FrameStampTest.ReadsBackWhatWasDrawnAtEverySize` |
| S2 | The stamp stays inside the top-left quarter, and every pair holds one light and one dark cell | `TheStampStaysInsideTheTopLeftQuarter`, `EveryPairHoldsOneLightAndOneDarkCell` |
| S3 | Blur, noise, a change of level and scaling down by up to eight do not change the reading | `SurvivesBlurNoiseAndALevelChange`, `SurvivesScalingDown` |
| S4 | A picture without a stamp, a stamp with any covered cell and a word without the marker read as none | `APictureWithoutAStampReadsAsNone`, `ACoveredCellGivesNoStampInsteadOfAWrongOne`, `AWordWithoutTheMarkerIsNotAStamp` |
| S5 | Geometry that cannot be read is refused without touching memory outside the plane | `RefusesGeometryItCannotRead`, `AFrameWithoutReadablePixelsHasNoStamp` |
| S6 | Ten-bit frames read like eight-bit frames | `ReadsTenBitFramesInBothLayouts` |
| S7 | A word packs and unpacks every stream number and the frame limits, and a value that does not fit is refused | `FrameStampWordTest` |

A generator draws the stamp with FFmpeg's `geq` filter from the frame number `N`, the stream number and the
position: inside the quarter, the cell index is `floor(16 * Y / H) * 8 + floor(16 * X / W)`. Each generated clip is
decoded once and every stamp read back before the clip is accepted, because the strength of the coding decides
whether a stamp survives.

## Wire format

A log is UTF-8 JSON Lines. The first line is the header:

```json
{"schema":1,"kind":"header","producer":"umbra"}
```

`schema`, `kind` and `producer` are fixed fields. `producer` names the writer: `umbra` for a log that a player
wrote through its sink, `web` for the browser producer. A producer may add other string fields. Umbra adds none,
and a log never contains a URL or any text from the media.

Each later line is one record. `t` is `monotonic_ns`, and `ticket` appears when it is not zero. A field whose value
is unknown is omitted.

| `kind` | Fields |
|--------|--------|
| `port_attached` | `port_api` |
| `player_state` | `state` (`ready`, `presenting`, `end_of_stream`, `starved`), `track` when the event names one, `clock_us` |
| `clock` | `clock_us`, `rate_millionths` |
| `video_presented` | `track`, `pts_us`, `clock_us`, `duration_us`, and `stream` and `frame` when the stamp is valid |
| `video_dropped` | As `video_presented`, and `reason` (`late`, `skipped_to_keyframe`, `refused`) |
| `video_displayed` | `track`, `pts_us` |
| `audio_rendered` | `track`, `pts_us`, `clock_us`, `duration_us`, `frames`, `sample_rate` |
| `audio_silence` | `track`, `pts_us`, `clock_us`, `frames`, `sample_rate`, `reason` (`underrun`, `gap`) |
| `audio_skipped` | `track`, `pts_us`, `frames`, `sample_rate` |
| `audio_latency` | `track`, `latency_us` |
| `media_event` | `event`, `current_time_us` |
| `seek` | `mode` (`accurate`, `fast`), `target_us` |
| `rendition` | `track`, `pts_us`, `index`, `bitrate` |
| `lost` | `count` |

```json
{"t":40,"kind":"video_presented","ticket":3,"track":1,"pts_us":1000000,"clock_us":1000400,"duration_us":33333,"stream":2,"frame":30}
```

- `event` is the name of the element event. The events of the three track lists share the names `addtrack`,
  `removetrack` and `change`, so the log prefixes them: `audiotrackadd`, `videotrackschange`, `texttrackremove`.
- A reader ignores fields and kinds that it does not know. A field changes meaning only with a new `schema`.
- `EvidenceFormatTest` fixes each line byte for byte, the escaping of header text and the name of every kind,
  state, reason and event.

A producer that cannot observe every frame adds `presented_frames` to `video_presented`: the running count of
frames that its platform composited. The browser producer takes it from `requestVideoFrameCallback`.

## Rules of the checker

`tools/evidence/check.py` reads a log and an **expectation** and reports each rule as passed, failed or not
evaluated. The expectation states what the content is (frame rate, frame count, streams, sample rate), what the
scenario allows (dropped frames, `waiting` events, silence) and which rules are required. A required rule that was
not evaluated fails.

| | Rule | Needs | Serves |
|-|------|-------|--------|
| C0 | The log has a header with a known schema, no `lost` record, and `port_attached` when port records are required | | Every run |
| C1 | In a generation, the stamps of presented frames increase, and presented and dropped frames together cover every frame from the first to the last exactly once. A refused frame counts once, as dropped | Stamps | #104, #99 |
| C2 | The frame count from the first generation to `ended` equals the expectation, less the allowed drops | Stamps or `pts_us` | #99 |
| C3 | After an accurate seek, the first presented frame of the new ticket is the frame whose interval contains the target. After a fast seek it is a key frame at most one group of pictures from the target | Stamps, `seek` | #91 |
| C4 | No port record carries a ticket below the highest ticket that a port record already carried | | #91 (no stale frame) |
| C5 | The presentation time of a frame agrees with its stamp: `pts_us` is the frame index times the frame duration plus the stream's offset, within half a frame | Stamps | #110, #115 |
| C6 | Each frame was taken while the clock was inside its interval, within the lateness that the expectation allows | `clock_us` | #90 |
| C7 | Audio spans of a generation are contiguous within one sample, with no `audio_silence` or `audio_skipped` beyond what is allowed | | #90 |
| C8 | After an accurate seek, the first audio span starts within one sample of the target | `seek` | #91 |
| C9 | For each presented frame, the audio position at that instant, taken from the spans and the latency, is within the thresholds of ADR-0024 | Audio and video | #90, #92, #104 |
| C10 | `player_state` follows the grammar of the [presentation flow](presentation-flow.md), `seeking` is followed by `seeked`, `ended` comes once, and nothing is presented after it | | #90 |
| C11 | `waiting` occurs at most as often as allowed | `media_event` | #104 |
| C12 | `current_time_us` never decreases between two seeks | `media_event` | #90 |
| C13 | While presenting, the media clock advances at the rate of the last `clock` record against monotonic time, within a tolerance | `clock` | #99, #92 |
| C14 | The stream number of each presented frame is the one that the `rendition` records give for its media time | Stamps, `rendition` | #104 |

C9 measures synchronisation at the last software hop. It does not replace the capture of real outputs that
ADR-0021 requires for a claim about a route.

## Producers

| Producer | Port records | Element records | Stamp |
|----------|--------------|-----------------|-------|
| Reference player (desktop, and every port built on it) | At the frame queue, the audio ring and the presentation controller | Umbra | Luma of the decoded frame |
| Web | `requestVideoFrameCallback` gives `video_presented` with `presented_frames`; `getVideoPlaybackQuality` gives the dropped count | The element's events, written by the harness | A canvas reading of the quarter |
| Fake port | Scripted, for the conformance suite and Umbra's tests | Umbra | A value given by the test |

A scenario runner drives the public API from a list of steps (play, pause, seek, rate, track selection) so that a
run is reproducible. It needs no entry in the log: seeks, rate changes and rendition changes are records already.

## Status on main

| Part | State |
|------|-------|
| Record types, recorder interface and `PlayerConfig::evidence` | Done |
| `EvidenceLog`, the line writer and their tests | Done |
| Frame stamp word and pixel codec, with their tests | Done |
| The state machine hands the recorder to the port | Done |
| The reference player records and reads stamps | Open |
| `PlayerOptions::evidence_sink`, Umbra's records and `lux-cli --evidence` | Open |
| Stamped clips | Open |
| The checker | Open |
| Scenario runner and conformance playback tests | Open |
| The browser producer | Open |
| Conformance suite for ports that record | Open |
