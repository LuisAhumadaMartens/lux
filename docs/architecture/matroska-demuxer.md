# WebM and Matroska demuxer

`MatroskaDemuxer` is the WebM and Matroska implementation (#80) of the push-parser [`Demuxer` interface](demuxers.md#the-interface)
that [ADR-0025](../adr/0025-demuxing-strategy.md) (D-05) decides. The interface, the step results, the output
callbacks and the [rules every demuxer follows](demuxers.md#rules-for-every-demuxer) are the same as for ISO-BMFF, so
this page documents only what is specific to EBML and Matroska. The headers are in
`umbra/demux/internal_include/umbra/demux/` and are not installed.

The parser follows RFC 9559 (Matroska) on top of RFC 8794 (EBML). It reads the WebM subset and the Matroska
features that the ADR lists for v1. It never blocks, never reads from a source and works on any append chunk size,
down to one byte.

## Structure

| Part | Behaviour |
|------|-----------|
| EBML header | Buffered whole (at most 64 KiB). `DocType` must be `webm` or `matroska`, `EBMLReadVersion` must be 1, `EBMLMaxIDLength` at most 4, `EBMLMaxSizeLength` at most 8 and `DocTypeReadVersion` at most 4. Another `DocType` or a newer version fails with `Unimplemented`, and a file that does not start with an EBML header fails with `DataLoss`. Both are rejections before the first sample, so the desktop libavformat fallback of ADR-0025 can take over. |
| Segment | The size may be unknown. Its children are `SeekHead`, `Info`, `Tracks`, `Cues`, `Attachments` and `Cluster`; `Tags`, `Chapters`, `Void`, `CRC-32` and unknown elements are skipped by size. |
| Buffered elements | `SeekHead` (1 MiB), `Info` (1 MiB), `Tracks` (16 MiB), `Cues` (32 MiB) and every block element (256 MiB) are read whole and parsed through the bounds-checked `EbmlReader`. An element whose size exceeds its limit, or lies outside its parent, is treated as unreadable data (see [resynchronisation](#resynchronisation)). |
| Clusters | Entered, not buffered. A cluster of known size ends at its size. A cluster of **unknown size** (live WebM) ends at the next level-one element (`Cluster`, `Cues`, `Tags` and so on) or at the end of the input. A segment of unknown size ends at the end of the input. |
| Limits | 32 tracks, 1 Mi cue points, 64 Ki scanned cluster points, 256 frames per laced block and a 16 MiB resynchronisation scan. No recursion is used: every parser handles a fixed set of element identifiers, so nesting is bounded by the format and unknown masters are skipped. |
| Values | Identifiers have one to four bytes, sizes one to eight. Unsigned and signed integers have up to eight bytes, floats four or eight and strings are cut at the first NUL. A timestamp scale of zero or above 2^63 fails. |

## Opening a file

The demuxer parses `SeekHead`, `Info` and `Tracks` as they arrive and announces the streams when it has both `Info`
and `Tracks`, or at the first cluster if `Info` is missing (the timestamp scale then defaults to 1 ms). A cluster
before the tracks fails with `DataLoss`. A file left with no playable track fails with `Unimplemented`.

**Cues at the end.** When the `SeekHead` names the `Cues` and the file is seekable, the demuxer asks for them at the
first cluster. A position within `kMatroskaMaxSkipBytes` (256 KiB) of the buffered bytes is read forward, and a
farther one is a `kSeek` to the `Cues`, followed by a second `kSeek` back to the first cluster. A source that is not
seekable, a position that is not a `Cues` element and a position beyond the end of the input all fall back to reading
on without cues. A `Cues` element that arrives in file order is used as it comes.

## Font attachments

The demuxer sends the font bytes from the segment's first supported `Attachments` element through
`DemuxerOutput::OnFontAttachments`. It recognises Matroska's current and legacy font media types. For
`application/octet-stream`, it checks for a `.ttf`, `.otf` or `.ttc` extension without regard to case. It reads
the `FileData` into owned memory and never opens an attachment by its filename.
See the [Matroska attachment rules](https://www.matroska.org/technical/attachments.html).

A seekable source with a `SeekHead` entry for trailing attachments reads them before the first cluster. Other
sources report fonts when the element arrives. A cluster seek keeps the fonts, and a new segment clears any
previously published fonts. The reader accepts an attachment element of up to 32 MiB, inspects at most 4096
child elements, and returns up to 32 font files of at most 16 MiB each. It skips oversized elements, incomplete
file entries, duplicate filename, media type or data fields, and unrelated files. A malformed child header ends the scan of its parent.

## Tracks and codecs

Tracks come from `TrackEntry` elements. The stream's `track_id` is the Matroska track number, and the `time_base` is
`TimestampScale` nanoseconds per tick (1/1000 by default), except for Opus, which uses 1/48000 so that `CodecDelay`,
packet durations and trimming are exact.

| `CodecID` | Stream | `codec_config` | Parsed by |
|-----------|--------|----------------|-----------|
| `V_MPEG4/ISO/AVC` | H.264 | `CodecPrivate` (the `avcC` record) | `umbra::codec` `ParseAvcC`, SPS |
| `V_MPEGH/ISO/HEVC` | HEVC | `CodecPrivate` (the `hvcC` record) | `ParseHvcC`, SPS |
| `V_VP8` | VP8 | empty | Container dimensions |
| `V_VP9` | VP9 | A `vpcC` record built from the optional `CodecPrivate` fields (profile, level, bit depth, chroma) and the `Colour` element | `SerializeVpcC`, codec string |
| `V_AV1` | AV1 | `CodecPrivate` (the `av1C` record) | `ParseAv1C` |
| `V_THEORA` | Theora | Three Xiph-laced headers in `CodecPrivate` | Xiph header framing and identification header |
| `A_VORBIS` | Vorbis | Three Xiph-laced headers in `CodecPrivate` | Xiph header framing and identification header |
| `A_OPUS` | Opus | `CodecPrivate` (the `OpusHead` header) | `ParseOpusHead` |
| `A_AAC` | AAC | `CodecPrivate` (the `AudioSpecificConfig`) | `ParseAudioSpecificConfig` |
| `A_FLAC` | FLAC | `CodecPrivate` (`fLaC` and the metadata blocks) | `ParseFlacStreamInfo` |
| `A_AC3`, `A_EAC3` | AC-3, E-AC-3 | empty | The audio element gives rate and channels |
| `A_MPEG/L3`, `A_MPEG/L2` | MP3 | empty | The audio element gives rate and channels |
| `S_TEXT/UTF8` | SubRip | empty | Text samples are emitted unchanged for signature-based parsing |
| `S_TEXT/ASS`, `S_TEXT/SSA` | ASS, SSA | `CodecPrivate` (script header and style/event formats) | `AssParser::ParseMatroskaEvent` consumes block event fields with sample timing |
| `S_TEXT/WEBVTT` | WebVTT | `CodecPrivate` (the blocks before the first cue, such as `STYLE` and `REGION`) | Each sample is rewritten to the identifier line, the settings line and the cue text |
| `D_WEBVTT/SUBTITLES`, `CAPTIONS`, `DESCRIPTIONS`, `METADATA` | WebVTT as [WebM stores it](https://www.webmproject.org/docs/container/) | empty | Samples are emitted unchanged: identifier line, settings line, cue text |

`codec_config` is the record as the container stores it, as for ISO-BMFF, except for VP8, which needs no record, and VP9, where Matroska has no
`vpcC`, so the demuxer builds the same record an MP4 file carries. Vorbis and Theora retain their validated Xiph-laced headers for the decoder. Without a level in the `CodecPrivate` the VP9
level comes from the picture size. Video dimensions, the sample aspect ratio from `DisplayWidth` and `DisplayHeight`,
the colour description from `Colour` and the frame rate from `DefaultDuration` fill the `VideoInfo`. A rectangular
`Projection` with no yaw and no pitch gives `VideoInfo::rotation` from its `ProjectionPoseRoll`: the roll turns the
picture anticlockwise, so a roll of -90 is a rotation of 90 degrees ([video rotation](port-contract.md#video-rotation)).
A roll that is not a quarter turn, another projection type or a malformed `Projection` leaves the picture unrotated.

The two WebVTT mappings differ, and the player reads one layout. [Matroska](https://www.matroska.org/technical/subtitles.html)
keeps only the cue text in the block, with the settings and then the identifier in the `BlockAdditional` whose
`BlockAddID` is 1, so the demuxer puts the identifier and settings lines in front of the text. A missing or damaged
`BlockAdditions` element leaves both lines empty. WebM, and FFmpeg for Matroska files too, writes `D_WEBVTT` blocks
that already have this layout. The `D_WEBVTT` kind gives the text track its kind: subtitles, captions, descriptions or
metadata. Metadata cue text is kept as written; the other kinds are parsed as WebVTT cue text. A `D_WEBVTT` track may
use the subtitle or metadata track type.

A track is **skipped and counted** (`MatroskaDemuxerStats::skipped_tracks`) when it is not audio, video or one of
the text subtitle tracks above, when its codec is not in the table, or when its `ContentEncodings` are not
supported. A codec in the table with a broken configuration fails the file with `DataLoss`.

| `ContentEncoding` | Behaviour |
|-------------------|-----------|
| Header stripping (`ContentCompAlgo` 3) | The stripped bytes are put back in front of every frame, which copies the frame once. |
| Other compression (zlib, bzlib, lzo) | The track is not offered, as ADR-0025 decides. |
| Encryption | The track is not offered. `ContentEncryption` and the WebM encryption metadata are #236. |
| More than one encoding | The track is not offered. |

## Blocks, lacing and timestamps

`SimpleBlock` and `BlockGroup` (`Block`, `BlockDuration`, `ReferenceBlock`, `DiscardPadding`) are read. A block
for a track that is not offered is dropped and counted (`dropped_blocks`). A block before the cluster's `Timestamp`
fails with `DataLoss`.

**Lacing.** Xiph, EBML and fixed lacing are split into one sample per frame. Every size is checked against the
block, and a fixed lace must divide the block evenly. A frame that lies inside one appended chunk reaches the output
as a `SharedBytes` slice without a copy. Empty frames are dropped.

**Decode times.** Matroska stores frames in decode order with presentation timestamps only. For H.264 and HEVC the
track derives `dts` from the reorder depth: `max_num_reorder_frames` of the VUI bitstream restriction, or the value
the specification infers from the level and the frame size when that restriction is absent (zero for Baseline and
for intra-only profiles), and `sps_max_num_reorder_pics` of the highest sub-layer for HEVC. With depth `d`, sample `k`
takes the `k - d`th smallest presentation timestamp seen so far as its decode time. The first `d` samples lead the first
presentation timestamp by whole frame durations, so `dts` never exceeds `pts` and a stream whose depth is declared
correctly gets a strictly increasing decode timeline. A declared depth that is too small cannot make `dts` go
backwards: the value is clamped to the previous one. The state restarts at a key frame that follows a seek or a
backwards cluster timestamp. A depth of zero leaves `dts` equal to `pts`. The fragmented MP4 muxer of the
[web MSE path](web-mse-player.md#fragmented-mp4-muxer) needs this, because it rejects decode timestamps that go backwards.

**Timestamps.** The timestamp of a frame is the cluster timestamp plus the signed 16-bit offset of the block, scaled
to the track's time base with `Rescale` and `kNearest`. `dts` equals `pts` for audio and for video that is not reordered, because Matroska stores no decode time.
Frames in a laced block follow each other by their duration, accumulated in nanoseconds so that a duration such as
21.333 ms does not lose precision.

**Timestamp precision.** A block timestamp is an integer number of `TimestampScale` ticks (1 ms unless the file says
otherwise), so a muxer that rounds the true time of each packet leaves two consecutive blocks up to one tick off their
exact spacing. FFmpeg's Matroska muxer does this for Opus: the packets at -6.5 ms and 13.5 ms of a 20 ms stream are
written as the ticks 0 and 21 once the 6.5 ms `CodecDelay` is added, and the demuxer's exact subtraction of the delay
then puts the second packet at 14.5 ms instead of 13.5 ms. The pre-skip is applied once; the extra 0.5 ms is the
rounding of the stored timestamps, and `ffprobe` hides it by rounding the delay to 7 ms. For an audio track, the first
frame of a block whose timestamp is within one `TimestampScale` tick of the end of the previous frame of the same track
(its `pts` plus its duration) takes that end as its `pts`, so the decoded spans are contiguous. A difference of more
than one tick is a real gap and is left for the port to fill or report, and so is the first block after `Seek`,
`Reset` or a cluster that goes backwards. A snapped time is never more than one tick from the time the file states, so durations
that are slightly short cannot make the audio drift. Video is never snapped.

**Durations.** The first of these that applies is used: `BlockDuration` for a single frame; for Opus, the duration
from the packet's table-of-contents byte; the track's `DefaultDuration`; a laced block's `BlockDuration` shared
between its frames. A laced block with no way to know the frame durations fails with `DataLoss`. Any other frame
without one has an unknown duration, which is the case for AAC, MP3, AC-3 and FLAC written without `DefaultDuration`.
The duration of the last frame of such a stream is whatever the muxer wrote, which can be shorter than the codec's
frame, as the golden test shows for MP3 and AC-3.

**Key frames.** Audio frames are all key frames. For video, `SimpleBlock` uses the key flag and a `BlockGroup` is a
key frame when it has no `ReferenceBlock`.

**Priming and padding.** RFC 9559 requires `CodecDelay` to be subtracted from every block timestamp, and the demuxer
does that for every track that has one. For audio, the part of a frame before presentation time zero becomes
`trim_start`, so an Opus stream with the usual 6.5 ms delay starts with `pts = -312` and `trim_start = 312` in a
1/48000 time base, and `pts + trim_start` is zero. A positive `DiscardPadding` becomes `trim_end` of the last frame of
the block, and a negative one a `trim_start` on the first frame, both in the track's time base. Video is shifted but
never trimmed.

**Discontinuities.** The first sample of every track after `Seek` or `Reset` has `discontinuity` set, and so does the
first sample after a cluster whose timestamp is lower than the previous cluster's.

**New initialisation.** A second EBML header, or a `Tracks` element after the first, replaces the tracks, calls
`OnStreams` again and puts a `config_change` on the next sample of each track. HLS and DASH layers can feed a WebM
initialisation segment and then call `Reset(0)` before each media segment, which may be a bare run of clusters.

## Seeking

Every `Cues` point of the reference track (the first video track, else the first track) becomes a seek point at the
start of its cluster, so a seek lands on a cluster that begins with a key frame and the pipeline drops what it does
not need. A `CuePoint` without a `CueClusterPosition` is ignored. Two cue points with the same time keep the first.

The seek map applies `SeekPreRoll`: a lookup for time *t* returns the last point at or before *t* minus the longest
`SeekPreRoll` of any track (80 ms for Opus), so the decoder has its pre-roll.

**Without cues** the demuxer learns the clusters as it reads them. The seek map is empty (not seekable) until the first
cluster has its timestamp, and then grows by one point per cluster, announced for the first eight clusters and then
every 32 clusters and at the end of the stream, up to 64 Ki points. A seek to a time that is beyond the clusters read
so far returns the last known cluster, and playback continues forward from there. This is the bounded cluster scan of
ADR-0025. A caller that needs to seek far ahead without cues reads forward first.

## Resynchronisation

A damaged or truncated recording can have unreadable bytes inside the segment. When the demuxer finds an element
header that cannot be valid (an identifier longer than four bytes, a size longer than eight), an element that extends
beyond its cluster or segment, an unknown size on an element that cannot have one, or an element above its buffering
limit, it counts a resynchronisation (`MatroskaDemuxerStats::resyncs`), drops the rest of the cluster and scans
forward for the next four-byte level-one identifier. The scan is bounded to 16 MiB; beyond that the file fails with
`DataLoss`. Damage before the segment (in the EBML header) fails at once. Errors inside a buffered element, such as
`Tracks`, are not resynchronised.

## Not supported

| Feature | Behaviour | Follow-up |
|---------|-----------|-----------|
| VP8, Vorbis, Theora and other codecs without a `CodecId` | The track is skipped. A file with only such tracks fails with `Unimplemented`, which is the fallback trigger. | Extend `penumbra::CodecId`, which changes the port contract and `kApiVersion`. |
| Microsoft MPEG-4 Part 2 (`V_MS/VFW/FOURCC`, `MP42` in [Matroska test 6](https://www.matroska.org/downloads/test_suite.html); FFmpeg identifies it as `msmpeg4v2`) | The track is skipped. If no other audio or video track is supported, the `Unimplemented` error names the unsupported codec identifier. The bundled decoder set does not include `msmpeg4v2`. | Add a reviewed decoder and capability mapping if this codec enters the supported set. |
| Subtitle codecs other than SubRip, WebVTT, ASS and SSA | Skipped. | Later format work |
| Chapters and tags | Skipped by size. | |
| Ordered chapters and linked segments | The physical segment plays in storage order. | ADR-0025 |
| Encryption | The track is not offered. | #236 |
| `BlockAdditions` other than the `S_TEXT/WEBVTT` cue settings and identifier, `EncryptedBlock`, `SilentTracks`, `Position` | Ignored. | |
| Caption extraction from H.264 and HEVC samples | Not done by this demuxer. | #136 |
| Decode time from reordered H.264 and HEVC | Derived from the reorder depth of the SPS; see below. | |
| Frame durations from codec parsers | Unknown when the container has none. | |

## Verification

| Test | What it proves |
|------|----------------|
| `ebml_test` | Variable-length integers of every length, reserved all-ones values, header lengths, truncated and oversized elements, and the value readers. |
| `mkv_block_test` | Block headers and Xiph, EBML and fixed lacing, including sizes that exceed the block, negative sizes and truncated lace headers. |
| `mkv_demuxer_test` | Streams and codec descriptions, exact timestamps, key frames, `BlockGroup`, `DiscardPadding`, lacing through the whole demuxer, unknown-size clusters and segments, cues before and after the clusters, the two seeks to far cues, seeking with and without cues, `SeekPreRoll`, header stripping, skipped tracks, `DocType` checks, scale, a changed initialisation segment, `Reset` with bare clusters, resynchronisation, one-byte feeding, the step budget, and that every truncation and every corrupted byte gives samples or an error. |
| `mkv_golden_test` | Generated clips (`test/umbra/demux/fixtures/generate_matroska.sh`, FFmpeg, bit-exact) compared with `ffprobe -show_packets`: a VP9 and Opus WebM file with cues, the same file with unknown-size clusters and no cues, and a Matroska file with H.264, HEVC, VP9, AV1, AAC, FLAC, MP3, AC-3, E-AC-3 and Opus. A clip FFmpeg wrote with a `-90` degree display rotation is reported as a 90 degree clockwise rotation. |
| `mkv_demuxer_fuzzer` | The whole demuxer under libFuzzer, with seeds that include unknown sizes, lacing, damaged data and a changed initialisation segment. |

The golden files use `ffprobe` output formatted by `fixtures/make_golden.py`. The comparison covers the `pts` in
milliseconds, the size and the key flag of every packet, and the duration of every packet except the last of a
stream. `ffprobe` rounds an Opus `CodecDelay` of 6.5 ms to 7 ms before it subtracts it, so the test allows one
millisecond on Opus. `dts` is not compared because Matroska has no decode time; `ReorderedVideoGetsMonotonicDecodeTimes` checks the derived values of the H.264 and HEVC tracks instead. The last-packet durations of MP3 and
AC-3 differ because `ffprobe` takes them from its parsers.

The CLI integration fixture `cli_h264_aac.mkv` remuxes the generated `progressive_faststart.mp4` fixture without
re-encoding. Its H.264 and AAC tracks exercise Matroska playback over paths, file URLs and HTTP:

```sh
ffmpeg -v error -i test/umbra/demux/fixtures/progressive_faststart.mp4 -map 0:v:0 -map 0:a:0 -c copy \
  -map_metadata -1 -fflags +bitexact -flags:v +bitexact -flags:a +bitexact \
  test/umbra/demux/fixtures/cli_h264_aac.mkv
```

`webm_webvtt.webm`, written by `fixtures/generate_matroska.sh`, holds an Opus track and a `D_WEBVTT/SUBTITLES` track
and checks that the player lists and fills the text track.

The eight files of the Matroska test suite were checked by hand with the same comparison, outside CI, because they
are about 200 MB and their licence is not in the conformance manifest. `test1` to `test3` and `test5` to `test8`
parse without error and match `ffprobe` on the `pts`, size and key flag of every packet of the tracks the demuxer
offers, apart from 13 to 25 laced AAC packets per file that are 2 ms later than `ffprobe` shows (the demuxer places
frame *n* of a lace at *n* times the exact `DefaultDuration`, and `ffprobe` truncates the frame duration to whole
milliseconds first). The video of `test1` and `test6` is MS-MPEG4 and the subtitles of `test5` are text, so those
tracks are skipped. `test7` has damaged data inside a cluster and `test4` damaged data at the start; both are crossed
by resynchronisation. `test4` contains Theora and Vorbis only, so it fails with `Unimplemented` once its tracks are
read.
