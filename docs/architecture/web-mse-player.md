# Web MSE output path

`penumbra/web/mse` implements the Penumbra `Player` contract on top of Media Source Extensions. It is the engine
side of the MSE path chosen by [web output selection](web-output-selection.md). The code has no browser
dependency: every browser call goes through the `MediaSourceDriver` interface, so the whole state machine runs
on the host under GoogleTest with a fake driver and the fake clock. The [web port](web-port.md) supplies the real
driver, which wraps `MediaSource`, `ManagedMediaSource`, `SourceBuffer` and the `<video>` element, and the
`web/source_buffer_queue.mjs` queue underneath it. See [queueing web media buffers](web-source-buffer.md).

## Pieces

| Piece | Responsibility |
|-------|----------------|
| `CreateMsePlayer` | Validates the `PlayerConfig` (no text streams, no encrypted streams, every codec accepted by the driver) and returns a `Player`. |
| `MediaSourceDriver` | The browser seam: open one buffer per track, append, remove, change type, seek, rate, volume, end of stream. Results come back through `MediaSourceClient`, tagged with the seek epoch. |
| `FragmentMuxer` | Turns the samples of one grant into an initialisation segment and media segments for one track. |
| `CreateMp4FragmentMuxerFactory` | The fragmented MP4 muxer used for every codec that MSE accepts in `video/mp4` or `audio/mp4`. |

## Timeline

All buffers use `timestampOffset = -decode_bias` (default 10 s). The muxer writes `baseMediaDecodeTime` as
`dts + decode_bias`, so a stream whose first decode timestamp is below its first presentation timestamp (B-frames,
or a transport stream that starts at a negative value) never needs a negative decode time, and the media time
reported by the element equals the Umbra media time. `MuxedSegment::start`, `end` and `random_access_points` are
presentation times in that element timeline.

## Start of the timeline

The player moves the element's playhead across a small hole in the buffered data, up to `gap_tolerance` (500 ms).
A stream whose timestamps begin well after zero, such as Apple's HLS examples that start at 10 s, would leave the
element waiting at zero with nothing buffered there. While the playhead still sits where the generation began and
no track buffers it, the player therefore moves it to the start of the data once every track covers that point, whatever
the distance. A hole after playback has begun is left to the engine.

## Starvation and holes

While the clock runs (a positive rate), the port reports `kStarved` when the element stops advancing because its ready
state fell below `HAVE_FUTURE_DATA`, and the element is neither seeking nor ended. That covers the buffer running dry
at the end of the appended media and a hole in the buffered ranges of any one track: the element raises `waiting` and
stops, even while another track still has data at the playhead. Umbra lowers the player's ready state to
`HAVE_CURRENT_DATA` and raises `waiting`, as ADR-0049 requires. When the element advances again the port reports
`kReady` and then `kPresenting`. An element that stops with enough data, because it was paused, is reported as `kReady`
as before.

The gap-jump rule is `gap_tolerance` (500 ms). A hole of up to that size ahead of the playhead is crossed by moving the
playhead past it, and that move is not reported as starvation. A larger hole is never skipped: the player waits until
the hole is filled or the user seeks past it. The port does not time the stall; it relies on the browser's ready state,
which Chromium reports within about three seconds of the playhead reaching the end of a track's data.

## Readiness

The player reports `kReady` once every track has settled a media append (or has no more input), the element is not
seeking and the element holds at least the current frame. Browsers do not agree on the order in which the element
raises `canplay` and the source buffers settle their appends: WebKit can report `HAVE_FUTURE_DATA` while the first
audio segment is still being appended, and a paused element raises no further events. The player therefore
re-evaluates readiness, the start-of-timeline move and the end of the stream after every settled operation, using
the latest element snapshot, as well as after every snapshot.

## Fragmented MP4 muxer

`Mp4FragmentMuxer` writes one `ftyp` and `moov` for the track and one `moof` and `mdat` per run of samples.

- **Codecs.** H.264 (`avc1`, or `avc3` when the codec string says in-band), HEVC (`hvc1` or `hev1`), VP9, AV1, AAC,
  Opus, AC-3, E-AC-3 and FLAC. The sample entry carries the configuration record exactly as the demuxer found
  it (`avcC`, `hvcC`, `vpcC`, `av1C`, `dOps`, `dac3`, `dec3`, `dfLa`). AAC wraps the `AudioSpecificConfig` in an
  `esds`. MP3, VP8, Vorbis and Theora return `Unimplemented`, as does a text stream.
- **Framing.** Annex B H.264 and HEVC access units become length-prefixed units with the length field size of the
  configuration record. A unit that does not fit the field is rejected. AAC in ADTS loses its header (7 bytes, 9 with
  a CRC), and the frame length must equal the sample size.
- **Timing.** The track timescale is the stream time base when that is `1/N`, and microseconds otherwise.
  Decode durations are the distance to the next decode timestamp, so the decode timeline reproduces the input
  exactly; the last sample uses its own duration, or the previous one. Composition offsets are signed (`trun`
  version 1). A decode timestamp that goes backwards inside one segment is an error.
- **Discontinuities.** A sample flagged `discontinuity` starts a new `moof` with its own `tfdt` inside the same
  `MuxedSegment`. The reported range is the hull of the fragments, so a gap that the browser does not buffer is not
  visible in the range.
- **Configuration records.** `StreamInfo::codec_config` is the record of the source container, and Matroska and
  MP4 disagree for two codecs. An `OpusHead` record (Matroska) is rewritten as a `dOps` box, with the byte order and
  the version changed, and the sample entry channel count follows it. A `fLaC` header (Matroska) becomes a `dfLa`
  box by dropping the magic and adding the full-box header. A `dOps` or `dfLa` record from MP4 passes through. A
  malformed record is rejected when the muxer is created, so the initialisation segment cannot fail later.
- **Not carried.** Encrypted samples (`Unimplemented`), HDR mastering and light-level boxes, Dolby Vision
  configuration and audio trimming (`trim_start`, `trim_end`). Colour is written as an `nclx` `colr` box and a
  non-square pixel aspect ratio as `pasp`.

## Tests

`penumbra_web_mse_test` has two suites, and `mp4_fragment_muxer_fuzzer` runs arbitrary sample bytes through the muxer. `MsePlayerTest` (41 cases) drives the player against a fake driver:
initialisation order, grants, ready and presenting transitions, extrapolated media time, seek generations,
flush generations, gap closing, end of stream, back-buffer eviction at random access points, quota failures with ordered
retry, streaming pause, user-agent eviction and error mapping. `Mp4FragmentMuxerTest` (13 cases) muxes samples and
parses the result back with `umbra::demux::Mp4Demuxer`, checking streams, sample bytes, decode, and presentation
timestamps, key frames, ADTS stripping, discontinuities, and every rejected input.

## Open work for #147

- A duration or live seekable range for the media source, and snapshots admitted by generation
  ([ADR-0055](../adr/0055-make-each-seek-generation-self-describing.md), follow-ups of #1019). Until then the
  browser ignores a seek into media that is not buffered, the start-of-timeline move stands in for it, and a seek
  lands on the start of the first segment that arrives instead of on its target. See
  [seek generations](seek-generations.md).
- Remuxing MPEG-TS, Matroska video that is not yet carried, and packed audio (the Layer 2 task, #345) beyond the
  codecs listed earlier. The Opus and FLAC records of Matroska are already normalised.
- Browser conformance on Firefox and WebKit and Chrome on Android, and the iPhone device check.
- The transmux A/V offset proof, and the `MediaCapabilities.decodingInfo` probe results in stats.
