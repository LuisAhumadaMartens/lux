# Fuzz targets

Every parser of untrusted input has a libFuzzer target here
([ADR-0021](../../docs/adr/0021-testing-strategy.md#fuzzing-sanitizers-and-failure-handling)). One helper
registers a target; it then builds as a corpus-replay test on every compiler and, in fuzzing builds, as a
libFuzzer executable that CI runs with a fixed budget on every C++ pull request.

| Target | Exercises |
|--------|-----------|
| `byte_reader_fuzzer` | [`ByteReader` and `BitReader`](../../docs/architecture/byte-readers.md): every read, skip and Exp-Golomb decode, checked against a bit-by-bit reference model, including error codes and the unchanged cursor after a failure |
| `der_reader_fuzzer` | DER element framing, canonical encodings and bounded traversal |
| `x509_certificate_fuzzer` | X.509 certificate fields, Fulcio identity extensions and embedded certificate timestamps |
| `timestamp_token_fuzzer` | RFC 3161 timestamp responses, CMS tokens and encapsulated timestamp information |
| `clear_key_fuzzer` | The [ClearKey backend](../../docs/architecture/clear-key.md): `keyids` and `cenc` init data, JWK-set licences, and CENC `cenc` and `cbcs` sample layouts with arbitrary IVs, subsamples and patterns decrypted in place |
| `license_response_fuzzer` | [Licence server](../../docs/architecture/drm-licence-exchange.md) responses and requests: the JSON path that unwraps a base64 licence, with arbitrary paths, nesting, escapes and byte order marks, checked against `ReadJsonString` and the base64 decode; the configured licence request headers and the `Retry-After` value read from them; and the request body template |
| `codec_config_fuzzer` | Every [codec configuration parser](../../docs/architecture/codec-config.md): `avcC`, SPS, `hvcC`, VPS, `vpcC`, `av1C`, AV1 sequence headers, `AudioSpecificConfig`, `OpusHead`, `dOps`, `dac3`, `dec3`, FLAC, ALAC, PCM layout conversion, Annex B conversion, emulation-prevention removal and codec strings, checked for round trips and for the error codes |
| `picture_guard_fuzzer` | The [picture guard](../../docs/architecture/ffmpeg-decoders.md#picture-guard) in front of the desktop decoders: Annex B and length-prefixed H.264 and HEVC samples, `avcC` and `hvcC` records and AV1 OBUs. Whatever it lets through must split again as Annex B, pass the guard unchanged, hold no start code inside a NAL unit, no HEVC enhancement layer and no SPS that is unreadable or above the limit |
| `mp4_demuxer_fuzzer` | The [ISO-BMFF demuxer](../../docs/architecture/demuxers.md): progressive and fragmented MP4 files run through `Mp4Demuxer` to the end, followed by seek operations decoded from the fuzz input |
| `mp4_protection_fuzzer` | The CENC and PIFF protection boxes on their own: `pssh`, `sinf`, `seig` sample groups, `senc` with its entries turned into `EncryptionInfo`, `saiz`, `saio`, auxiliary sample information, and the `pssh` and PlayReady Object readers used for manifests. Seeds are boxes from the Shaka Packager fixtures, plus hand-built PIFF `senc` and PlayReady Object examples |
| `fmp4_fragment_fuzzer` | Fragmented MP4 boxes, samples and seek-map operations through the full read loop |
| `ts_demuxer_fuzzer` | MPEG-TS streams run through the full demuxer read loop, followed by seek operations decoded from the fuzz input |
| `ts_psi_fuzzer` | MPEG-TS packet framing, section assembly, PAT and PMT parsing, CRC handling and PES headers |
| `packed_audio_demuxer_fuzzer` | Packed ADTS, MPEG audio, AC-3 and ID3 audio streams run through the demuxer read loop |
| `flv_demuxer_fuzzer` | FLV files and live streams run through the [FLV demuxer](../../docs/architecture/flv-demuxer.md) read loop, the `onMetaData` script parser, the MPEG audio header parser and the VP9 key frame size reader, followed by seek operations decoded from the fuzz input |
| `mkv_demuxer_fuzzer` | WebM and Matroska files run through the full demuxer read loop, followed by seek operations decoded from the fuzz input |
| `ebml_fuzzer` | EBML variable-length integers, element headers and values, plus Matroska header, seek-head, info, tracks, cues and block-group handlers |
| `error_detail_fuzzer` | The bounded `ErrorDetail` payload decoder and the shared URL and text redactor ([errors](../../docs/architecture/errors.md)) |
| `manifest_fuzzer` | The [presentation model](../../docs/architecture/presentation-model.md) validator and builders: presentations built from bytes are validated, then checked for segment lookup invariants and refreshed, and the segment-template parser and the id encoder run on raw bytes |
| `dash_mpd_fuzzer` | The bounded DASH MPD XML parser, including nested Period, SegmentTemplate, SegmentList and SegmentBase data |
| `scte35_fuzzer` | SCTE-35 `splice_info_section` parsing from raw bytes and base64 (splice_insert, time_signal and segmentation descriptors, CRC, lengths), emsg handling and the pairing of signals into ad breaks |
| `dash_duration_fuzzer` | DASH `xs:duration` and `xs:dateTime` attributes, including calendar components and fractional seconds |
| `dash_template_fuzzer` | DASH identifier expansion for `$Number$`, `$Time$`, `$Bandwidth$`, `$RepresentationID$` and escaped dollar tokens |
| `dash_mpd_update_fuzzer` | Two DASH MPDs parsed and merged as a presentation refresh, including live SegmentTimeline windows |
| `dash_index_resolver_fuzzer` | DASH `sidx` segment-index parsing and resolution over box headers taken from the fuzz input |
| `vast_parser_fuzzer` | Bounded VAST XML parsing and mock-fetch wrapper resolution, including malformed and repeated wrapper responses |
| `vmap_parser_fuzzer` | VMAP parsing, VAST-as-preroll detection and schedule construction |
| `interstitial_asset_list_fuzzer` | The HLS Interstitial asset-list JSON parser ([ad scheduling](../../docs/architecture/ads-scheduling.md)): malformed JSON, escapes, decimal durations, nesting and size limits, and the query parameters built for every accepted asset |
| `vast_macro_fuzzer` | VAST macro expansion with known, unknown, repeated and malformed tokens |
| `settings_value_parser_fuzzer` | The settings `key=value` parser and type-aware value parser ([settings runtime](../../docs/architecture/settings.md)): every outcome is `InvalidArgument` or a value that satisfies its metadata and round-trips through its text form |
| `ass_parser_fuzzer` | The bounded ASS/SSA script, Matroska event-line glue and dialogue parser ([ASS subset](../../docs/architecture/ass-subset-renderer.md)): arbitrary script bytes produce only bounded cues with valid time intervals |
| `caption_font_fuzzer` | Desktop Matroska font attachment loading, shaping and glyph rasterisation. The seeds use the original square from the [desktop caption fixture](../antumbra/desktop_ui/captions/attached_font.mkv) as a TrueType font and as a collection with CFF and TrueType faces. |

| `cmsd_parser_fuzzer` | The CMSD-Dynamic response header parser ([segment fetching](../../docs/architecture/segment-fetching.md)): every outcome is an absent hint or a positive integer within the CTA-5004 integer range |
| `crypto_signature_fuzzer` | The desktop provider's signature verification ([cryptography](../../docs/architecture/cryptography.md)): an algorithm, a DER public key, a signature and a message cut from the fuzz input, which must produce a verdict and never crash |
| `url_parser_fuzzer` | The RFC 3986 [URL parser and reference resolver](../../docs/architecture/data-sources.md): parse/print stability, dot-segment removal and resolution of a base and a reference separated by a newline |
| `http_content_range_fuzzer` | The desktop `Content-Range` header parser: valid ranges round-trip and malformed ranges fail without a crash |
| `rtsp_message_fuzzer` | RTSP response, server-request and interleaved-frame parsing, SDP descriptions, `WWW-Authenticate` challenges and the sans-IO RTSP client state machine driven by framed fuzz input |
| `rtp_depacketiser_fuzzer` | The H.264, H.265, AAC and MPEG-TS RTP depacketisers over payloads framed from the fuzz input, with loss and marker flags taken from the framing byte |
| `rtp_packet_fuzzer` | RTP and RTCP packet parsing, the live-protocol jitter buffer and RTCP clock recovery over datagrams framed from the fuzz input |
| `rtmp_stream_fuzzer` | The RTMP play client (handshake, chunk stream, AMF0 commands, FLV output), the AMF0 reader and the `rtmp://` URL parser over reads framed from the fuzz input |
| `steering_manifest_fuzzer` | The JSON content-steering manifest parser: arbitrary bytes give a bounded manifest or an error |
| `theme_bundle_fuzzer` | The `.lux` bundle reader: arbitrary bytes give a bounded set of theme files or diagnostics, a valid result packs again, and the manifest validator reads it |
| `theme_compiled_fuzzer` | The reader of compiled themes, the data a player embeds: arbitrary bytes are refused or give a theme whose options, palettes, contexts and layouts can be selected |
| `lottie_import_fuzzer` | The `lux-theme import-lottie` converter: arbitrary bytes give animation tracks and decorations or a diagnostic per unsupported feature, for every animation slot, within the track and keyframe limits |
| `theme_colour_fuzzer` | Theme colours: any JSON value is read as a colour or rejected, and every accepted colour maps to finite channels from 0 to 1 in all three palettes |
| `theme_font_fuzzer` | Theme fonts: arbitrary bytes through the table-directory reader, the glyph-instruction scan and strip, the SPDX expression parser and the OpenType-Sanitizer-backed checks in both modes; an accepted font has at most 2048 glyphs and, in either mode, no glyph instructions |
| `theme_manifest_fuzzer` | The theme contract validator: a `theme.json`, a base token file and an icon cut from the fuzz input at NUL bytes, checked as an ordinary and as an official theme, which must give a verdict that agrees with the diagnostics and never crash. The seeds come from the [theme corpus](../../design/contract/corpus) and the official themes |
| `theme_resolver_fuzzer` | The runtime theme resolver: one fuzzed file replaces a file of an official theme (classic unless the script names another) or of the corpus base theme, and a fuzzed selection of contexts, palette, options and token overrides is resolved. A registered theme must resolve every selection without options or overrides in a context it offers, a published palette must hold finite colours from 0 to 1, and the palette must not decide whether a selection resolves |
| `theme_svg_fuzzer` | Theme SVG icons, including path data, basic shapes, and local paint references. The seeds include the icons and decorations of the official themes |
| `source_sniffer_fuzzer` | The [source-type sniffer](../../docs/architecture/data-sources.md#source-type-detection): the 4 KiB to 64 KiB budget, the need-more-bytes contract and that extension and `Content-Type` never override a signature |
| `png_decoder_fuzzer` | The PNG decoder behind the TTML image profile: corrupt chunks, deflate streams, filters, palettes and interlacing under tight size limits |
| `ttml_parser_fuzzer` | The bounded TTML parser: arbitrary XML bytes, secure rejection of DTD and entity declarations, depth limits and cue-count limits |
| `abr_trace_fuzzer` | CSV throughput and Mahimahi packet-delivery trace parsing for the [ABR simulator](../../docs/architecture/abr-simulation.md) |
| `srt_parser_fuzzer` | The untrusted SubRip parser: incremental bytes, UTF-8 and UTF-16 byte order marks, fallback encoding conversion, cue timing order and valid cue intervals. The Shift_JIS seed contains Bashō’s old pond haiku. The GB18030 seeds contain a couplet from Li Bai’s *Quiet Night Thought* and a subtitle with a supplementary-plane character. |
| `vertical_orientation_fuzzer` | The vertical text orientation segmenter: arbitrary bytes, including invalid and truncated UTF-8, must produce contiguous runs that cover the input exactly and alternate in orientation. |
| `webvtt_fuzzer` | The untrusted WebVTT file and incremental parsers, `wvtt` samples, timestamp-map metadata, cue timing and text sanitisation |
| `cea_decoder_fuzzer` | CEA-608 and CEA-708 caption byte pairs and service blocks decoded into cues |
| `hdr_sei_fuzzer` | HDR dynamic metadata and caption data extraction from H.264 and HEVC SEI payloads, in length-prefixed and Annex B form |
| `udp_rtp_fuzzer` | The desktop [UDP and RTP source](../../docs/architecture/data-sources.md#udp-and-rtp-sources): `udp://` and `rtp://` URL options within their bounds (RTP parsing and reordering are fuzzed by `rtp_packet_fuzzer`) |
| `srt_url_fuzzer` | The desktop [SRT source](../../docs/architecture/data-sources.md#srt-sources): `srt://` URL options within their bounds, the passphrase kept out of the URL, and every libsrt rejection reason mapped to an error |
| `ffmpeg_decoder_fuzzer` | One bounded arbitrary H.264 or HEVC sample through the desktop `FfmpegDecoder` wrapper, in Annex B or length-prefixed form and with or without a codec configuration, so libavcodec only ever sees what the [picture guard](../../docs/architecture/ffmpeg-decoders.md#picture-guard) let through |
| `hls_playlist_fuzzer` | HLS media and multivariant playlist parsing |
| `hls_attribute_list_fuzzer` | HLS attribute-list quoting, delimiters and typed values |
| `mp4_fragment_muxer_fuzzer` | The [web MSE fragmented MP4 muxer](../../docs/architecture/web-mse-player.md): arbitrary Annex B, length-prefixed and ADTS sample bytes split into one or two samples, which must mux to a non-empty segment or fail with `InvalidArgument` or `Unimplemented` |
| `hls_variable_substitution_fuzzer` | HLS query parameter, imported and local variable substitution |
| `hls_packed_audio_id3_fuzzer` | Packed MPEG audio framing and ID3 metadata emitted by HLS audio playlists |
| `hls_aes128_decrypt_fuzzer` | HLS AES-128 key declarations, IV parsing and encrypted playlist metadata |
| `hls_sample_aes_fuzzer` | [HLS SAMPLE-AES](../../docs/architecture/clear-key.md#hls-sample-aes-elementary-streams) decryption of H.264 NAL units, AAC ADTS frames, AC-3 syncframes and Enhanced AC-3 access units, with arbitrary IV lengths, and the ADTS, AC-3 and Enhanced AC-3 packed audio demuxers reading arbitrary bytes with a SAMPLE-AES frame decryptor installed |
| `hls_playlist_update_fuzzer` | HLS playlist refresh and live-window segment merging |
| `hls_delta_playlist_fuzzer` | LL-HLS delta playlist merging and blocking-reload request state |
| `scenario_fuzzer` | The `lux-cli --scenario` JSON reader and step validator ([scenario](../../docs/architecture/playback-evidence.md#scenario)): arbitrary bytes give either steps or an error message, never both, and never a crash |

The theme fuzzers take their official themes from [`themes/index.json`](../../themes/index.json), so a new official
theme becomes a seed without further changes. The build packs each one into a bundle with
`theme_bundle_seed_packer` as a seed for `theme_bundle_fuzzer`; no packed copy is committed.

## Layout

```text
test/fuzz/
  CMakeLists.txt                 registrations
  fuzz_target.h                  declares LLVMFuzzerTestOneInput
  replay_main.cc                 standalone replay driver
  <target>/
    <target>.cc                  the target
    <target>.dict                optional libFuzzer dictionary
    corpus/                      seed inputs
    regressions/                 minimized reproducers of fixed findings and boundary cases
  canary/                        deliberately failing targets (CI only)
```

Name targets in lower snake case ending in `_fuzzer`. Corpus files are small binary files committed with
the target; give hand-written seeds descriptive names. Never commit real stream URLs, credentials or
licence data.

The X.509 corpus contains the leaf certificate from the
[Sigstore Python GitHub Actions wheel bundle](https://github.com/sigstore/sigstore-python/blob/ded0b08b8b1c159704adf1adcade8f025e0879e3/test/assets/bundle_v3_github.whl.sigstore).
The DER and timestamp corpora contain the leaf certificate and the first RFC 3161 response from the
[Sigstore conformance Rekor v2 bundle](https://github.com/sigstore/sigstore-conformance/blob/c1624868f2fc2ad15a67159304d70e8d74703294/test/assets/bundle-verify/rekor2-happy-path/bundle.sigstore.json).
Each seed contains the bytes decoded from its base64 field in the pinned bundle.

Regenerate the demux seeds with `python3 test/fuzz/generate_demux_corpora.py`. The script builds small
PAT, PMT and EBML examples directly and wraps generated MP4, MPEG-TS and WebM fixtures. It also cuts the
protection boxes out of the encrypted Shaka Packager fixtures for `mp4_protection_fuzzer`, prefixed with the
parser selector and the IV size choice. Wrapped
demux inputs contain a selector, the `AL82` marker, a little-endian file-byte count, file bytes and
seek-operation bytes. The fuzz input provider separates those byte ranges; each seek byte selects a
time in the parsed seek map.

The HLS playlist seeds are small, synthetic reductions of Apple HLS example playlist structures. They retain
multivariant, audio-group, variable, encryption, date-range, sliding-window and low-latency part syntax without
copying stream URLs or media. The source examples are linked from [Apple's HLS streaming examples](https://developer.apple.com/streaming/examples/)
and the [Apple HLS authoring specification](https://developer.apple.com/streaming/hls-authoring-specification-for-apple-devices.html).

## Registering a target

```cmake
lux_add_fuzz_target(
  NAME byte_reader_fuzzer
  SOURCES byte_reader_fuzzer/byte_reader_fuzzer.cc
  CORPUS byte_reader_fuzzer/corpus byte_reader_fuzzer/regressions
  DICT byte_reader_fuzzer/byte_reader_fuzzer.dict
  LIBRARIES umbra::base)
```

`lux_add_fuzz_target` is defined in [`cmake/LuxFuzz.cmake`](../../cmake/LuxFuzz.cmake) and
is available wherever tests are built. Relative paths resolve against the calling `CMakeLists.txt`.

| Argument | Meaning |
|----------|---------|
| `NAME` | Target name, `<something>_fuzzer`. Required. |
| `SOURCES` | Sources that define `LLVMFuzzerTestOneInput`. Required. |
| `CORPUS` | One or more existing directories of inputs, read recursively: normally `corpus` and, once it has inputs, `regressions`. Required; together they must contain at least one file. |
| `DICT` | A libFuzzer dictionary file. Optional. |
| `LIBRARIES` | Libraries the target links, such as `umbra::base`. Optional. |

The helper always creates:

- `<NAME>_replay`, the sources linked with [`replay_main.cc`](replay_main.cc), and the CTest test
  `fuzz_replay.<NAME>` (label `fuzz_replay`). The driver collects every regular file under the corpus
  directories, sorts them, copies each into an exactly sized buffer (a non-null pointer even for an
  empty input, as libFuzzer passes) and calls the target once per input.
  It fails if it finds no inputs or cannot read one; a crash, sanitizer report or `std::abort` fails the
  test. It needs no libFuzzer, so corpora replay in `ctest` on every preset and every CI leg: GCC, Clang
  and Xcode, debug and release, and the ASan/UBSan and TSan builds.

With `LUX_FUZZING=ON` it also creates:

- `<NAME>`, the libFuzzer executable (`-fsanitize=fuzzer,address,undefined`), and the CTest test
  `fuzz_smoke.<NAME>` (label `fuzz_smoke`), which runs it with the smoke budget below.

Both are added to the `lux_fuzz` build target. The sources are compiled with Lux's usual target
options, so warnings, sanitizers and clang-tidy apply to them as to any test.

## Writing a target

```cpp
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "absl/status/statusor.h"
#include "fuzz_target.h"
#include "umbra/base/byte_reader.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  umbra::base::ByteReader reader(std::span<const std::uint8_t>(data, size));
  const absl::StatusOr<std::uint32_t> length = reader.ReadU32();
  if (length.ok() != (size >= 4) || reader.position() != (size >= 4 ? 4 : 0)) {
    std::abort();
  }
  return 0;
}
```

A target must accept any input, including an empty one, and be deterministic: no threads, clocks, real
sleeps, network, files or global state that survives a call. Check the parser's invariants and its
results against a simpler model where one exists, and call `std::abort()` when they are violated, so the
fuzzer finds logic errors as well as memory errors. Return 0.

## Fuzzing builds

The `fuzz` preset builds with upstream Clang, ASan and UBSan (`-fno-sanitize-recover=undefined`), libFuzzer
coverage instrumentation on every Lux target, and `LUX_PORT=none`, because no current target needs
the desktop port. Every Lux static library is also compiled with source-based profile counters (`-fprofile-instr-generate
-fcoverage-mapping`), so the module coverage report attributes lines to the parser libraries that harnesses link.
Its build preset builds only `lux_fuzz` and its test preset runs only the fuzz labels.
Configuration fails unless the compiler is upstream Clang that can link `-fsanitize=fuzzer`. Apple Clang
and GCC do not ship libFuzzer.

On Linux, use the LLVM major in [`tools/ci/llvm-major`](../../tools/ci/llvm-major) and its compiler-rt
package (`libclang-rt-<major>-dev` on Ubuntu) and select the instrumented dependency triplet, as CI does:

```sh
export CC=clang-21 CXX=clang++-21
cmake --preset fuzz -DVCPKG_TARGET_TRIPLET=x64-linux-asan
cmake --build --preset fuzz
ctest --preset fuzz
```

`cmake --workflow --preset fuzz` runs the same three steps with the host's default triplet, whose
dependencies are not instrumented.

On macOS, Homebrew LLVM's `clang` and `clang++` (from `brew --prefix llvm`) work as `CC` and `CXX`
only when its libc++ headers and sanitizer runtimes support the host. With LLVM 21.1.8 on macOS 27, its
libc++ does not compile against the macOS 27.2 SDK, and with the 26.5 SDK its ASan runtime hangs while
starting, so fuzz on Linux instead, for example in an Ubuntu 26.04 container. CI runs fuzzing builds only
on Linux; the macOS legs still replay every corpus.

## Smoke budget

`fuzz_smoke.<NAME>` runs [`tools/ci/run_fuzz_target.py`](../../tools/ci/run_fuzz_target.py), which starts
the target with a fixed budget, a fresh writable corpus directory under `build/fuzz/fuzz/<NAME>/`, and the
registered corpus directories after it, which libFuzzer only reads:

```text
<NAME> -runs=100000 -seed=1 -rss_limit_mb=2048 -timeout=10 -max_total_time=300 -print_final_stats=1
       -artifact_prefix=<reports>/<NAME>/ [-dict=<DICT>] <work corpus> <CORPUS>...
```

| Cache variable | Flag | Value | Why |
|----------------|------|-------|-----|
| `LUX_FUZZ_RUNS` | `-runs` | 100000 | Each target adds hundreds of new corpus units beyond its seeds. Most targets finish the whole budget in seconds to a few minutes on the CI runner, so their run is the same on every commit (measurements below). |
| `LUX_FUZZ_SEED` | `-seed` | 1 | A fixed seed makes a pull request's run reproducible from its commit. libFuzzer treats 0 as "random", so the seed must be positive. |
| `LUX_FUZZ_RSS_LIMIT_MB` | `-rss_limit_mb` | 2048 | About three times the largest measured peak, 672 MB, which ASan's shadow memory and quarantine dominate. Four targets at the limit use half the runner's 16 GB. |
| `LUX_FUZZ_TIMEOUT` | `-timeout` | 10 | No measured input takes a second; ten seconds flags a hang with a wide margin for a shared runner and keeps the timeout canary short. |
| `LUX_FUZZ_MAX_TOTAL_TIME` | `-max_total_time` | 300 | The slowest targets, the MP4 and packed audio demuxers, run at 43 and 29 executions per second on the CI runner, so `-runs` alone takes each of them 38 minutes or more. Five minutes, about 12,900 runs of `mp4_demuxer_fuzzer` on its own, still finds 401 of the 591 inputs that its whole `-runs` budget logged as `NEW`. With one target per CPU, even if all 36 targets reached the cap the smoke would take 45 minutes, so the job, its coverage reports and canaries stay within the 90-minute limit. |

Measured with `-print_final_stats=1` and `-runs=100000` without a time cap, one target at a time; every
CI run reports the same statistics in its job summary and `fuzz-reports` artefact. The CI runner is
GitHub's `ubuntu-26.04` image (4 x64 CPUs, 16 GB) with Clang 21.1.8 and `x64-linux-asan` dependencies,
at the image version the host column names; the container used the host's uninstrumented `arm64-linux`
dependencies.

| Target | Host | Seconds | exec/s | New units | Slowest unit (s) | Peak RSS (MB) |
|--------|------|---------|--------|-----------|------------------|---------------|
| `byte_reader_fuzzer` | CI runner, image 20261026.180.1 | 19.5 | 5263 | 701 | 0 | 486 |
| `error_detail_fuzzer` | CI runner, image 20261026.180.1 | 68.6 | 1470 | 914 | 0 | 496 |
| `ass_parser_fuzzer` | CI runner, image 20261101.186.1 | 30.5 | 3333 | 1676 | 0 | 454 |
| `ffmpeg_decoder_fuzzer` | CI runner, image 20261101.186.1 | 214.7 | 467 | 86 | 0 | 607 |
| `mp4_demuxer_fuzzer` | CI runner, image 20261101.186.1 | 2275.2 | 43 | 1963 | 0 | 672 |
| `byte_reader_fuzzer` | Ubuntu 26.04 container, 4 arm64 CPUs | 7.8 | 14285 | 723 | 0 | 481 |
| `error_detail_fuzzer` | Ubuntu 26.04 container, 4 arm64 CPUs | 26.9 | 3846 | 626 | 0 | 504 |

On image 20261101.186.1, `packed_audio_demuxer_fuzzer` had executed about 59,000 runs at 29 executions
per second when the 90-minute job limit cancelled it after 33 minutes, so the serial smoke run with
`-runs` alone no longer fits the job. CI therefore runs `ctest --preset fuzz --parallel "$(nproc)"`, one
target per CPU. Each target has its own work corpus, report directory and coverage profile directory, so
parallel runs share no state, and each target's `-seed` and `-runs` budget is unchanged by the
parallelism.

The timeout canary adds about 12 seconds, because libFuzzer checks the timeout every few seconds; the
other canaries finish in under a second.

The runner fails the test when libFuzzer reports a crash (including any ASan or UBSan error), a leak,
running out of memory (`-malloc_limit_mb` bounds a single allocation and `-rss_limit_mb` bounds total RSS) or a
timeout; when it exits with an error it does not recognise; when the corpus is missing or empty; or when it
stops before executing the whole `-runs` budget without reaching the time cap. It reads the time from
libFuzzer's final `Done <runs> runs in <seconds> second(s)` line, and a target that the cap ends without a
finding passes with the verdict `passed at the 300 s time cap`. A run that the cap ends depends on the
runner's speed, so its exact inputs are not reproducible from the commit; any finding still saves its
reproducer. Change a budget only with new measurements, and record them here.

Each run writes `libfuzzer.log`, `result.json` (budget, statistics, finding, whether the time cap ended
the run, and reproducers) and any `crash-`, `leak-`, `oom-` or `timeout-` reproducer to
`$LUX_FUZZ_REPORT_DIR/<NAME>/`, or to `build/fuzz/fuzz/reports/<NAME>/` when the variable is unset.
On failure it prints the log, the reproducer and the command that replays it. CI sets the variable,
summarises every `result.json` in the job summary with
[`tools/ci/summarize_fuzz.py`](../../tools/ci/summarize_fuzz.py) and uploads the whole directory as the
`fuzz-reports` artefact, whether or not the job passed.

The Linux fuzz job also combines source profiles from the six container targets. Its job summary shows
the file-level coverage table; the `fuzz-reports` artefact contains `demux-coverage.txt`, with detailed
line and function counts for review of box, EBML element and transport table handlers. The same artefact
contains separate line and function reports for each available text target under `text-coverage/`.

## Canaries

`LUX_FUZZ_CANARIES=ON` (fuzzing builds only) adds four deliberately broken targets in
[`canary/`](canary/), each registered as `fuzz_canary.<kind>` (label `fuzz_canary`) and run by the same
runner with the same budget and seed corpus:

| Test | Seeded bug | Proves |
|------|------------|--------|
| `fuzz_canary.crash` | Reads one byte past an input that starts with `FUZZ`; the seed is `FUZz`, so libFuzzer must mutate it (seed 1 finds it after 1286 runs) | Mutation, ASan, and a `crash-` reproducer |
| `fuzz_canary.leak` | Leaks an allocation for every non-empty input | LeakSanitizer and a `leak-` reproducer |
| `fuzz_canary.oom` | Allocates `LUX_FUZZ_RSS_LIMIT_MB` + 1 MiB | The memory limit and an `oom-` reproducer |
| `fuzz_canary.timeout` | Never returns for a non-empty input | `-timeout` and a `timeout-` reproducer |

`--expect <kind>` inverts the runner's verdict: a canary passes only if the run fails with exactly that
finding and saved the matching reproducer. After the real smoke run, CI reconfigures with canaries on and
runs `ctest --preset fuzz -L fuzz_canary`, so the uploaded `fuzz-reports` artefact always contains the
canaries' reproducers as evidence. Canaries are never built otherwise and are never replayed.

## Reproducing and fixing a finding

Download the `fuzz-reports` artefact, or run `ctest --preset fuzz -R '<NAME>'` locally with the same
toolchain, then replay the reproducer with the libFuzzer executable or the replay driver:

```sh
build/fuzz/test/fuzz/<NAME> <reproducer>
build/fuzz/test/fuzz/<NAME> -minimize_crash=1 -runs=10000 <reproducer>
build/debug/test/fuzz/<NAME>_replay <reproducer>
```

Fix the bug, then commit the minimised reproducer under `<target>/regressions/` with a descriptive name,
so `fuzz_replay.<NAME>` keeps it fixed on every compiler.

A finding in code that is already on `main` may be a vulnerability. Report it privately as
[SECURITY.md](../../SECURITY.md) describes instead of in a public issue or pull request, and delete its
workflow artefact once you have it: artefacts and logs of this public repository are public. The smoke
run's fixed seed and corpus normally reproduce a finding on the pull request that introduced it, so a
public reproducer usually concerns unmerged code. Longer scheduled fuzzing, corpus growth and private
crash triage are [#267](https://github.com/LuisAhumadaMartens/Lux/issues/267).

## Parser inventory

[`tools/ci/fuzz_inventory.json`](../../tools/ci/fuzz_inventory.json) maps every parser module to the targets that
exercise it. `python3 tools/ci/check_fuzz_inventory.py` runs in CI and fails when:

- a source under `umbra/demux`, `umbra/manifest`, `umbra/codec` or `umbra/drm`, or any source whose name says it parses,
  reads, sniffs or decodes untrusted bytes, is in no module and has no exemption;
- a module names a target that `test/fuzz/CMakeLists.txt` does not register, or a pattern that matches no file;
- a registered target belongs to no module or has no row in the table above;
- an exemption has no reason, or a module has an empty `fuzz_build_gap`;
- a `<target>/regressions/` directory holds inputs but no `lux_add_fuzz_target` call lists it as a `CORPUS`, so CI would
  never replay them.

With `--build-dir build/fuzz` the check also asks CTest which targets the configured `fuzz` preset registers. It fails
when a module without a `fuzz_build_gap` has a target the preset does not register, which is what happens when a
`if(TARGET ...)` guard in `test/fuzz/CMakeLists.txt` never holds in that preset. It also fails when a module keeps a
`fuzz_build_gap` although the preset now registers all its targets. The Continuous fuzzing workflow and the libFuzzer
smoke job pass the flag after they build.

Adding a parser therefore means adding a target, a table row and a module entry in the same change. An exemption
states why the source reads no untrusted bytes, or names the upstream project that fuzzes the code it wraps.

The `fuzz` preset builds no port, so the parsers that live in the desktop port and in `lux-cli` are built for it
separately: [`penumbra/desktop/parser_fuzz`](../../penumbra/desktop/parser_fuzz/CMakeLists.txt) builds the HTTP
`Content-Range` parser, the UDP and RTP source and the OpenSSL signature verifier, and
[`antumbra/apps/lux-cli/scenario_fuzz`](../../antumbra/apps/lux-cli/scenario_fuzz/CMakeLists.txt) builds the scenario
reader. A module whose targets still cannot be built there carries a `fuzz_build_gap` that says why; today those are
the desktop caption fonts, which need SDL3, FreeType and HarfBuzz, and the SRT source, which needs libsrt.

## Continuous fuzzing

The [Continuous fuzzing workflow](../../.github/workflows/fuzz-continuous.yml) builds the `fuzz` preset and runs
[`tools/ci/fuzz_batch.py`](../../tools/ci/fuzz_batch.py) against a corpus kept in the GitHub Actions cache. It does not
use ClusterFuzzLite, whose container build cannot be rehearsed without Docker; the batch runner reuses the verified
Linux Clang build instead.

| Trigger | Targets | Time for each target | Effect |
|---------|---------|----------------------|--------|
| Pull request or push to `main` that touches parser, fuzz or workflow paths | Targets whose parser modules the change touches, and every target when the harness changes | 120 s | A crash, leak, timeout or out-of-memory fails the job and uploads the reproducer as an artefact |
| Daily schedule, or manual dispatch | Every target, or the ones named in the dispatch input | 600 s, or the dispatch input | Merges new inputs into the cached corpus, prunes it, reports coverage for each parser module and opens an issue for each new finding |

The time for each target is an initial value to calibrate against the runner cost. The job summary lists the executions
and corpus size of every target and a coverage table: for each parser module, how many of its files the run reached and
the share of their lines covered. A module with no linked file reads "not linked".

A scheduled or manual run of every target also checks that each parser module was fuzzed. The job fails, and the summary
lists the module, when none of its targets is in the build, when no target links its sources or when no run reached
them. Modules with a `fuzz_build_gap` are listed as known gaps instead of failing the run.

[`test/fuzz/seeded`](seeded/proofs.json) holds patches that plant a known bug in a parser, each with the target that must
find it. [`tools/ci/fuzz_seeded_proof.py`](../../tools/ci/fuzz_seeded_proof.py) applies each patch, selects targets
from the patched files exactly as a pull request run does, rebuilds them, fuzzes for 120 s from an empty corpus and then
reverts the patch. The job fails when the selection misses the target or the run does not report the expected finding.
The proof runs on the daily schedule, on manual dispatch and on any change to the paths in
[`fuzz_seeded_paths.txt`](../../tools/ci/fuzz_seeded_paths.txt). A seeded patch must not need more than a few seconds of
fuzzing, so that a pass shows that code-change selection and reporting work rather than depending on luck.

`findings.json` gives each finding a `stage`: `fuzz` when libFuzzer reported it while fuzzing, and `prune` when the
corpus merge that follows a clean run reported it. The runner reads each log in bounded blocks and never holds it in
memory. On Linux a process started by a large parent begins with the parent's peak resident size, which libFuzzer
compares with `-rss_limit_mb`, so a runner that held a long log would make the merge report an out-of-memory that no
input caused, with no reproducer.

Findings follow [SECURITY.md](../../SECURITY.md) and [ADR-0021](../../docs/adr/0021-testing-strategy.md). A scheduled
run opens an issue labelled `fuzz-crash` with the target, the kind of finding and the SHA-256 of the reproducer, but no
stack trace or input. Reproducers from scheduled runs upload only when the repository variable
`LUX_FUZZ_UPLOAD_REPRODUCERS` is `true`; otherwise a maintainer dispatches the workflow with the target and a longer time
to rediscover the input. Once fixed, copy the minimised input to `test/fuzz/<target>/regressions/` and list that directory
as a `CORPUS` of the target so every CI run replays it; the inventory check fails if the directory is not listed. The
OSS-Fuzz application waits until the project meets its eligibility rules
([ADR-0021](../../docs/adr/0021-testing-strategy.md)).
