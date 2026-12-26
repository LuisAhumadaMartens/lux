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
| `check.py`, `evidence.py`, `rules_*.py` | `tools/evidence/` | The checker: the reader, the expectation, the rule table and one module per group of rules |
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
| `value` | One number of the kind: a stamp word, a sample rate, a rate, a bit rate, a resolved seek position, a contract version |

### Kinds

| Kind | Writer | Thread | `media_time_us` | `duration_us` | `count` | `value` | `detail` |
|------|--------|--------|-----------------|---------------|---------|---------|----------|
| `port_attached` | Port | Control | | | | `kApiVersion` | |
| `player_state` | Port | Control | | | 1 when the event names a track | | `PlayerState` |
| `clock` | Port | Control | | | | Rate in millionths, zero when held | |
| `video_presented` | Port | Sink | Presentation time | Frame duration | | Stamp word | |
| `video_dropped` | Port | Sink or control | Presentation time | Frame duration | | Stamp word | `VideoDropReason` |
| `video_displayed` | Port | Presenter | Presentation time | | | | |
| `audio_rendered` | Port | Audio device | First frame of the span | Media duration of the span | Frames read | Sample rate of the read | |
| `audio_silence` | Port | Audio device | Where audio was due, if known | | Silent frames | Sample rate of the read | `AudioSilenceReason` |
| `audio_skipped` | Port | Control | First skipped frame | | Skipped frames | Sample rate | |
| `audio_latency` | Port | Any | | Output latency | | | |
| `media_event` | Umbra | Control | `currentTime` | | | | Element event |
| `seek` | Umbra | Control | The position that was asked for | | | The position that the port was sent | `EvidenceSeekMode` |
| `rendition` | Umbra | Control | First sample of the rendition | | Index in the track's list | Bit rate | |
| `lost` | Recorder | Drain | | | Records refused | | |

`clock`, `video_presented`, `video_dropped` and `player_state` also carry `clock_time_us`. The audio kinds do not:
reading the media clock can wait on a writer, and the device thread must not wait. Nothing needs it there, because
`monotonic_ns` and the media time of a span already place the audio on both timelines.

`video_displayed` carries the display instant in `monotonic_ns`. A producer that measured an instant on a clock of
its own places it on the log's clock with `EvidenceRecorder::NowNs`: it reads both clocks together and subtracts
the age of the instant. `NowNs` is as safe as `Record` on any thread.

`seek` and `rendition` carry the ticket of the generation they start. An accurate seek resolves to the position
that was asked for. A fast seek resolves to the access point that Umbra chose, and the two positions differ.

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
| R3 | A decoded frame that entered the output queue ends as exactly one of: presented, dropped, discarded by a later ticket, or still queued when the player stops. Only a discarded or abandoned frame leaves no record. A queue with two consumers, the sink and the output poll, records after the consumer has won the frame, never before. A frame before the seek position, which the player discards on arrival, never enters the queue. A frame that the output poll expires because no sink took it is dropped as `late`. A frame that the sink took and the presenter then refused has both records, `video_presented` and `video_dropped` with the reason `refused`, and counts as dropped |
| R4 | `audio_rendered` is written for each device read that carried media, with the media time of its first frame. Two consecutive spans of a generation are contiguous unless an `audio_silence` or `audio_skipped` record lies between them. A read that crosses from media into silence, or from one ticket into the next, is written as one record for each part |
| R5 | Silence that the device played while the player was presenting is `audio_silence`: `underrun` when the port had no audio to give, `gap` when the port filled a hole in the stream with silence. Silence while the clock is held is not recorded |
| R6 | `clock` is written whenever the clock starts, stops, changes rate or jumps, including a jump that the clock makes by itself to follow the audio device |
| R7 | `player_state` is written for every `StateChanged` event, before the event is delivered |
| R8 | The stamp of a frame is read when its luma is readable without a copy, at the place where the frame is taken or dropped. A port whose frames are opaque there reads the stamp where it maps them, or leaves the value unknown. A run that needs stamps selects a decoder with readable frames |
| R9 | A recording site calls `Record` and nothing else: no lock, no allocation and no log line on the device thread |
| R10 | A record carries the ticket under which its frame or span was accepted, and is written before the output can use that frame or span. A site that selects under a lock records before it releases the lock, so the records of one thread are in the order of what that thread did |
| R11 | A recreated port player writes `port_attached` again, with the ticket that Umbra gave it. Tickets never restart, so a log has one ticket sequence however many players wrote it |

Umbra follows three rules of its own on the control sequence:

| | Rule |
|-|------|
| V1 | `media_event` is written when an element event is delivered to the embedder, with the `currentTime` that the event carries. An event that was queued and then discarded by a new load was never seen and leaves no record |
| V2 | `seek` is written when a seek is sent to the port, with the new ticket, the mode, the position that was asked for and the position that was sent. The seek that follows the recreation of a port player is written like any other |
| V3 | For tracks with known renditions, Umbra writes `rendition` when it sends the first sample for each presentation ticket and when the rendition changes. If a splice recalls samples already sent to the port, its first replacement sample starts a new record. Each frame uses the last matching rendition that precedes its `video_presented` line, as defined by C14 |
| V4 | Umbra drains the log on a timer of the player's sequence, every 100 ms for as long as the player exists, whatever the playback state. It drains a last time when the player is destroyed, after the port player is gone, so that no producer is still writing |

## The log

`EvidenceLog` is a bounded queue with many producers and one consumer. Its default capacity is 4096 records, about
20 seconds of a 60 frames per second stream with audio, and Umbra drains it every 100 ms (V4). The drain does not
ride on `timeupdate`, which stops while the element is paused, seeking or ended: a storm of seeks writes records
with no `timeupdate` between them.

| | Invariant | Test (`EvidenceLogTest`) |
|-|-----------|--------------------------|
| L1 | A record without a time is stamped on entry, and a time that the producer measured is kept | `StampsARecordThatHasNoTime`, `KeepsATimeThatTheProducerMeasured` |
| L6 | A producer reads the log's clock to place an instant that it measured itself | `AProducerPlacesAnInstantItMeasuredOnTheLogsClock` |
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

The stamped conformance clips, their `evidence/<id>.expect.json` expectations and the read-back (`frame_stamp_tool`
and `tools/conformance/verify_stamps.py`) are described in the [conformance README](../../test/conformance/README.md#stamped-clips).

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
| `audio_rendered` | `track`, `pts_us`, `duration_us`, `frames`, `sample_rate` |
| `audio_silence` | `track`, `pts_us`, `frames`, `sample_rate`, `reason` (`underrun`, `gap`) |
| `audio_skipped` | `track`, `pts_us`, `frames`, `sample_rate` |
| `audio_latency` | `track`, `latency_us` |
| `media_event` | `event`, `current_time_us` |
| `seek` | `mode` (`accurate`, `fast`), `target_us`, `resolved_us` |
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
| C0 | The log has a header with a known schema, no `lost` record, and `port_attached` when port records are required. A log whose producer is `web` writes no `port_attached` and is not held to it | | Every run |
| C1 | In a generation, the stamps of presented frames increase, and presented and dropped frames together cover every frame from the first to the last exactly once. A refused frame counts once, as dropped | Stamps | #104, #99 |
| C2 | The frame count from the first generation to `ended` equals the expectation, less the allowed drops | Stamps or `pts_us` | #99 |
| C3 | After an accurate seek, the first presented frame of the new ticket is the frame whose interval contains `target_us`. After a fast seek it is the frame at `resolved_us`, which is a key frame at most one group of pictures from `target_us`. A seek that a later seek replaced before any frame may present none; the last seek of a run must present one. In a browser log, frames painted before `seeked` do not count, and every frame painted after it must be at or after the target, but for the old frames that `allow.old_frames_after_seeked` admits | Stamps, `seek`, `media_event` | #91 |
| C4 | Among the records of one kind, of `video_presented` and of `audio_rendered`, the ticket never decreases. No frame or span of a ticket below `K` has a time after the first `player_state` record of ticket `K` | | #91 (no stale frame) |
| C5 | The presentation time of a frame agrees with its stamp: `pts_us` is the frame index times the frame duration plus the stream's offset, within half a frame | Stamps | #110, #115 |
| C6 | Each frame was taken while the clock was inside its interval, within the lateness that the expectation allows | `clock_us` | #90 |
| C7 | Audio spans of a generation are contiguous within one sample, with no `audio_silence` or `audio_skipped` beyond what is allowed. A jump of the audio timeline that the port neither filled nor trimmed fails | | #90 |
| C8 | After an accurate seek, the first audio span starts within one sample of the target | `seek` | #91 |
| C9 | For each presented frame, the audio position at that instant, taken from the spans and the latency, is within the thresholds of ADR-0024 | Audio and video | #90, #92, #104 |
| C10 | `player_state` follows the grammar of the [presentation flow](presentation-flow.md), `seeking` is followed by `seeked`, `ended` comes once, and nothing is presented after it | | #90 |
| C11 | `waiting` that interrupts progressing playback occurs at most as often as allowed | `media_event` | #104 |
| C12 | `current_time_us` never decreases between two seeks | `media_event` | #90 |
| C13 | While presenting, the media clock advances at the rate of the last `clock` record against monotonic time, within a tolerance | `clock` | #99, #92 |
| C14 | The stream number of each presented frame is the one that the `rendition` records of its ticket give for its media time (V3) | Stamps, `rendition` | #104 |
| C15 | The first presented frame of a manually selected video rendition reaches the same ticket within the configured time | Stamps, `media_event`, `rendition` | #980 |
| C16 | The first confirmed tone signature of a manually selected audio rendition reaches the sink on the same ticket within the configured time | SDL PCM capture, `audio_rendered`, `media_event`, `rendition` | #980 |

C9 measures synchronisation at the last software hop. It does not replace the capture of real outputs that
ADR-0021 requires for a claim about a route.

C4 has two parts because records of different threads interleave. Each kind named there has one writer thread, so
its own order is exact (R10, L2). The control sequence writes `player_state` for a new ticket only after the port
decoded media for it, which is far longer than one `Record` call, so an old frame after that record is a stale
frame and not an interleaving.

### How the video rules read a log

The video rules live in `tools/evidence/rules_video.py` and share the reader of frames in
`tools/evidence/video_log.py`. They apply these readings, so that a log means the same to every rule.

- **Track.** The rules read `video.track`, or the only track that has video records. A log with video records of
  several tracks and no `video.track` leaves the rules not evaluated.
- **Order.** Records of different threads can interleave, so the rules sort the video records by `t` with a stable
  sort. C4 reads the lines in file order for its per-kind ticket order, because each kind has one writer thread.
- **One frame, two records.** A `video_dropped` record with the reason `refused` joins the `video_presented` record
  of the same ticket and `pts_us` that precedes it. The pair is one frame that was taken and then dropped.
- **Stamps.** A frame whose record carries `stream` and `frame` has a stamp. A rule that needs stamps is not
  evaluated when no frame has one. When some frames have one, a frame without it fails C1 and C3 and is skipped by
  C5, because a frame that cannot be named cannot be shown to appear exactly once.
- **C1** checks each generation on its own. It fails on a frame that is accounted for twice, a missing frame between
  two recorded frames, a presented frame whose index is lower than that of an earlier presented frame, and a stream
  that the expectation does not list when it lists any. The frame index orders frames of all streams of one
  generation, because a switch of rendition continues the same frame numbers. A gap between two presented frames
  that both carry `presented_frames` is not missing as far as the counter grew between them, less one: the platform
  composited those frames and the producer's callback did not see them. A dropped frame, or a record without the
  counter, gets no such allowance.
- **C2** counts presented and dropped frames, with a refused frame once. It requires the log to reach
  `end_of_stream` or `ended`. It is not evaluated for a run with a `seek` record or with `ends` set to false.
- **C3** takes the first `video_presented` record of the ticket of each `seek` record, including a frame that the
  presenter then refused, and names the frame from its stamp. An accurate seek wants the frame whose interval holds
  `target_us`, and the target is limited to the frames of the clip. A fast seek wants the frame at `resolved_us`,
  which must be a multiple of `key_frame_interval` and at most one group of pictures from `target_us`. A seek that
  a later seek replaced may present nothing, and the last seek must present a frame. After an accurate seek, the
  first frame may follow the one at the target by as many frames as `presented_frames` grew between the last
  presented record before it and the frame itself, less one: a browser can composite a frame that its callback never
  reports. The allowance never admits a frame before the target, and a fast seek has none. `allow.replaced_seeks`
  bounds the seeks that a later seek replaced before they presented, and the message counts the seeks that did, so
  that a test of 200 seeks which waits too little cannot pass with a handful of them checked. In a log with
  `seeking` media events, which a browser recorder writes, C3 counts only the frames of the ticket painted at or
  after the first `seeked` event between the seek and the next one, because WebKit keeps compositing the old frame
  while it seeks. The first of those frames is checked as above, and after an accurate seek every later one must also
  be at or after the frame at the target. A seek with no `seeked` before the next seek counts as replaced.
  `allow.old_frames_after_seeked` takes up to that many frames off the front of those frames when they continue,
  frame by frame, the last frame presented under an earlier ticket: the frames an engine still held for the old
  position. Every other frame is checked as before, and the message counts the frames that did not count.
- **C4** reports an old ticket after a newer one among the records of one kind, and a `video_presented` or
  `audio_rendered` record that comes strictly after the first `player_state` record of a newer ticket.
- **C5** compares `pts_us` with `first_pts_us` plus the frame index times the frame duration, with exact fractions.
  A difference of half a frame passes.
- **C6** compares `clock_us` with `pts_us` for every `video_presented` record, including a refused frame. A frame
  taken before its time fails, and so does one that is later than `allow.lateness_us`, or one frame duration.
- **C14** reads the log lines before each `video_presented` record. It takes the last `rendition` on the same
  ticket and track with a known `pts_us` at or before the frame's media time. It compares the rendition's
  `index` with `video.streams[n].rendition` for the stream of the stamp. A
  stream without a rendition in the expectation fails, and a frame with no earlier `rendition` record of its ticket
  fails.
- **C15** starts the monotonic timer at the first `timeupdate` that meets the scenario's position condition.
  `lux-cli` logs this event before it dispatches the selection, so the measured latency includes dispatch time.
  The previous presentation must carry a stamp, and the selected rendition must first appear after that
  trigger. The checker excludes refused frames. The first presentation must also match a `rendition` record
  written after the trigger for its ticket and track at its media time. Use C1, C2, C7, and C11 alongside C15 to
  check continuity and stalls.
  The checker regression uses a [recorded excerpt](../../tools/evidence/testdata/manual-video-switch-without-restart.jsonl)
  from the same scenario with the immediate video restart turned off. The sink kept presenting the old
  rendition through the deadline and final frame.

### How the audio and element rules read a log

C16 uses the stereo tones encoded in the two-language DASH fixture to identify the language at the audio sink.
The evidence harness runs SDL's disk driver for this scenario and saves `audio.f32le` with the log. The capture is
48 kHz little-endian float stereo in blocks of 1,024 frames. The checker uses the first non-silent device block to
align PCM with the first `audio_rendered` span. It checks both channels in 10 ms windows and fails if two consecutive
PCM frames within the rendered audio are silent in both channels. The selected pair must
appear in three consecutive windows after the selection trigger, with a matching rendition splice on the same
track and ticket. The deadline uses the monotonic time of the last confirming span plus one device block.
C7 checks audio continuity. C1, C2, and C11 check continuous video through to normal completion with no waits.
To replay the audio identity check, pass `--audio-capture audio.f32le` to `tools/evidence/check.py` alongside the
run's log and expectation.

The scheduled and manually dispatched Linux evidence sweep requires passing CTest results for the two HLS
quality-switch scenarios and the DASH audio-switch scenario. The evidence report check fails if the installed
FFprobe lacks the DASH demuxer and CMake omits the audio-switch test.

The audio rules live in `tools/evidence/rules_audio.py` and share the reader in `tools/evidence/audio_log.py`. The
element and clock rules live in `tools/evidence/rules_element.py`.

- **Audio track.** The rules read `audio.track`, or the only track that has audio records. Audio records of several
  tracks and no `audio.track` leave C7 to C9 not evaluated, and so does a log with no `audio_rendered` record.
- **Order.** The rules sort records by `t` with a stable sort. A generation is the ticket, and a span is joined only
  to the span before it in its own generation.
- **Timed spans.** A span with no `pts_us`, `duration_us` or `sample_rate` cannot be placed. It breaks the chain of
  C7 and the next span has no predecessor. C8 fails on an untimed first span.
- **C7** compares the end of a span, `pts_us` plus `duration_us`, with the start of the next span of the same
  ticket. The duration is media time, so the comparison holds at playback rates other than 1, where the frames of a
  span and its duration differ. A difference of more than one sample, `1 / sample_rate`, is a jump. A jump is
  explained when an `audio_silence` record of the ticket lies between the two spans in time, or when an
  `audio_skipped` record of the ticket has a `pts_us` between the end of the first span and the start of the second,
  one sample either side. An explained jump is not a failure, but its frames count: all silent frames against
  `allow.silent_frames`, and the skipped frames against `allow.skipped_audio_frames`. A skip of a ticket that a
  `seek` record started, before the first span of that ticket, belongs to the seek and is not counted.
- **C8** takes the first span of the ticket of each accurate seek and compares its `pts_us` with `target_us`. A fast
  seek is not checked. A seek that a later seek replaced may render no audio, and the last seek must render some.
  `allow.replaced_seeks` bounds how many may, and the message counts the seeks that did render audio, so a test of
  200 seeks that waits too little cannot pass with a handful of them checked.
- **C9** places each presented frame on the audio timeline. The span that covers the frame's `t` is the last span of
  the frame's ticket that started at or before `t` and has not yet played for its wall duration, `frames` over
  `sample_rate`. The position handed to the device at `t` is the span's `pts_us` plus the time since the span
  started, at the span's own rate, which is `duration_us` over that wall duration. The position heard is that
  position minus the last `audio_latency` record at or before `t`, in media time at the same rate. The offset is the
  heard position minus the frame's `pts_us`, divided by the rate, so it is wall-clock time as ADR-0024 defines it: a
  positive offset means audio leads, a negative one means audio is late. A frame that no span covers, that has no
  latency record before it or that has no `pts_us` is not measured. The rule fails when any measured frame is
  outside `allow.av_offset_us`, bounds included, and names every such frame. Its message reports the number of
  frames measured and the median, the 95th percentile (nearest rank), the minimum and the maximum offset in
  microseconds. It is not evaluated without audio, video or any latency record.
- **C10** reads `player_state` records of each ticket with the port machine of the presentation flow page. A
  generation starts prerolling. `ready` follows prerolling or presenting, `presenting` follows `ready`, and
  `starved` follows `presenting` and returns to prerolling. A track-level `end_of_stream` is allowed in any phase,
  once for each track, and leaves the phase alone, because the other track can still starve. The track-less
  `end_of_stream` ends the generation: nothing follows it. For the element, `seeked` needs a `seeking` before it, a
  `seeking` that no later `seeking` replaced needs a `seeked`, and `ended` does not repeat until a `seeking`,
  `emptied` or `loadstart` event or a `seek` record. A `video_presented` record after `ended`, or after the
  track-less `end_of_stream`, and before the next of those events or records, fails. With `ends` true the log must
  reach `ended`; a log with no `media_event` record reaches it with the track-less `end_of_stream`.
- **C11** counts the `media_event` records named `waiting` that interrupt progressing playback, which is rebuffering.
  It reads the events in time order and remembers the last of `playing`, `seeking`, `play` and `emptied`. A `waiting`
  counts only when that event is `playing`. HTML requires a `waiting` after `play` and before the first `playing`
  when the element has less than `HAVE_FUTURE_DATA`, and after `seeking` and before `seeked` when a seek lowers the
  ready state, so those are start and seek waits and do not count. A `waiting` after a `playing` that followed a
  `seeked` counts. The message reports how many start and seek waits were skipped. It is not evaluated for a log
  with no `media_event` record.
- **C12** reads `current_time_us` of `media_event` records in time order, and a decrease fails. A `seek` record and
  the events `seeking`, `emptied` and `loadstart` start a new run of positions, because a seek or a new load moves
  `currentTime` and the event can come before or after the record. A fast seek whose `resolved_us` is below its
  `target_us` may move `currentTime` back once from the target to a position at or after the resolved key frame.
  Both `seeking` and `progress` can carry the target while the source scans. The next event of another type or at
  a different position ends this allowance.
- **C13** takes the `clock` records of each ticket, in time order. A record with a positive `rate_millionths` opens a
  stretch of presenting and the next `clock` record, a held clock or the end of the ticket's records closes it. The
  stretch is every `clock`, `video_presented` and `player_state` record in it that carries `clock_us`. The slope of a
  least-squares line of `clock_us` against `t` is the rate of the clock, and it must lie within
  `allow.clock_rate_ppm` of the rate of the opening record. The records of different threads read the clock a few
  microseconds apart, so a stretch with fewer than two readings or less than one second between the first and last is
  not measured, and the rule is not evaluated when no stretch is. A held clock is never measured.

### The checker

```sh
python3 tools/evidence/check.py --log run.jsonl --expect clip.expect.json [--report report.json]
```

- It prints one line per rule, `C1 passed (required): every frame once and in order`, and a last line
  `evidence: passed` or `evidence: failed`.
- **Exit status.** 0 when every required rule passed, 1 when one failed or was not evaluated, 2 for a usage error
  or an invalid expectation. A log that is missing, truncated or not JSON is a failed check with C0 failed, not a
  usage error: a player that crashed must fail the test that reads its log.
- **Only required rules decide the result.** The others are evaluated when they can be and reported. C0 is always
  required.
- `--report` writes the same outcome as JSON: `schema`, `result`, and for each rule `id`, `title`, `required`,
  `status`, `message` and the `lines` of the log that the message is about.
- **Reading.** The first line must be a header with `"schema": 1`. A known integer field that is not an integer, a
  known kind without `t` and a second header make the log unreadable. Unknown kinds and unknown fields are kept and
  ignored.
- **Rules are modules.** `tools/evidence/evidence.py` holds the model: the reader, the expectation, the table of
  rules and the verdict. `check.py` loads every `rules_*.py` beside it and takes the checks from its `CHECKS`
  table, which maps a rule to a function of the log and the expectation that returns `passed`, `failed` or
  `not_evaluated`. A rule that no module checks is not evaluated, so requiring it fails.

### Expectation

An expectation is a JSON object. An unknown field, an unknown rule and a value of the wrong type are refused,
because an expectation that is misread could let a run pass.

| Field | Meaning | Default |
|-------|---------|---------|
| `schema` | 1 | Required |
| `require` | The rules that decide the result, by identifier | Required |
| `ends` | The run plays to `ended` | `true` |
| `clock_rate_millionths` | The positive rate every running clock anchor must report in a fixed-rate run (C13). A value of 500000 means half speed. | Follow the rate of each anchor |
| `video.frame_rate` | A pair, numerator and denominator | Required with `video` |
| `video.frames` | Frames in each stream of the clip | Required with `video` |
| `video.track` | The track that the video rules read | The only video track in the log |
| `video.key_frame_interval` | Frames between key frames, for a fast seek in C3 | None: C3 is not evaluated for fast seeks |
| `video.streams` | An object keyed by stream number. `first_pts_us` is the presentation time of frame 0 (C5), `rendition` the index that `rendition` records use for this stream (C14) | Every stream starts at 0 and C14 is not evaluated |
| `video_switch` | A single position-triggered manual video selection. `position_us` is the scenario trigger, `rendition` the selected index, and `max_latency_us` the maximum elapsed time on the monotonic clock (C15) | C15 is not evaluated |
| `audio_switch` | A single position-triggered manual audio selection. `position_us`, `rendition` and `max_latency_us` have the same meanings as for video. `initial_hz` and `selected_hz` give the left and right tone frequencies before and after switching (C16) | C16 is not evaluated |
| `audio.track` | The track that the audio rules read. Naming `audio` at all states that the run has audio | The only audio track in the log |
| `allow.dropped_frames` | Frames that may be dropped (C1, C2) | 0 |
| `allow.waiting_events` | `waiting` events that may occur (C11) | 0 |
| `allow.silent_frames` | Audio frames of `audio_silence` that may occur (C7) | 0 |
| `allow.skipped_audio_frames` | Audio frames of `audio_skipped` that may occur outside a seek (C7) | 0 |
| `allow.replaced_seeks` | Seeks that a later seek may replace before they present a frame (C3) or, for accurate seeks, render audio (C8) | Any number |
| `allow.old_frames_after_seeked` | Frames of the old position that a browser may paint after `seeked` before the first frame of a seek (C3) | 0 |
| `allow.lateness_us` | How late a frame may be taken (C6) | One frame duration |
| `allow.clock_rate_ppm` | Tolerance of the clock rate against monotonic time (C13) | 2000 |
| `allow.av_offset_us` | The lowest and highest offset of audio against video (C9) | −60000 and 40000, the failure bounds of ADR-0024 |

`tools/evidence/testdata/expectation.json` is an example expectation.

### Scenario

A scenario is the list of steps that a runner applies to a player through its public API, so that a run with
seeks or rate changes is reproducible. `lux-cli --scenario <path>` and the browser harness read the same file.

```json
{"schema": 1, "steps": [
  {"after": {"event": "playing"}, "do": "seek", "target_us": 5000000, "mode": "accurate"},
  {"after": {"event": "seeked"}, "do": "rate", "rate": 2.0},
  {"after": {"ms": 500}, "do": "pause"},
  {"do": "play"},
  {"after": {"position_us": 8000000}, "do": "quit"}
]}
```

- Steps run in order. A step waits for its `after` condition, counted from the moment the previous step ran, and a
  step without `after` runs at once.
- **Conditions.** `event` is the next occurrence of that element event, `ms` a time on the monotonic clock and
  `position_us` the first `timeupdate` at or beyond that `currentTime`.
- **Actions.** `play`, `pause`, `seek` (`target_us`, `mode` of `accurate` or `fast`, and `from` of `zero` or
  `seekable_start`), `seek_to_live`, `rate` (`rate`), `select_audio` (`index`), `select_quality` (`index`, or
  `"auto"`), `theme` (`id`) and `quit`.
- A `seek` with `from` set to `seekable_start` adds `target_us` to the start of the first `seekable` range when the
  step runs, so a live scenario can seek into a window that moves; with no seekable range the step fails. `from`
  defaults to `zero`. `seek_to_live` calls `seekToLive()` and fails on a presentation that is not live.
- A runner refuses a scenario with an unknown field, condition or action before it starts, and a run whose
  scenario did not reach its last step fails. A reader of logs ignores what it does not know; a runner must not,
  because a skipped step would let a test pass.
- The scenario needs no entry in the log: seeks, rate changes and rendition changes are records already.
- `theme` writes `ui.theme.id`. A windowed `lux-cli` run writes a `theme` record when the window starts and again
  each time the drawn theme or layout changes, so a theme that the window cannot open adds no record.
- A step's condition counts from the moment the previous step ran. For the first step it counts from the call
  that loads the source, so `loadedmetadata` can be a first condition. An event that arrives while an earlier
  step is still waiting is not counted for a later one.
- `select_audio` and `select_quality` take a position in the lists that `audioTracks` and `videoTracks` return
  when the step runs. A position that does not exist, or a call that the player refuses, fails the run at that step,
  as does a seek or a rate the player refuses.
- `quit` must be the last step, because no step after it could run.
- A run without `quit` ends when playback ends. If steps are left, the run fails and names the first one.
- A `ms` condition makes the instant of a step depend on the machine. Rules never compare against that instant:
  they read the `seek` and `clock` records that the step caused.

## Producers

| Producer | Port records | Element records | Stamp |
|----------|--------------|-----------------|-------|
| Reference player (desktop, and every port built on it) | At the frame queue, the audio ring and the presentation controller ([below](#the-reference-player)) | Umbra | Luma of the decoded frame |
| Web | `requestVideoFrameCallback` gives `video_presented` with `presented_frames`; `getVideoPlaybackQuality` gives the dropped count | The element's events, written by the harness | A canvas reading of the quarter |
| Fake port | Scripted, for the conformance suite and Umbra's tests | Umbra | A value given by the test |

### The reference player

The reference player is the producer for the desktop port and for every port built on it. Each record has one
site, and the site holds what the record needs.

| Record | Site | Thread | What the site holds |
|--------|------|--------|---------------------|
| `port_attached` | `CreateReferencePlayer` | Control | The initial ticket |
| `video_presented` | The frame queue, when the sink wins a due frame | Sink | The frame, and with each queued frame its ticket. The queue is given the track, the clock and the recorder when it is built |
| `video_dropped`, `late` | The frame queue: frames that the selector passes over for a later one, and frames that the output poll expires | Sink, control | The same |
| `video_dropped`, `refused` | The frame queue, when the sink hands back a frame that its presenter refused, with `VideoFrameSource::OnFrameRefused` | Sink | The frame that the sink took, and the ticket it was queued under |
| `video_displayed` | A presenter that reports present feedback | Presenter | The display instant, placed on the log's clock with `NowNs` |
| `audio_rendered`, `audio_silence` | The audio ring, in the read that the device makes | Audio device | Each segment of the ring carries its ticket and whether it is silence that filled a gap. The ring is given the track and the sample rate when it is built |
| `audio_skipped` | Where decoded audio is trimmed or skipped before it is staged (`StageAudio`) | Control | The buffer and the ticket |
| `audio_latency` | Where the player feeds the latency of the route to the clock, when the value changes | Control | The latency |
| `clock` | Where the player starts, stops, resets or re-rates the clock, and where an audio update reports that the clock jumped | Control | The clock and the ticket |
| `player_state` | Where a presentation decision is applied, before the event is posted | Control | The state, the track and the clock |

- **The frame queue records only what it won.** The sink and the output poll both advance the tail of the queue with
  a compare-and-swap, and a consumer writes its records after its swap succeeded, so a frame that both consumers
  reached ends as one record. Each queued frame carries its ticket, so a frame that the sink took before a seek keeps
  that ticket in every record about it, a refusal included. The queue reads the clock and the stamp only when a
  recorder is present. A frame that the selector passes over, because a later frame is due, is dropped as `late`
  even when it was within the lateness threshold, so presented and dropped frames cover every frame that left the
  queue. The `frames.dropped` statistic still counts only the frames that were late.
- **The clock records its changes.** `clock` is written where the player starts or stops the clock, where it changes
  the rate, where a seek resets it, where an audio stall holds it and where it resumes, and where
  `MediaClock::UpdateAudio` reports that it jumped. `rate_millionths` is zero while the clock is held, whatever the
  rate that was asked for. A jump where the clock waits for audio to catch up is recorded with the rate of the clock,
  because the clock gives no sign when the wait ends.
- **The device thread reads no shared state.** The ticket of a span comes from the segment that the read
  consumed, not from a variable that a seek changes, so a read that raced with a seek still carries the ticket of
  the audio it gave out.
- **The ring records one part for each segment a read crosses.** A read is written as an `audio_rendered` record for
  each run of frames that came from one segment, so a read that crosses from one ticket into the next, or from media
  into silence that the continuity planner inserted, gives one record for each part. Parts of one ticket are not
  merged, so a jump between two segments stays visible to the checker. The media duration of a part is its frames
  times the segment's media time per frame, which makes spans contiguous at playback rates other than 1. A segment
  of untimed audio gives a span with an unknown time.
- **Underruns are recorded only when they are due.** A read that the ring could not fill while it is not paused gives
  one `audio_silence` record with `underrun` for the missing frames, placed where the audio was due. The player
  turns underrun recording off while it holds the clock for starvation, and once a track has ended and its staged
  audio is in the ring, so the silence after the last frame of a clip is not an underrun. A paused ring records no
  silence, and the frames of its fade-out are rendered audio.
- **Trimming is recorded where it is decided.** `StageAudio` writes `audio_skipped` for the frames that the continuity
  planner removes from a decoded buffer (before the seek position, or overlapping what was already staged), with the
  buffer's own first time and the ticket of the generation.
- **The route latency is recorded when it is learned and when it moves.** `audio_latency` is written by the first
  value that reaches the clock and again whenever the value differs from the last recorded one by more than one
  millisecond, the threshold at which the clock slews its own offset.
- **A headless port presents.** Its sink takes due frames on a timer at 60 Hz against the media clock, as a display
  would. A sink that never takes a frame leaves every frame to the output poll, which expires it as `late`: such a
  run shows nothing about frame selection, and its log would report every frame as dropped.
- **A capture sink is a sink.** It takes frames and reads audio through the same queue and ring, so its run is
  recorded like any other.
- **`skipped_to_keyframe`** is written by a port that skips ahead when video falls far behind the clock, as ADR-0024
  describes. The reference player does not skip yet, so it never writes it.
- **`video_displayed`** needs a presenter with present feedback. The native Metal presenter of ADR-0050 is the first
  one; the SDL_GPU presenter reports none, and its runs have no such record.

### Umbra

| Record | Site | Notes |
|--------|------|-------|
| `media_event` | Where the player maps a queued event to its public type and calls the listeners | Track-list events pass through the same place |
| `seek` | Where the state machine sends a seek to the port, after it resolved the position | The deferred seek of a start position and the seek after a recreation pass through the same place |
| `rendition` | The state machine before it sends samples to the port, using the adaptive source’s segment provenance | The sample store retains provenance alongside accepted samples, so a buffered seek records it again under the new presentation ticket. A track replacement keeps provenance from the accepted splice onwards. The record uses the rebased presentation time and the rendition’s index in its published list (`videoTracks` or `audioTracks`). For an audio-only HLS master variant, `track` identifies the audio output and `index` identifies the variant in `videoTracks`. The bit rate is 0 when the manifest declares none. Progressive media and audio multiplexed into a video segment carry no rendition provenance |

When the embedder supplies a sink, Umbra creates the `EvidenceLog` and owns its drain (V4). The state machine
uses the recorder and passes it to the port. The first task of the drain writes the header line, so the header is
the first call of the sink. The sink is called only from the drain's tasks and from the destructor of the player,
both on the player's sequence, and never after the destructor returns. The log is declared before the state
machine, so that it outlives the port player that writes to it; the last drain follows the destruction of the state
machine.

### Other producers

A producer that is not Umbra writes the lines itself and is held to the same bytes: the golden log
`tools/evidence/testdata/golden_log.jsonl` holds one coherent session with every kind.
`EvidenceGoldenTest.TheWriterProducesTheGoldenLogByteForByte` fixes Umbra's writer to it, the checker's tests read
it, and the browser producer's tests compare their lines with it.

### The browser producer

`web/evidence.mjs` is a module for tests and for the demo's diagnostics. It is not part of the published player
bundle, and nothing imports it. `createEvidenceRecorder(video)` adds the listeners and one
`requestVideoFrameCallback` and returns `lines()` and `stop()`. A recorder is created for one element and one run:
without a recorder the element carries no listener and no callback, and `stop()` removes all of them.

| Record | Written | Fields |
|--------|---------|--------|
| Header | The first call of `lines()` | `producer` is `web` |
| `video_presented` | Each `requestVideoFrameCallback`, which the recorder renews at once | `t` from `expectedDisplayTime` on the page's monotonic clock in nanoseconds, `ticket`, `pts_us` from `mediaTime`, `stream` and `frame` when the stamp reads, `presented_frames` from the callback |
| `media_event` | `loadstart`, `durationchange`, `loadedmetadata`, `loadeddata`, `canplay`, `canplaythrough`, `play`, `playing`, `pause`, `waiting`, `seeking`, `seeked`, `ended`, `emptied`, `stalled`, `suspend`, `ratechange`, `timeupdate` and `error` | `event`, `current_time_us` |
| `seek` | `seeking`, before the `media_event` of the same event | `ticket` (the new one), `mode` of `accurate`, `target_us` from `currentTime` |
| `lost` | The next `lines()` after the bound was reached | `count` |

- **Ticket.** The recorder starts at ticket 1 and adds one at every `seeking` event. A frame carries the ticket that
  was current when the browser composited it, which it takes from `presentationTime` and compares with the time of
  each `seeking` event. A callback that runs after a seek therefore still files the last frame of the old position
  under the old ticket. A missing or negative `presentationTime` uses the ticket current when the callback ran.
  A missing or negative `expectedDisplayTime` uses the callback time for `t`.
- **An old frame after `seeked`.** WebKit's GStreamer ports sometimes dispatch `seeked` while the last frame of the
  old position is still on screen, and then paint the next frame of the old position just before the frame at the
  target. The recorder files that frame as it was painted: under the new ticket, after `seeked`. It cannot do
  better. Those ports report the time a callback is serviced as `presentationTime`, and they refuse a `VideoFrame`
  of the element while it seeks. A test for those ports allows the frame with `allow.old_frames_after_seeked`. On a
  hosted Linux runner a backward seek from playback had `seeked` early in 19 of 150 runs and the old frame after it
  in 2.
- **Bound.** `lines()` returns what was written since the last call. The recorder keeps 4096 lines between calls,
  refuses the rest and reports the number in one `lost` line, so C0 fails for a run that read too late.
- **No port records.** A browser cannot observe the port, so the recorder writes no `port_attached`,
  `player_state`, `clock` or audio record. Rules that need them are not evaluated, and C0 does not ask for
  `port_attached` of a log whose producer is `web`. `seek` is always `accurate`, because the element does not tell
  an accurate seek from `fastSeek`, and it has no `resolved_us`.
- **Stamp.** The recorder draws the top-left quarter of the element to a 128 by 128 canvas and reads it with
  `readQuarterStamp` of `web/frame_stamp.mjs`, which applies the reading of [Frame stamp](#frame-stamp) to a quarter
  that is already cut out. `readFrameStamp` in the same module reads a full luma plane exactly as the C++ reader
  does. The cut is made by drawing the whole picture at twice the canvas size and letting the canvas clip it, because
  WebKit ignores the source rectangle of `drawImage` for a `VideoFrame` and would draw the whole frame into the
  canvas. A frame below 64 by 64 has no stamp. Where the browser has `VideoFrame`, the recorder captures the element's
  current frame first and draws that capture, and it writes no record when the capture's timestamp is more than a
  millisecond from the callback's `mediaTime`. A callback that runs late finds a newer frame than the one it
  describes, and a stamp read from that frame would be logged against the wrong time. The WebKit seek tests use
  `drawVideoElement` because drawing the capture can yield blank pixels. The reader still checks the capture timestamp.
- **Canvas frames.** A player on the WebCodecs path draws to a canvas, so the element has no
  `requestVideoFrameCallback`. A test passes the player as the recorder's target, so the listeners and the seek
  tickets follow the player's events, and calls `recordDrawnFrame(frame)` with each `VideoFrame` that the presenter
  draws. The record takes `pts_us` from the frame's timestamp, reads the stamp from a clone of the frame through
  `readFrameStamp`, and counts the drawn frames in `presented_frames`. The recorder cannot see the frames that the
  reference player drops, because they never reach the canvas, so a test of that path does not require C1.
- **Frames the callback misses.** A browser calls the callback at most once for each rendering step, so a frame that
  was composited between two steps is never reported. `presented_frames` counts every frame that was composited,
  and C1 and C3 use its growth to tell a missed callback from a missing frame. A callback whose frame was replaced
  before it read the stamp is handled the same way, because it writes no record.

`web/evidence.test.mjs` compares the lines with the golden log byte for byte and covers the ticket, the bound, the
listeners and the canvas reader. `web/frame_stamp.test.mjs` and
`FrameStampTest.ReadsEveryFrameThatTheBrowserReaderIsCheckedAgainst` read the same frames, exported by
`test/fixtures/web/stamped/generate.sh` from a stamped clip: full size, half size and without a stamp.
`tools/site/scripts/mse-playback.browser.test.mjs` plays the stamped clip through the WebAssembly engine in Chromium,
seeks backwards and forwards, and runs the checker with C0, C1, C3 and C5 required.
`tools/site/scripts/player-element-engine.browser.test.mjs` plays the same clip on the WebCodecs path through
`<lux-player>`, records the drawn frames with `recordDrawnFrame`, and requires C0, C3, C4, C5 and C12.

### Reference player tests

| | Invariant | Test (`ReferenceEvidenceTest`) |
|-|-----------|--------------------------------|
| P1 | `port_attached` is the first record, once, with the initial ticket and `kApiVersion` | `TheFirstRecordAnnouncesThePortWithItsTicket` |
| P2 | A frame that the sink takes, a frame that the selector passes over and a frame that the poll expires each leave one record with ticket, track, presentation time, duration, clock and stamp; the sink and the poll write after their own swap, so records of frames that left the queue on different threads may interleave | `EveryFrameTheSinkTakesOrLosesLeavesOneRecord`, `ASupersededFrameThatWasNotLateIsStillDropped` |
| P3 | A frame whose pixels hold no stamp has an unknown value | `AFrameWithoutAReadableStampHasAnUnknownValue` |
| P4 | A refused frame has `video_presented` and then `video_dropped` with `refused`, under the ticket it was queued under | `ARefusedFrameHasBothRecords` |
| P5 | Frames before the seek position, and frames that a seek flushes, leave no record, and control records after a seek carry the new ticket | `ASeekLeavesNoRecordForTheFramesItDiscards` |
| P6 | A sink and a poll that compete for the same frames leave exactly one record for each, under ThreadSanitizer too | `ASinkAndThePollNeverRecordTheSameFrameTwice` |
| P7 | Every `StateChanged` event has a `player_state` record written before it, with the same state, track and ticket | `EveryStateEventHasARecordWrittenBeforeIt`, `EndOfStreamIsRecordedForEachTrackAndForThePlayer` |
| P8 | The clock is recorded at start, stop, rate change, seek reset, audio stall and resume, and resynchronisation jump | `TheClockIsRecordedWhenItStartsStopsAndChangesRate`, `ASeekRecordsTheClockResetUnderTheNewTicket`, `AnAudioStallAndItsEndAreRecordedAsAHeldClock`, `AResynchronisationJumpOfTheClockIsRecorded` |
| P9 | A player without a recorder builds no record and accepts a refused frame | `ReferenceAudioPlayerTest.AnUnrecordedPlayerAcceptsARefusedFrame` |
| P10 | Device-sized reads give `audio_rendered` spans that are contiguous within one sample, with the track, ticket, frames and sample rate of the read; at a playback rate of 0.5 and of 2 the span lasts as long as the media it carries | `TheDevicesReadsAreRecordedAsContiguousAudioSpans`, `StretchedAudioEvidenceTest.ASpanLastsAsLongAsTheMediaItCarries`, `AudioRingTest.ReadsAreRecordedAsContiguousSpansOfTheirSegments`, `AudioRingTest.ASpanLastsAsLongAsTheMediaItCarries` |
| P11 | A read that drains a playing ring gives the media part and then `underrun` silence for the rest; a paused ring and a held clock give none | `ADrainedReadWhilePresentingRecordsAnUnderrun`, `SilenceWhileTheClockIsHeldForStarvationIsNotRecorded`, `AudioRingTest.AReadThatDrainsThePlayingRingRecordsAnUnderrun`, `AudioRingTest.ARingThatHoldsNoAudioRecordsNothingWhilePaused`, `AudioRingTest.TheFadeOutOfAPauseIsRenderedAudioWithoutSilence`, `AudioRingTest.UnderrunsAreNotRecordedWhileTheirRecordingIsOff` |
| P12 | Silence that the continuity planner inserts is `gap` silence with the frames of the gap, between contiguous spans | `AGapTheContinuityPlannerFillsIsRecordedAsSilence`, `AudioRingTest.SilenceTheContinuityPlannerInsertedIsRecordedAsAGap` |
| P13 | After a seek, spans before it keep the old ticket, `audio_skipped` reports the trimmed frames, and the first span of the new ticket starts at the position | `ASeekReportsTheAudioItTrimsAndStartsAtThePosition`, `ASeekPastAWholeBufferRecordsItAsSkipped`, `AudioRingTest.ClearedAudioLeavesNoRecordAndTheNextTicketStartsClean` |
| P14 | `audio_latency` is written once at start and again when the route's latency changes | `TheOutputLatencyIsRecordedAtStartAndWhenItChanges` |
| P15 | A device thread that reads while the control sequence seeks records each span under the ticket of its own audio, with no lock or allocation on the read path, under ThreadSanitizer too | `AReadRacingASeekRecordsTheTicketOfItsAudio`, `AudioRingTest.AReaderRacingClearsAndPushesRecordsEveryGenerationInOrder`, `AudioRendererAllocationTest.ARecordingRingReadsWithoutAllocating` |
| P16 | The renderer's zero-filled remainder is described by the ring, not by the renderer | `AudioRendererTest.ARecordedRingGivesSpansForWhatTheDeviceActuallyRead` |

`DesktopVideoSinkContract.AFrameThePresenterRefusesIsHandedBack`, `AFrameThatCannotBePreparedIsHandedBack` and
`AFrameThePresenterDropsWithoutAnErrorIsHandedBack` cover the refusal paths of the desktop sink; a presenter that
counts a drop and returns OK (no swapchain texture) is treated as a refusal.

## Status on main

| Part | State |
|------|-------|
| Record types, recorder interface and `PlayerConfig::evidence` | Done |
| `EvidenceLog`, the line writer and their tests | Done |
| Frame stamp word and pixel codec, with their tests | Done |
| The state machine hands the recorder to the port | Done |
| The checker's reader, expectation, rule table and C0; the golden log | Done |
| The reference player records video, states and the clock | Done |
| The reference player records audio | Done |
| The headless sink presents | Open (#958) |
| `PlayerOptions::evidence_sink`, `media_event`, `seek`, the drain and `lux-cli --evidence` | Done (#960) |
| Stamped clips | Open (#961) |
| Checker rules C1 to C6 and C14 | Done |
| Checker rules C7 to C13 | Done (#963) |
| `lux-cli --scenario` and `tools/evidence/make_seek_scenario.py` | Done (#964) |
| Seek evidence tests: 200 random accurate seeks while paused (C3), a storm of 100 seeks (C3, C4), and 200 random accurate seeks while playing to check audio onset (C8) on MP4, MPEG-TS and WebM. The three clips also exercise 100 random fast seeks (C3 with the key frame interval). MPEG-TS runs with both snap policies. | During playing seeks, the first presented frame can still follow the target (#1050). |
| The evidence test harness (`test/conformance/evidence_playback.py`, `lux_add_evidence_test`) and the play-through tests of the MP4, MPEG-TS, WebM, 60 frames per second and B-frame clips, with three negative tests | Done (#965); [how to add one](../../test/conformance/README.md#evidence-tests) |
| Accurate seek inside a stamped video frame and AAC packet (progressive MP4 and the two HLS ladders), requiring C3 and C8 | Tested; [scenario](../../test/conformance/scenarios/accurate-seek-mid-frame.json). Timing-dependent late drops remain open (#1050). |
| `rendition` records | Done (#966). Umbra records each rendition change under the active presentation ticket. Stamped DASH and HLS clips verify the displayed rendition at each switch. |
| The browser producer, with C0, C1, C3 and C5 on a stamped clip in Chromium | Done (#967) |
| Conformance suite for ports that record | Open (#968) |
| `video_displayed` | Open. Present feedback reaches the observer of the Metal presenter (#915); writing the record is open |
