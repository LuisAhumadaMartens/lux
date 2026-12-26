# FFmpeg decoders

The desktop port decodes H.264, HEVC, VP8, VP9, Theora, AAC, Vorbis, Opus, MP3, AC-3, E-AC-3, FLAC, ALAC and linear PCM with FFmpeg's native libavcodec
decoders (#85). The code is in `penumbra/desktop/` (target `penumbra::desktop_decode`, not installed). It follows the
decoder chain contract of [decoder chain](decoder-chain.md), the decoder selection rules of
[ADR-0029](../adr/0029-decoder-selection-and-fallback.md) and the licensing rules of
[ADR-0014](../adr/0014-dependency-and-licensing-policy.md). Software AV1 decoding uses [dav1d](dav1d-decoder.md) (#86).

## The narrowed FFmpeg build

FFmpeg is built by the overlay port `cmake/ports/ffmpeg`, which `vcpkg.json` lists under `overlay-ports`. It copies the
pinned FFmpeg port and narrows its configuration:

- The manifest offers only the `avcodec`, `avformat` and `swresample` features, so `gpl`, `version3`, `nonfree` and every
  external library are unreachable.
- The portfile adds `--disable-gpl --disable-version3 --disable-nonfree --disable-programs --disable-network
  --disable-protocols --disable-everything` to the port's own `--disable-autodetect --enable-shared --disable-static`
  and then enables the components of `cmake/ports/ffmpeg/components.txt`. On macOS it no longer enables the AppKit,
  AVFoundation, Core Image, and AudioToolbox frameworks. The standard macOS build adds VideoToolbox acceleration for
  H.264, HEVC, and AV1 (see [VideoToolbox hardware decoding](#videotoolbox-hardware-decoding)). Linux and patent-free
  macOS builds use software decoding.
- The portfile stops with an error on Windows, on a static build, and when a gpl, version3, nonfree, protocol,
  encoder, muxer, external library, or unreviewed hardware accelerator reaches the
  configure command.

`components.txt` lists the baseline components:

| Kind | Components |
|------|------------|
| Decoders | `h264`, `hevc`, `vp8`, `vp9`, `theora`, `vp3` (Theora dependency), `aac`, `vorbis`, `opus`, `mp3float`, `ac3`, `eac3`, `flac`, `alac`, `pcm_u8`, `pcm_s16le`, `pcm_s32le`, `pcm_f32le` |
| Parsers | `h264`, `hevc`, `vp8`, `vp9`, `vp3`, `av1`, `aac`, `opus`, `mpegaudio`, `ac3`, `flac` |
| Demuxers | `mov` (MP4 and M4A), `matroska` (Matroska and WebM), `ogg`, `avi`, `flv`, `mpegts`, `flac`, `mp3`, `ac3`, `eac3`, `aac`, `ivf`, `h264`, `hevc` |
| Bitstream filters | `vp9_superframe_split`, which configure selects for the VP9 decoder |
| Encoders, muxers, protocols, filters, hwaccels, devices | none |

The standard macOS build also enables libavcodec's native AV1 decoder for VideoToolbox. The desktop port calls dav1d
directly and leaves the libdav1d wrapper off. The AV1 parser is there for the demuxers.

The demuxer list is the reviewed enable-list of the libavformat [fallback demuxer](fallback-demuxer.md) (#322). It covers
the long tail (`avi`, `flv`, `ogg`) and the demuxers for the own-parser containers (`mov`, `matroska`, `mpegts`, `mp3`,
`aac`), which the automatic retry needs. #85 also uses them to read the test clips through a custom `AVIOContext`.
Parsers are limited to the decoders' codecs.

`ffmpeg_components_test` reads `components.txt` and asserts against the built libraries that the decoders, parsers,
demuxers and bitstream filters match the baseline and reviewed platform additions. It checks the absence of encoders,
muxers and protocols and checks the flags in `avcodec_configuration()`. On macOS with patent-encumbered decoders it
also asserts the three VideoToolbox accelerator flags and checks that `avcodec_get_hw_config` offers exactly H.264,
HEVC, and AV1 through a VideoToolbox device. Other builds must have no hardware accelerator or native AV1 decoder.
`ffmpeg_license_test` keeps asserting the LGPL licence strings, the absence of `--enable-gpl` and `--enable-nonfree`,
and shared linkage.

### Patent-encumbered decoders

ADR-0014 asks #85 to define a build option that removes the decoders covered by patent pools. Lines of
`components.txt` marked `patent` (the decoders `h264`, `hevc`, `aac`, `ac3` and `eac3`, and the `h264`, `hevc` and
`aac` parsers) are skipped when a triplet sets `LUX_FFMPEG_PATENT_DECODERS` to `OFF`. They are then missing from
libavcodec, not merely unselected at runtime. The `ac3` parser is intentionally not marked `patent`: it remains as a
non-patent dependency of the enabled `ac3` and `eac3` demuxers, even though their decoders are omitted. Set the CMake
option `LUX_FFMPEG_PATENT_DECODERS=OFF` to select the vcpkg `patent-free-ffmpeg` feature and omit the marked
components. The result is a desktop port that decodes VP8, VP9, Theora, Vorbis, Opus, MP3, FLAC, ALAC and PCM only. The capability
provider reports the missing decoders as unsupported through its probe, so `canPlayType()` stays truthful. The main
Linux GCC CI job builds this variant and checks its component list and licence; pull requests do not build it. The
option is not a patent-clearance guarantee.

### Licence inventory

The reviewed exception for `ffmpeg` in `tools/ci/licence_policy.json` is keyed on `9.0.2#5` and records the overlay
evidence. `THIRD_PARTY.md` shows the new version. The corresponding source, patches, configure command and build scripts
that accompany a distributed binary are packaged by #273; until then no FFmpeg binary is distributed.

## Factory and candidates

`DesktopComponentFactory` implements `ComponentFactory`. `GetDecoderCandidates` returns one candidate per decoder that
the build contains (asked of FFmpeg through `DecoderProbe`), named `ffmpeg.<decoder>`: `ffmpeg.h264`, `ffmpeg.hevc`,
`ffmpeg.vp8`, `ffmpeg.vp9`, `ffmpeg.theora`, `ffmpeg.aac`, `ffmpeg.vorbis`, `ffmpeg.opus`, `ffmpeg.mp3float`,
`ffmpeg.ac3`, `ffmpeg.eac3`, `ffmpeg.flac`, `ffmpeg.alac` and `ffmpeg.pcm`. The PCM candidate opens `pcm_u8`,
`pcm_s16le`, `pcm_s32le` or `pcm_f32le` to match the stream's `AudioInfo::sample_format`, and `CreateDecoder` fails
with `kInvalidArgument` for a PCM stream in any other format. A configuration change that names another sample
format, sample rate or channel count is refused in place with `kUnimplemented`, so the decoder is recreated for the
new layout. Each has
`kind = kBundledSoftware`, `output = kCpuBuffer`, `secure = false`, its one codec and no size limit. Text streams have
no candidates. `CreateDecoder` fails with `kNotFound` for an unknown candidate, `kInvalidArgument` for a codec the
candidate does not decode, a missing callback or a thread count outside 0 to 64, and `kFailedPrecondition` for an
encrypted stream. `CreateVideoSink` and `CreateAudioSink` return `kUnimplemented` until the SDL renderer and audio
output exist.

### VideoToolbox hardware decoding

On macOS the factory adds `videotoolbox.h264`, `videotoolbox.hevc` and `videotoolbox.av1` before software candidates.
Each has `kind = kHardware`, `output = kGpuSurface`, `secure = false`, its one codec, and no size limit. The factory
lists a candidate only when all of these hold:

- the port offers hardware decoding: `AllowsHardwareCandidate(decode.prefer_hardware, CoreVideoPathFor(presenter
  capabilities))` is true for the preference the player passed in `PlayerConfig::decoder` (the player forwards
  `decode.prefer_hardware` from its settings; an `auto` preference there keeps the port's own option)
  ([desktop presenters](desktop-presenters.md#one-path-per-frame));
- `DecoderProbe::IsHardwareDecodeSupported` answers true, which `VideoToolboxProbe` does when FFmpeg offers a
  VideoToolbox device configuration for the codec and `VTIsHardwareDecodeSupported` is true for it. For AV1 it
  must also create a hardware decompression session once, because a virtualised Mac can report AV1 support that
  no session can provide;
- the candidate passes the decoder selection of ADR-0029 for the stream, so the blocklist of #334 and the
  `decode.blocklist.*` keys remove it exactly as they do in the player.

Before a presenter exists the port assumes the surface capabilities of the presenter it would create (Metal for a
window on macOS, SDL_GPU otherwise and headless), and it takes the capabilities of the real presenter when the video
sink is created.

`FfmpegDecoder` opens the native decoder `h264`, `hevc` or `av1` with a VideoToolbox `hw_device_ctx` and a `get_format`
callback that accepts only `AV_PIX_FMT_VIDEOTOOLBOX`. If VideoToolbox rejects a stream before emitting a frame,
the decoder chain tries the next candidate (ADR-0029), which is dav1d for AV1 under the default preference. FFmpeg
requires hardware acceleration for H.264 and AV1 and enables it for HEVC, where VideoToolbox can still choose a
software decoder. The [Metal window tests](desktop-presenters.md#decoded-frames-on-a-window) check which path each
session uses.
Each output frame becomes a `DecodedVideoFrame` with `PixelFormat::kOpaque` whose storage is a
`CoreVideoSurface` that retains the frame's `CVPixelBuffer`, so the frame outlives the decoder. FFmpeg returns
bi-planar 4:2:0 buffers in 8 or 10 bits (NV12 or P010). Frame threading is off, because hardware decoding does not
use it, and a configuration change that carries new codec data is refused with `kUnimplemented`, so the chain creates a
new decoder instance.

On the Metal presenter the frames take the `imported` path, so the candidate is first in the list for `auto` and for
`always`. The SDL_GPU presenter, which the headless port uses, takes them on the `mapped` path, so there the candidate
is offered for `always` and not for `auto`.

A hardware initialisation failure, or a failure before the first output, moves the chain to the next candidate without
an error event under `auto` and is reported as a decode error under `always`, which drops the software candidates
([decoder chain](decoder-chain.md)).

The port keeps the name and kind of the video decoder the chain created and, through `SurfacePathTally`, the number of
frames each presenter path took. `GetDesktopDecodeStatistics` returns them, and a player that ran with hardware offered
logs one line when it is destroyed:

```text
[decode] video decoder videotoolbox.h264 (hardware): frames cpu=0 imported=0 mapped=60 refused=0
```

`DesktopCapabilityProvider` answers `smooth` and `power_efficient` as true for H.264 (Baseline, Main and High) and HEVC
(Main and Main 10) when `DecodeLimits::hardware_decode_offered` is set and the probe says the codec is supported in
hardware and the candidate passes the same decoder selection as the player; it keeps answering from the software
budgets otherwise, and `supported` never depends on hardware. A codec whose hardware and software candidates are both
excluded by the selection, such as by a blocklist entry, answers `supported = false`. The port changes the offer when the video sink replaces
the assumed presenter capabilities, and the provider then drops its cached answers.

`VideoToolboxWindowTest` in the same executable opens a window on the Metal presenter, checks that `auto` lists
`videotoolbox.h264` first, presents the decoded frames and expects every one to count as `imported`. The
`lux_cli_headless_videotoolbox_*` tests run `lux-cli --headless --stats --set decode.prefer_hardware=always` on the H.264
and HEVC clips and both AV1 clips. Each test expects playback to end and the decode summary to name the VideoToolbox
decoder and count its frames as `mapped`. Each test skips where VideoToolbox has no hardware decoder for the codec.

`penumbra_desktop_videotoolbox_test` compares all 24 frames of the H.264 High, HEVC Main, HEVC Main 10, and both AV1
Main fixtures with their software decodes. It checks timing, dimensions, and both pixel planes, and verifies that each
observed VideoToolbox session uses hardware. The tests skip where VideoToolbox has no hardware decoder for the codec.

For the 10-bit HEVC and AV1 fixtures, the comparison reads native 10-bit sample values from the VideoToolbox P010 and
software I010 planes. It shifts out the P010 padding bits and interleaves the planar software chroma for comparison. The
HEVC reference uses the repository's pinned FFmpeg build and the same `hevc_main10_bframes.mp4` fixture as
the exact `framemd5` test. The AV1 reference uses the pinned dav1d build and `av1_main10.mp4`, which
`test/fixtures/decode/generate.sh` generates with FFmpeg 9.0.2 and SVT-AV1 4.3.0.
On an Apple M5 Max running macOS 27.2, both pixel planes matched across all 24 frames of each fixture.
The comparison allows one code value per sample and a mean absolute difference of 0.1
per plane per frame, measured in the fixture's native bit depth. Clearing the two least significant bits of
the decoded P010 samples made the comparison fail.

The same five fixtures also exercise the rendering path. The test presents each matched pair of software
and VideoToolbox frames on an offscreen Metal target at the decoded frame size. It checks that Metal binds
both planes of an IOSurface for the hardware frame, then compares the RGBA readback with the software-frame
render. Each frame may differ by at most four code values per channel, with a mean absolute difference
of at most one code value across all channels. On the M5 Max, all 120 frames matched within one code value
per channel. The desktop presenters accept the software decoders' low-bit-aligned I010 frames directly.

`penumbra::reference_player` stays uninstalled. `penumbra_desktop`, the installed target, does not link the decoders or
the reference player. The desktop player factory that does will have to install the reference player in the same change.

## Decoder behaviour

`FfmpegDecoder` runs on a worker thread of its own (`WorkerDecoder`), so the control sequence never waits for a decode.
Decoded events may therefore arrive on any thread, as the contract allows.

- **Grants.** The decoder emits `NeedsData` once after creation, again each time it has decoded everything it was
  given, and after each `Flush`. A grant is 8 samples for video and 16 for audio. A write must carry the current ticket
  and at most the granted number of samples; anything else is `kInvalidArgument`. `EndOfStream` needs a grant, drains
  the decoder and then reports `StateChanged` with `kEndOfStream`.
- **Flush.** `Flush(ticket)` waits for the sample in flight, discards the queue, calls `avcodec_flush_buffers` and emits
  a grant under the new ticket. Events of the old ticket can only precede its return.
- **Send and receive.** Each sample goes to `avcodec_send_packet`, and every available frame comes back through
  `avcodec_receive_frame`. `EAGAIN` and `EOF` end a receive loop, and a send that answers `EAGAIN` is retried after the
  frames are taken.
- **Threads.** Video uses frame and slice threading with `decode.video.threads` threads, where 0 lets FFmpeg choose
  (`DesktopDecoderOptions::video_threads`; the settings key arrives with #327). Audio decoders run single threaded.
- **Frame size.** A coded picture may hold at most `DesktopDecoderOptions::max_video_pixels` luma samples, and neither
  its width nor its height may exceed the square root of eight times that number. Both rules are the level limits of
  H.264 (A.3.1) and HEVC (A.4.1). The default is 35,651,584, the largest picture that level 6.2 of H.264 and of HEVC
  allows (8192 by 4352), which bounds either dimension at 16,888. The value must be from 1 to 4,294,967,295. Four
  checks apply the limit, the first two before FFmpeg sees a byte:
  - A stream whose `VideoInfo` states a coded picture outside the limit is refused with `LUX-4001` when the decoder is
    created or when a sample carries such a configuration change, so an honest large stream fails with a clear error.
  - The [picture guard](#picture-guard) reads the coded size from every H.264 and HEVC sequence parameter set, in the
    codec configuration and in each sample, and refuses a set outside the limit with `LUX-4001`. This is the check
    that bounds memory: stock FFmpeg sizes its per-picture tables, and every HEVC picture parameter set, from the
    declared picture as soon as it parses the parameter sets, so a sample of under a kilobyte that declares 16248 by
    16248 holds more than 1 GB without one frame.
  - The decoder installs a `get_buffer2` callback that refuses the frame buffer of any picture outside the limit. It
    compares the coded size, so the answer is exact and the same on every platform. VideoToolbox allocates its own
    frames and does not pass through the callback.
  - The codec context's `max_pixels` is the limit plus 63 columns of the tallest picture allowed. FFmpeg rounds the
    width up to its buffer alignment, 16 columns on arm64 and 64 on x86-64, before its own frame-buffer check, and
    without the allowance that check would refuse some pictures inside the limit on one platform and not on another.
    FFmpeg applies `max_pixels` to H.264 and HEVC only when a frame buffer is requested, which is too late to bound
    memory on its own; the other FFmpeg video decoders check it when they adopt new dimensions.

  A stream whose container understates its size is therefore refused with `LUX-4001` at its first oversized
  parameter set, at creation when the codec configuration carries it and otherwise at the sample that does.
- **Time.** Packet timestamps are in the stream's time base, so B-frame reordering produces frames with the
  presentation times of the samples that carried them. Frame times convert to microseconds with rounding to nearest. A
  frame without a duration takes the reciprocal of the stream's frame rate, and an audio buffer without a time follows
  the previous one.
- **Priming and padding.** `EncodedSample::trim_start` and `trim_end` become FFmpeg skip-samples side data, converted
  to output samples, so the first and last buffers are cut to their audible part. Opus pre-skip that the stream
  configuration already carries is applied by the decoder itself, so a demuxer must not also set it as `trim_start`.
- **Zero copy.** A decoded `AVFrame` is moved into a reference-counted owner stored in `storage`, and the plane pointers
  point into it. Audio buffers are wrapped the same way, planar or interleaved, up to eight planes.
- **Configuration change.** `StreamInfo` carried by `EncodedSample::config_change` is accepted in place when the codec is
  unchanged and the configuration is unchanged, or when it is H.264 or HEVC. Their new parameter sets go through the
  [picture guard](#picture-guard) and are then written in front of the sample that carries the change, so FFmpeg
  meets them in the bitstream like any other parameter set. A different codec, or a new AAC, Opus or FLAC
  configuration, makes the write return `kUnimplemented`, and the chain
  [drains and replaces the decoder](decoder-chain.md#configuration-changes).
- **Errors.** A corrupt sample is a `PortError` with `kDataLoss`, category `kDecode` and hint `kTransient`, and the decoder
  goes on with the next sample. A frame that FFmpeg flags as corrupt is dropped and reported the same way. A pixel or
  sample format that the frame descriptors cannot hold is `kUnimplemented` with category `kCapability` and hint `kFatal`.
  Any other failure is `kRecreate`; after a fatal or recreate error the decoder is silent until the next `Flush`.
  Messages start with their catalogue number (`LUX-3001`, `LUX-4001`, `LUX-4003`), as in
  [codec configuration](codec-config.md).

### Codec configuration

`StreamInfo::codec_config` holds the record that the container carries, and `FfmpegConfig` turns it into what
libavcodec expects. H.264 and HEVC always reach FFmpeg as Annex B: the [picture guard](#picture-guard) rewrites an
`avcC` or `hvcC` record as the Annex B parameter sets it holds, and every sample as Annex B NAL units, whatever
framing the stream declares. A stream without a configuration needs none. AAC passes its `AudioSpecificConfig`
unchanged, and ADTS AAC headers are removed before decode. Vorbis and Theora pass their validated Matroska
Xiph-laced headers unchanged. Opus accepts an `OpusHead` or a `dOps` payload, which `umbra::codec::ParseDOps`
validates and the port rewrites as an `OpusHead`. FLAC accepts a 34-byte STREAMINFO, a `dfLa` payload or the `fLaC`
header that Matroska carries, validated by `umbra::codec`, and passes the STREAMINFO block on. ALAC accepts a 24-byte `ALACSpecificConfig`, an `alac` box payload or a whole
`alac` box, validated by `umbra::codec`, and passes libavcodec the 36-byte box it expects. VP8, VP9, AC-3, E-AC-3,
MP3 and PCM need none.

### Picture guard

FFmpeg's `max_pixels` does not bound what its H.264 and HEVC decoders allocate, because they size their tables when
they parse a sequence parameter set and check the limit only when they request a frame buffer. Lux carries no patch
for this. `umbra/codec/picture_guard.h` reads the coded size of every sequence parameter set with Lux's own
Exp-Golomb reader and refuses the stream before FFmpeg is given the bytes.

A check in front of a decoder protects only if the decoder reads the same bytes in the same way. FFmpeg's H.264 and
HEVC decoders are lenient in ways that would let a stream show one parameter set to a checker and another to the
decoder, so the guard does not hand FFmpeg the stream as it arrived. It splits the stream into NAL units itself,
inspects each one, and writes out Annex B that has exactly one reading. `GuardNalUnits` does this for a sample and
`GuardParameterSets` for a codec configuration; `FfmpegDecoder` gives libavcodec nothing else.

| What FFmpeg 9.1 would do | What the guard does |
|--------------------------|---------------------|
| Find a start code inside a length-prefixed NAL unit and decode what follows it as further NAL units | Splits the unit at every `00 00 01` itself and inspects each piece as a unit of its own, so a file that mixes the two framings still plays and nothing is hidden behind a start code. A piece that holds `00 00 02`, where FFmpeg cuts a unit short on one of its two paths and not on the other, is corrupt (`LUX-3001`) |
| Parse a sample that looks like an `avcC` record as a new configuration, and switch between Annex B and length-prefixed reading from the bytes of a sample | Never gives FFmpeg a record or a length field: the extradata and every packet begin with a start code, and no `NEW_EXTRADATA` side data is sent |
| Take the parameter sets of a record by their NAL unit type, so an SPS listed among the picture parameter sets is still an SPS | Inspects every unit of a record by its own NAL unit type, whichever list holds it |
| Parse an H.264 SPS again from its raw bytes, emulation prevention bytes included, when the first parse fails | Refuses an H.264 SPS with an emulation prevention byte before its picture size as corrupt (`LUX-3001`), so both readings see the same bits. The fields in front of the size are short codes, so ordinary streams have no such byte there |
| Read the chroma format of H.264 profile 144 and skip it for profiles 134, 135 and 139, unlike the current standard | Refuses those four profiles with `LUX-4001`; the capability table accepts none of them |
| Take the size of an HEVC SPS on an enhancement layer from the video parameter set extension | Drops every HEVC NAL unit with a non-zero `nuh_layer_id`; FFmpeg decodes only the base layer by default, so output is unchanged |
| Drop the zero bytes that trail a NAL unit | Drops them too, so the bytes it inspects are the bytes FFmpeg parses |

The size readers, `H264SpsCodedPictureSize` and `HevcSpsCodedPictureSize`, parse only the fields in front of the
picture size and fail closed: an SPS that they cannot read is refused as corrupt, never passed on unread. They bound
each field as the standard does, so a value they accept is the value FFmpeg reads, and an SPS they refuse never
reaches FFmpeg. The bounds carry the agreement: FFmpeg reads the short H.264 fields from a nine-bit table that is
right for values up to 30, returns 31 for the codes of 31 to 34 and still consumes the true length of the code, so
it differs from an exact reader only in values that FFmpeg then rejects or that the guard refuses first (an SPS id
above 31). HEVC fields are read exactly by both. The coded size of H.264 counts macroblocks and doubles the height of a field-coded stream; that of
HEVC is the declared luma size. A sample of a
length-prefixed stream that does not fit its length fields but begins with a start code is read as Annex B, which
keeps files that mislabel their framing playing; any other sample that does not fit is corrupt. Zero bytes in front
of the first start code are accepted in a sample and in an Annex B configuration, as `SplitAnnexB` accepts them.

A configuration change that carries no codec configuration and does not name its framing says nothing about the
length fields, so the decoder keeps the length size it had; a change that names Annex B or a length size replaces it.

Three limits of the guard are deliberate:

- It reads sizes; it does not validate streams. Everything else in a parameter set is FFmpeg's to check.
- It is written against FFmpeg 9.1. The table above comes from an audit of `h264_parse.c`, `h264_ps.c`, `h2645_parse.c`,
  `h264dec.c`, `hevc/ps.c` and `hevc/hevcdec.c` at that version, and each of its first five rows has a test in
  `ffmpeg_decoder_memory_test` that fails when the guard is bypassed. Repeat the audit when the FFmpeg source pin
  changes ([overlay ports](../../cmake/ports/README.md)).
- VP8, VP9 and Theora are not guarded here, because FFmpeg checks `max_pixels` when those decoders adopt new
  dimensions.

AV1 does not need the guard for memory, since [dav1d enforces its own limit](dav1d-decoder.md) and FFmpeg's AV1
decoder, which Lux uses only with hardware decoding, allocates nothing from a sequence header. `CheckAv1PictureLimit`
still reads every sequence header of the configuration and of each sample, in `Dav1dDecoder` and in `FfmpegDecoder`
alike, so an oversized AV1 stream fails with the same `LUX-4001` message and at the same points as H.264 and HEVC. It
skips a sequence header it cannot parse and stops at an OBU it cannot read; that data is the decoder's to refuse.

### Frame formats

Software decoders can produce layouts that the frame descriptors do not name. The decoders output 8-bit 4:2:0
(`kI420`), 10-bit 4:2:0 (`kI010`, added to `PixelFormat` for this task) and the semi-planar `kNv12` and `kP010`. They do
not output 4:2:2, 4:4:4, monochrome or 12-bit video until the renderer of #68 can display them. The capability table
therefore accepts H.264 profiles 66, 77, 88, 100 and 110, HEVC profiles 1 to 3, and VP9 profile 0 at 8 bits and profile 2
at 10 bits, instead of every profile FFmpeg can decode.

## Tests

`ffmpeg_decoder_test` decodes the clips of `test/fixtures/decode/` (generated by `generate.sh` with `lavfi` sources
and libx264, libx265, libvpx, libopus, LAME and FFmpeg's own encoders, a few tens of kilobytes each, committed so that
blocking tests need no tool and no network). It covers:

- video output equal to the committed `ffmpeg -f framemd5` references for one, automatic and four threads. H.264, HEVC
  and VP9 are bit-exact, so these are golden hashes (ADR-0021). The references were produced by FFmpeg 8.0.1 and are
  decoder output, which does not depend on the FFmpeg version;
- B-frame reordering, presentation times, durations and the frame sizes and formats;
- audio equal to an in-process reference decode with the same libavcodec, the FLAC output equal to the MD5 inside its
  STREAMINFO, and priming trimmed;
- ALAC equal to the reference decode for each form of its configuration, and PCM in each of the four layouts equal
  to its input byte for byte, with the frames an edit list trims removed;
- flush with a new ticket, with no stale frame and the same frames as a reference decode of the tail;
- the grant rules, configuration changes, the unsupported 4:2:2 stream and the factory's candidates and errors;
- corruption: 24 seeded mutations (bit flips, truncation, zero fill of one to four samples) per clip for nine decoders
  (single threaded, because FFmpeg's own frame threading reports a data race under ThreadSanitizer on corrupt H.264 input),
  which must neither crash nor stall, and must report only errors of the documented kinds. Under the `asan` preset this
  catches memory errors in the wrapper and in libavcodec.

`ffmpeg_decoder_memory_test` is a separate binary so that it can measure the peak resident memory of its own process
(macOS and Linux; elsewhere only the refusals are asserted). It replays the five oversized-picture samples of the
fuzz regression corpus, among them the 823-byte HEVC sample whose 64 picture parameter sets make stock FFmpeg hold
about 1.4 GB on macOS, and crafted streams for the first five rows of the [picture guard](#picture-guard) table.
Each must be refused with the documented error while the peak of the process stays less than 64 MB above its peak
before the first attempt. The baseline is taken once for the process, not once for each attempt, because a peak is
a high-water mark: measured from the mark an earlier attempt left, a later attempt could grow by that much unseen.
The whole process peaks at about 13 MB for all of them together. Its last test allocates 256 MB and expects the measurement to show it,
which proves that the instrument would see a failure. With the guard bypassed, every one of these streams makes
FFmpeg adopt the oversized picture and its test fail.

`picture_guard_test` covers the size readers and the rewriting, and `picture_guard_fuzzer` checks on arbitrary
input that whatever the guard lets through splits again as Annex B, passes the guard unchanged, and holds no start
code inside a unit, no enhancement-layer unit and no SPS that is unreadable or above the limit.

`ffmpeg_decoder_fuzzer` sends one bounded arbitrary H.264 or HEVC sample through `FfmpegDecoder`, in Annex B or
length-prefixed form and with or without a codec configuration, with a two-million-pixel frame limit, so that the
reference pictures of a legitimate large stream stay inside the fuzzer's 2048 MB budget. Its `regressions` directory
holds the oversized-picture samples and the streams that would slip one past a guard that trusted FFmpeg's framing.
The fuzz preset builds only its decoder sources and FFmpeg's `avcodec` feature, without the desktop UI, renderer,
HTTP transport or full desktop port. The libFuzzer smoke and corpus replay cover both the decoder's sample-error
path and its frame output path.

## ITU-T decoder vectors

`test/conformance/manifest.yaml` records three remote ITU-T H.264.1 and H.265.1
vectors. The H.264 High and H.265 Main streams exercise 8-bit 4:2:0 output;
the H.265 Main 10 stream exercises 10-bit 4:2:0 output. When
`LUX_CONFORMANCE_ASSETS=ON`, CTest fetches each archive to a temporary
directory, verifies its SHA-256 and the published reference MD5, then compares
the FFmpeg decoder output with that MD5. The files are not cached or committed.
The decoder test runs with that directory as its working directory and accepts
bitstream paths only inside it, after resolving symlinks.

The selection omits the remaining standard vectors from routine tests. H.264
4:2:2, 4:4:4, scalable and multiview profiles are outside the selected 4:2:0
subset. H.264 High 10 and the other high bit-depth FRExt vectors are omitted
because those archives are substantially larger. H.265 profiles and chroma
formats beyond Main and Main 10 4:2:0, plus the remaining vectors in those
profiles, are omitted to keep the remote test set small. They remain available
from the ITU-T archives and are not claimed as covered by this test set.
