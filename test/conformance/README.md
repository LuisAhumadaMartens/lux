# Conformance assets

Conformance tests read their media from [`manifest.yaml`](manifest.yaml), a
versioned list of test streams with provenance, licence evidence and integrity
data, as [ADR-0021](../../docs/adr/0021-testing-strategy.md) requires. Large media
is referenced, never committed ([ADR-0012](../../docs/adr/0012-repository-topology-and-packaging.md)):
[`tools/conformance/assets.py`](../../tools/conformance/assets.py) downloads or
generates each asset into a local, content-addressed cache and verifies it.
Third-party works are credited on the generated
[attribution page](ATTRIBUTION.md).

## Entry kinds

| Kind | Source | Integrity | Where it runs |
|------|--------|-----------|---------------|
| `download` | A file fetched from one of its `urls`, tried in order. | `sha256` and `size` are required and checked while downloading and on every cache hit. | Blocking tests, once fetched. |
| `generated` | A committed FFmpeg `lavfi` script in [`generators/`](generators/). | The output is probed with `ffprobe` against `expected` (codecs, profile and level, dimensions, frame rate, frame count, sample rate, channels, duration). DASH generators write an MPD and its sibling segments; the cache retains the complete generated directory. Encoder versions change the bytes, so no digest is pinned. | Blocking tests, offline. |
| `remote` | A public HLS or DASH presentation streamed from its publisher. | The `urls` must answer with an HLS playlist or a DASH MPD. Live and moving content has no fixed digest or duration. | The **Probe remote conformance vectors** job only. |

## Manifest format

The manifest is a strict YAML subset, so the fetcher and CMake need only the
Python standard library: block mappings and sequences, one-line flow sequences
(`[a, b]`), double-quoted strings (escapes `\"` and `\\` only), decimal
integers, `true` and `false`. Comments, anchors, aliases, tags, block scalars,
flow mappings, single quotes, tabs, trailing spaces and plain scalars that YAML
would read as another type (`yes`, `null`, `1.5`, `2024-01-01`, `0x1f`, …) are
rejected with a line number; quote such strings. CI checks that PyYAML parses the
manifest to the same data.

The top level has three keys:

- `schema`: the format version, currently `1`. It changes only when the field
  layout changes; it is not a result identity. Results identify the manifest by
  the source revision ([ADR-0021](../../docs/adr/0021-testing-strategy.md)).
- `tags`: the tag vocabulary, mapping each tag to its meaning. Every declared
  tag must be used, and every used tag declared.
- `entries`: the cases.

Each entry has these fields:

| Field | Required | Meaning |
|-------|----------|---------|
| `id` | always | Stable lowercase identifier joined by hyphens, such as `tears-of-steel-stereo-opus`. Never reuse or rename an id. |
| `title` | always | Human-readable name. |
| `kind` | always | `download`, `generated` or `remote`. |
| `urls` | `download`, `remote` | Distinct `https` URLs. Downloads try them in order; every one must serve the same bytes. |
| `sha256`, `size` | `download` | Lowercase hex SHA-256 (quoted) and size in bytes, computed from a real download. |
| `file` | `download`, `generated` | File name inside the cache; the extension matters to some tools. |
| `generator` | `generated` | Script under `test/conformance/generators/` that writes its single argument. |
| `provenance` | always | Who made it, where it came from and its canonical location. |
| `licence` | always | See below. |
| `redistributable` | always | `true` only when the licence evidence grants asset-specific permission to redistribute these bytes. |
| `protocol` | always | `progressive`, `hls` or `dash`. |
| `container` | always | Container of the file or of the segments: `mp4`, `mov`, `ogg`, `flac`, `srt`, … |
| `codecs` | always | RFC 6381 `codecs` values (`avc1.4d401f`, `mp4a.40.2`); where none exists, the WebCodecs registry name (`mp3`, `opus`, `flac`) or the text format (`srt`, `wvtt`). Download and generated entries may only use codecs the media check maps to an FFmpeg decoder (`manifest.CODEC_PREFIXES` and `CODEC_NAMES`). |
| `tags` | always | Feature tags from the vocabulary. They must include the `protocol`; `generated` and `remote` are required exactly for those kinds, and `live` only appears on remote entries. |
| `platforms` | always | Platforms the expectation covers, from the [settings platform list](../../settings/meta-schema.toml). |
| `expected` | always | See below. |

`licence` has these fields:

- `url` (required): the licence text or the publisher's terms of use.
- `evidence` (required): the page that states those terms for this asset. A
  licence of the hosting site, tool or repository alone is not evidence.
- `spdx`: the SPDX identifier, or `LicenseRef-…`. Omit it when no licence is granted.
- `attribution`: the credit line the licence asks for. Required for every
  third-party entry.
- `notes`: exclusions and restrictions, such as excluded logos or "stream only".

`expected` describes the behaviour of a conforming player:

- `outcome` (required): `plays`, or `error` with `error` naming an
  [error catalogue](../../errors/catalogue.toml) entry such as `CodecUnsupported`.
- `duration`: `value` ticks of a `timescale` per second, so `17620` at `24` is
  17620 frames of 24 fps. Live entries have none.
- `tracks`: in stream order, each with `type` (`video`, `audio` or `text`), a
  `codec` from `codecs` and optional `width`, `height`, `frame_rate`
  (integer frames per second), `frames`, `sample_rate`, `channels` or `cues`.
  When `tracks` is present, every listed codec needs a track.

`text_golden_cases` registers rendered caption cases separately from media
stream entries. Each record names its format, source, PNG reference and the
style keys exercised by the case. The validator requires every supported text
format and every display style key to appear in the registered corpus, every
referenced PNG to exist in `test/antumbra/desktop_ui/golden/`, every
`caption_*.png` there to be registered, and `caption_golden_test.cc` to name
each golden. Formats and style keys that the desktop renderer cannot draw yet
are listed in `docs/architecture/text-golden-testing.md` instead of being
claimed here.

## Rules for adding an entry

1. Prefer a generated clip. Use third-party media only for behaviour a
   generator cannot produce.
2. Verify the licence on the publisher's own page and record that page as
   `licence.evidence`. Being reachable at a public URL, or being shipped with a
   tool, does not grant rights. If the terms are unclear, do not add a
   download; at most add a `remote` entry with `redistributable: false`, and
   ask in the pull request.
3. Downloads need verified redistribution permission (`redistributable: true`
   with a permissive or Creative Commons Attribution SPDX licence), because the
   cache, CI caches and mirrors copy the bytes.
4. Compute `sha256` and `size` from an actual download, and fill `expected`
   from the file, for example with
   `ffprobe -count_packets -show_streams -show_format`, then run
   `python3 tools/conformance/assets.py fetch --ids <id> --probe`.
5. Regenerate the attribution page with
   `python3 tools/conformance/assets.py attribution` and commit it.

## Fetching and verifying

```sh
python3 tools/conformance/assets.py validate
python3 tools/conformance/assets.py list --tags progressive,h264
python3 tools/conformance/assets.py fetch --tags progressive,h264
python3 tools/conformance/assets.py --offline fetch --tags generated
python3 tools/conformance/assets.py path --ids frame-numbered-h264-mp4
python3 tools/conformance/assets.py probe --tags remote
```

- **Selection.** `--tags a,b` selects the entries that have every listed tag,
  `--ids` names entries, and `--kind` filters by kind. Unknown tags, kinds or ids
  and empty selections are errors.
- **Cache.** `--cache`, else `LUX_ASSET_CACHE`, else
  `$XDG_CACHE_HOME/lux/assets` (default `~/.cache/lux/assets`).
  Downloads live at `sha256/<digest>/<file>`; generated clips at
  `generated/<id>/<recipe>/<file>`, where the recipe hashes the id and the
  generator script, so editing a script regenerates its clips. Files are written
  to `tmp/` and moved into place only after verification.
- **Integrity.** A digest or size mismatch fails with the entry id, the URL and
  both digests, and never leaves a file in the cache. A cached file is
  re-hashed on every use; a corrupt one is removed and fetched again.
- **Offline.** `--offline` or `LUX_ASSET_OFFLINE=1` forbids network access.
  Cached downloads and generated clips still work; an uncached download fails
  visibly. A second run is served from the cache without network access.
- **Retries.** Each URL gets `--attempts` tries (default 3) with exponential
  backoff of 1 s, 2 s, 4 s, … capped at 30 s, for connection errors and HTTP
  408, 425, 429 and 5xx. Other HTTP errors, integrity failures and local write
  errors move straight to the next URL. Redirects from `https` to another
  scheme are refused. `probe` checks download URLs with `HEAD`, falling back to
  a one-byte ranged `GET` when a server refuses `HEAD` or omits the length.
- **Exit status.** `0` success; `1` failure, including integrity, local errors
  and an uncached download in offline mode; `2` invalid manifest or selection;
  `77` when every source was only unreachable (a network outage after all
  retries, or `probe` in offline mode).
- **Generated clips.** A cached clip is re-probed on every use and regenerated
  when it no longer matches `expected`. A missing or failing `ffprobe` is
  reported as a tool error and leaves the cache alone.
- **Generated HLS playlists.** The generator may create its playlist and its
  referenced key and segment files beside the requested output. The cache keeps
  those files together, and `ffprobe` validates the playlist and selected media
  tracks. Live simulator fixtures are read for a bounded eight-second interval.

Generating clips needs `bash` and an FFmpeg build with `libx264` and the
`lavfi` sources on `PATH`, or set `FFMPEG` and `FFPROBE`. FFmpeg runs as a host
tool: it is not linked into or shipped with Lux, and its output is not
committed. CI installs the Ubuntu `ffmpeg` package for this.

## Synthetic clips

| Script | Entry | Content |
|--------|-------|---------|
| [`frame_numbered.sh`](generators/frame_numbered.sh) | `frame-numbered-h264-mp4` | 300 frames of 640x360 at 30 fps; FFmpeg's `testsrc` counter shows each frame's index. H.264 High 3.0 with a key frame every second and no B-frames. |
| [`tone.sh`](generators/tone.sh) | `tone-1khz-2khz-aac-m4a` | 10 s of 48 kHz stereo at -20 dBFS, 1 kHz on the left and 2 kHz on the right, in AAC-LC. |
| [`av_sync.sh`](generators/av_sync.sh) | `av-sync-flash-beep-h264-aac-mp4` | The frame counter with a full white frame on every 30th frame, and a one-frame (1600-sample) 1 kHz beep that starts at the same instant, for 10 s. |
| [`hls_fixtures.sh`](generators/hls_fixtures.sh) | `hls-aes128-generated`, `hls-discontinuity-generated`, `hls-timestamp-rebase-generated`, `hls-packed-audio-generated`, `hls-gap-generated`, `hls-byte-range-generated`, `hls-live-simulator-generated` | Short H.264/AAC HLS playlists with AES-128 encryption, discontinuities, a discontinuity between two encodes whose timestamps are an hour apart, packed AAC audio, a gap marker, single-file byte ranges and a bounded sliding-window simulator state. The playlist, key and media segments are generated into the local cache and are never committed. |
| [`stamped.sh`](generators/stamped.sh) | the `stamped-*` entries | Clips whose pictures carry a machine-readable frame stamp. See [Stamped clips](#stamped-clips). |

`testsrc` draws its counter with built-in segments, so no font is involved.

The built-in ad parser fixtures live in [`test/umbra/ads/fixtures/conformance/`](../umbra/ads/fixtures/conformance/).
They use Lux-authored XML to keep pull-request tests deterministic and
record the IAB and IMA source URLs without redistributing their response bodies.
The scheduled **Ad response drift** workflow compares the live IAB and IMA
sample responses with pinned digests and uploads a report when a response
changes structurally or cannot be reached. Rotating response URLs and opaque
identifiers are removed from the structural digest.

## Stamped clips

A stamped clip names the picture of every frame in the picture itself, so that a presentation log can be checked
against what was meant to be shown. The stamp is the 8 by 8 grid in the top-left quarter that the
[playback evidence design](../../docs/architecture/playback-evidence.md#frame-stamp) defines: a 32-bit word of
`10`, a 6-bit stream number and a 24-bit frame index in presentation order, followed by its complement. The rest
of the picture is FFmpeg's moving `testsrc2`, so inter prediction is exercised. The audio is a continuous tone, 1 kHz
on the left and 2 kHz on the right, whose first sample belongs to the first frame.
[`stamped.sh`](generators/stamped.sh) draws the stamp with FFmpeg's `geq` filter on an 8 by 8 picture that it scales
to the grid with nearest-neighbour sampling and overlays, and it decides the clip from the output file name.

The clips have closed GOPs and 48 kHz stereo audio. The short clips last 10 s.

| Entry | Content |
|-------|---------|
| `stamped-h264-aac-mp4` | H.264 High 3.0 and AAC in MP4, 30 fps, a key frame every 30 frames, no B-frames. |
| `stamped-h264-aac-ts` | The same in an MPEG transport stream. The video starts at 1920 ticks (21 333 µs), one AAC frame after zero, because the muxer cannot start the audio before zero. |
| `stamped-h264-aac-10min-mp4` | Ten minutes of 320 by 180 video at 25 fps in MP4, with 15 000 numbered frames and a key frame every second. |
| `stamped-vp9-opus-webm` | VP9 and Opus in WebM, 30 fps, a key frame every 30 frames. |
| `stamped-h264-aac-60fps-mp4` | H.264 High 3.1 and AAC in MP4, 60 fps, a key frame every 60 frames. |
| `stamped-h264-aac-bframes-mp4` | H.264 High 3.0 with up to three consecutive B-frames, so that decode order differs from presentation order. |
| `stamped-ladder-hls-ts`, `stamped-ladder-hls-fmp4`, `stamped-ladder-dash` | A ladder of three renditions for switch tests, as an HLS multivariant playlist with transport stream segments, one with fragmented MP4 segments, and a DASH presentation with a segment timeline. Rendition 0 is 320 by 180 at 400 kb/s, rendition 1 is 480 by 270 at 900 kb/s and rendition 2 is 640 by 360 at 1800 kb/s. Each frame carries its rendition number as the stream number. A key frame every 30 frames and two-second segments keep the segments of all renditions aligned. The audio is muxed into every HLS variant and is a separate adaptation set in the DASH presentation. |
| `stamped-rebase-hls-ts` | A single HLS media playlist that joins two separate H.264 and AAC encodes of 6 s and 4 s with `EXT-X-DISCONTINUITY`. The second encode starts at transport stream time 3600 s, an hour after the first, and its frame stamps and tone continue where the first ended. The first encode's last AAC frames end 37 ms after the playlist boundary, so the player discards 1792 audio frames at the join and the play-through test allows exactly that many. |

Each entry has an expectation for [`tools/evidence/check.py`](../../tools/evidence/check.py) in
[`evidence/<id>.expect.json`](evidence/): the frame rate, the frame count, the key frame interval and, for every
stream, the presentation time of frame 0 (`first_pts_us`) and, for a ladder, the `rendition` index. The `require`
list holds only `C0`; a test that plays the clip adds the rules it needs. The video starts at 0 for MP4, WebM
and DASH. Video starts at 21 333 µs in both the standalone transport stream and the multiplexed HLS transport
stream ladder, and at 21 354 µs in the multiplexed fragmented MP4 ladder. The separate-audio ladders start
video at 0 in transport stream and 21 029 µs in fragmented MP4.

### Ten-minute playback at half and double speed

The long runs play the complete ten-minute MP4 at each rate. At half speed playback takes about 20 minutes
and at double speed it takes about five minutes. Enable the long conformance tests before running them.

```sh
cmake --preset debug -DLUX_CONFORMANCE_ASSETS=ON -DLUX_CONFORMANCE_LONG_TESTS=ON
cmake --build --preset debug --target lux-cli
ctest --preset debug -R '^conformance[.]evidence[.]stamped-h264-aac-10min-mp4[.]'
```

### Reading the stamps back

A clip is accepted only if every stamp reads back. `frame_stamp_tool WIDTH HEIGHT` (built from
[`test/penumbra_reference_player/frame_stamp_tool.cc`](../penumbra_reference_player/frame_stamp_tool.cc)) reads 8-bit
luma frames from standard input and prints `<position> <stream> <frame>` for each frame whose stamp reads. It prints
nothing for a frame without a stamp and exits with 1 after the last frame; an unusable argument or a truncated frame
is exit 2 or 3. [`tools/conformance/verify_stamps.py`](../../tools/conformance/verify_stamps.py) decodes every video
track of a stamped entry with FFmpeg, passes the luma plane to the tool and checks that frame `n` of the track at
position `s` reads stream `s`, frame `n`, in presentation order and without a missing or extra frame. With
`--scale 320x180` it scales each picture down before reading it, as a small window or a browser does.

```sh
cmake --preset debug -DLUX_CONFORMANCE_ASSETS=ON
cmake --build --preset debug --target frame_stamp_tool lux-cli
ctest --preset debug -R '^conformance\.(stamps|desktop_playback)\.stamped-'
```

The tests `conformance.stamps.<id>` and `conformance.stamps.<id>.scaled` verify the read-back, and
`conformance.desktop_playback.<id>.<transport>` plays the clip with `lux-cli --headless` (a file for the
progressive clips, loopback HTTP for the ladders). Reading a DASH presentation needs an FFmpeg built with the `dash`
demuxer (`libxml2`). Some distributions, among them Homebrew's, omit it. Without it, no DASH entry can be generated or
verified, the existing ones included, and the read-back of the DASH ladder skips with exit 77.

## DASH addressing playback

[`dash_playback.py`](dash_playback.py) plays a DASH presentation with `lux-cli --headless --evidence` and checks the
evidence log: the player reports `ended` at the end of the presentation, and audio and, unless `--audio-only` is
given, video reach their sinks from the start to the end of the presentation, within 500 ms, with no lost records.
One test per addressing scheme runs offline:

| Test | Presentation | Scheme |
| --- | --- | --- |
| `conformance.dash_playback.dash-generated-segment-template` | FFmpeg `dash` muxer, one-second segments | `SegmentTemplate` with `$Number$` |
| `conformance.dash_playback.dash-generated-segment-timeline` | FFmpeg `dash` muxer, 2.1-second segments | `SegmentTemplate` with `$Time$` and `SegmentTimeline` |
| `conformance.dash_playback.dash-generated-segment-list` | The muxer output rewritten to the on-demand profile | `SegmentList` |
| `conformance.dash_playback.dash-generated-segment-base` | One fragmented MP4 file per track with a global `sidx` | `SegmentBase` with `indexRange` and `indexRangeExact` |

The generated presentations are served from a loopback server that answers range requests. The published DASH-IF
vectors `dashif-testvector-segmentbase`, `dashif-testvector-segmenttemplate-number`,
`dashif-testvector-segmenttimeline` and `dashif-testvector-multi-period` are played for a window of a few seconds
by tests of the same name. They stream from the publisher, carry the `network` label and skip with exit 77 unless
`LUX_RUN_REMOTE_DASH_PLAYBACK=1` is set. DASH-IF publishes no `SegmentList` vector in the manifest, so the generated
presentation is the only `SegmentList` check.

The same scheduled desktop conformance step plays
`conformance.dash_playback.dashif-livesim2-testpic-2s-multi-period-live` for just over six minutes.
This stream puts its period boundaries on whole minutes of the presentation timeline. The test requires audio
and video timestamps to meet within 1 ms at each of at least five shared boundaries. It also rejects playback
errors, port starvation, `waiting` or `stalled` events after playback starts, and pauses of more than
500 ms between consecutive outputs at either sink.

The windowed `conformance.dash_playback.dashif-livesim2-testpic-2s-stpp` test
downloads the first three segments of the [DASH-IF subtitle vector](https://livesim.dashif.org/vod/testpic_2s/Manifest_stpp.mpd)
to a temporary directory and serves them over loopback. It keeps the original
subtitle fragments and bounds the manifest to six seconds. The desktop player
must complete playback and present video and the authored caption for each
second at its corresponding media time. The test uses the same network
opt-in as the other published DASH vectors and requires a desktop display.

## Apple HLS examples

[`tools/conformance/apple_hls_playback.py`](../../tools/conformance/apple_hls_playback.py) plays every variant of
`apple-bipbop-advanced-ts-hls` and `apple-bipbop-advanced-fmp4-hls` through the desktop player. The transport stream
example carries its audio as packed AAC, AC-3 and E-AC-3 renditions, and the fragmented MP4 example offers the same
three codecs. The player picks one variant of a multivariant playlist by itself, so the tool reads Apple's playlist and
serves one reduced playlist per variant from a loopback server: the variant, the audio renditions of its audio group and
the subtitle and caption renditions. Every reference in it stays on Apple's servers, so no media is copied.

Each variant plays headless to 7 s using a [scenario](../../docs/architecture/playback-evidence.md). The player must
reach `playing` without an `error`. The evidence must show both presented video and rendered audio before the 6 s
segment boundary and after 6.5 s. The [expectation](apple_hls_playback.expect.json) also requires a complete log
(C0), current-generation output (C4), a valid state and event sequence (C10), and a `currentTime` that never decreases
(C12).

The output reports frame counts, audio continuity (C7), and rebuffering (C11) for each variant. Network delays and
the runner's decode capacity affect those results. The [A/V synchronisation harness](../av_sync/README.md) measures
synchronisation.

The basic 16:9 example uses the original master and a
[track selection scenario](scenarios/bipbop-audio-switch.json). It requests the first video quality before playback,
selects the alternate audio at 4 s, requests the second video quality at 15 s and returns to muxed audio at 26 s. SDL sends the
decoded stereo samples through a pipe. The test measures how often a 20 ms block contains sound. The muxed audio
contains a short tone each second. The alternate audio contains speech during the first few seconds of each ten-second
interval. The test checks for speech before and after the video selection and for the return of the tones. It also checks
that video output changes from rendition 0 to rendition 1 during the alternate audio and advances through both audio switches.

```sh
cmake --preset release -DLUX_CONFORMANCE_ASSETS=ON
cmake --build --preset release --target lux-cli
ctest --preset release -R '^conformance[.]apple_hls[.]' --output-on-failure
```

The `conformance.apple_hls.<id>` tests carry the `conformance`, `network`, and `slow` labels. A full run takes about
eight minutes. The tests skip with exit status 77 in offline mode or when the master playlist fetch exhausts its
network retries. Playback failures include the variant and its audio group in the report.

## Quality switches on published vectors

The two `quality_switch` cases stream a bounded prefix of each vector in the scheduled Apple HLS and DASH jobs.
Each case compares every presented timestamp with a golden timeline derived from FFprobe. It checks the rendition
record in effect for that frame and rejects a missing, repeated, or dropped frame, a seek, or a wait after startup.

| Vector | Segment boundaries tested | Golden video timeline |
| --- | --- | --- |
| Apple advanced fMP4 (AVC v2 and v3 with aud1) | 6, 12, and 18 s | 180 frames per segment at 30 fps. The first video PTS is 10.033333 s. The first stream to arrive sets the common decode origin, 9.956 s for audio or 10 s for video. |
| DASH-IF SegmentTemplate Number | 2, 4, 6, and 8 s | 48 frames per segment at 24 fps. Subtracting the MPD presentation time offset of 1024 ticks at 12288 Hz places frame zero at 0 s. |

The C9 evidence check compares the presented video with the audio sink's reported timing. ADR-0024 also
requires a calibrated measurement at the physical outputs for D-02 acceptance.

```sh
LUX_RUN_REMOTE_DASH_PLAYBACK=1 ctest --preset release -R '[.]quality_switch$' --output-on-failure
```

## CTest labels

Every entry is registered as the CTest test `conformance.asset.<id>`, labelled
`conformance` plus the entry's tags. Downloads and generated entries run
`assets.py fetch --ids <id>`; remote entries run `assets.py probe --ids <id>`
and report an outage as skipped (exit 77), never as a pass. Downloads are
required inputs, so any exit other than 0, including 77, fails their test, as
ADR-0021 requires for unavailable offline inputs. Each test is also
a fixture (`FIXTURES_SETUP conformance.asset.<id>`) that later conformance
tests can require.

The tests are registered but disabled unless the build is configured with
`-DLUX_CONFORMANCE_ASSETS=ON`, because they fetch media. Tag selection maps
directly to labels; anchor the expressions, since `ctest -L` matches regular
expressions and repeated `-L` options must all match:

```sh
cmake --preset debug -DLUX_CONFORMANCE_ASSETS=ON
python3 tools/conformance/assets.py fetch --tags progressive,h264
ctest --preset debug -L '^progressive$' -L '^h264$'
ctest --preset debug -L '^generated$'
```

The always-enabled `conformance_tools` label covers the manifest validation,
the attribution-page check, the tool unit tests and `conformance_tag_labels`,
which runs `ctest --show-only` for every tag and for `progressive,h264` and
fails unless the CTest label selection equals `assets.py list --tags`.

## Continuous integration

- **Validate conformance manifest** (blocking, part of `ci-ok`): validates the
  manifest, rejects a stale attribution page, runs the tool unit tests (a local
  `http.server` fixture, no real network) with PyYAML parity required, and
  generates and verifies every synthetic clip with `LUX_ASSET_OFFLINE=1`,
  then fails unless a second run serves every clip from the cache.
- **Apple HLS playback** builds the player on Linux and runs the `conformance.apple_hls` tests weekly and on demand.
- **Probe remote conformance vectors** runs on full CI and probes the remote streams and every download URL, then
  downloads and probes the downloads of up to 16 MiB. A failure reports an outage or link rot and fails `ci-ok`.

## Evidence tests

An evidence test plays a stamped clip with `lux-cli --headless --evidence`, checks the log it wrote with
[`tools/evidence/check.py`](../../tools/evidence/check.py) and passes when every required rule passes
([playback evidence](../../docs/architecture/playback-evidence.md)). They exist only with
`-DLUX_CONFORMANCE_ASSETS=ON` on a desktop build and need FFmpeg to generate the clips.

```sh
cmake --preset debug -DLUX_CONFORMANCE_ASSETS=ON
cmake --build --preset debug --target lux-cli
ctest --preset debug -R '^conformance\.evidence\.' --output-on-failure
```

### Adding a test

Declare it in [`CMakeLists.txt`](CMakeLists.txt):

```cmake
lux_add_evidence_test(NAME play_through CLIP stamped-h264-aac-mp4
  REQUIRE C0 C1 C2 C4 C5 C6 C7 C10 C11 C12 C13
  ALLOW clock_rate_ppm=70000)
```

- The test is named `conformance.evidence.<clip>.<NAME>` and has the label `conformance`. It needs the clip's
  `conformance.asset.<clip>` fixture, and its own name is a fixture that later tests can require.
- The clip's `evidence/<clip>.expect.json` states what the content is. `REQUIRE` adds the rules that decide the
  result to the ones that file requires, and `ALLOW key=value` sets a field of the expectation's `allow` object
  (a pair is written `av_offset_us=-60000,40000`). The merged expectation is saved with the run.
- `SCENARIO` is a scenario file that `lux-cli --scenario` applies, relative to this directory. `SET` passes a
  setting with `--set`. Headless playback selects software decoding (`decode.prefer_hardware=never`) so that
  stamps are readable. A progressive clip plays from a file URL and any other clip from a loopback HTTP server
  that answers range requests.
- `WINDOWED` uses the desktop window and the default decoder preference. Set `LUX_RUN_WINDOWED_CONFORMANCE=1`
  and keep the window visible. Hardware frames can lack readable stamps. The `windowed_plain` cases require
  at least 298 of 300 frames to reach the sink, playback completion and zero `waiting` events after startup.
  The two-frame allowance covers skips observed near startup when more than one frame is due for a refresh.
- `PLAIN_MANIFEST` serves the entry manifest at the extensionless path `/manifest` with media type `text/plain`.
  The `headless_plain` cases use this transport for the stamped HLS MPEG-TS and DASH ladders and check that
  all frames reach the sink in order without playback stalling. The DASH case is registered when the configured
  `ffprobe` supports the DASH demuxer. Set `FFPROBE` before configuring and running the tests if needed.
- `ATTEMPTS <n>` (default 3) repeats a run whose check fails, up to n times, and passes when one attempt passes: the
  rules measure real time, which a busy machine disturbs. A fault that is really there fails every attempt, and the
  earlier attempts stay in `attempt-<n>/` next to the last one. Playing tests take a lock, so that they do not
  disturb one another.
- A **negative test** takes the log of an earlier test of the same clip, edits it, and expects the checker to
  notice: `FROM play_through FAULT <fault> EXPECT_FAILED <rules>`. The faults are `drop-frame`,
  `duplicate-frame` and `audio-gap` (100 ms). It passes when the named rules fail, and fails when the checker
  accepts the edited log or fails other rules only.

- `NO_END` states that the run stops at a `quit` step before the clip ends, so C10 does not ask for `ended`.
- `CHECK_SEEKS all` requires logged seek targets and modes to match the scenario in order.
  `CHECK_SEEKS last` checks the final target and mode when a scenario intentionally coalesces seeks.
- `STREAM_SEQUENCE` gives the expected stamp stream for each segment in order.
  `FRAMES_PER_SEGMENT` gives the number of frames in each segment.
- `CLOCK_RATE_MILLIONTHS` gives C13 the expected playback rate for a fixed-rate run. The half-speed and
  double-speed scenarios set the rate before play. C13 checks the running clock reports that rate and measures
  its slope against monotonic time.
- `lux_make_seek_scenario(<name> SEED <n> COUNT <n> DURATION_US <us> OUT_VAR <variable> [SETTLE_MS <ms>] [PAUSED] [STORM] [MODE fast])`
  writes a scenario of seeks to pseudo-random positions at configure time with
  [`make_seek_scenario.py`](../../tools/evidence/make_seek_scenario.py), so the same seed gives the same seeks on
  every machine. The randomised seek tests in this file use it.

The [accurate seek scenario](scenarios/accurate-seek-mid-frame.json) plays the stamped H.264/AAC MP4
to 2 s, then seeks to 7.005 s. The target is inside both a video frame and an AAC packet. C3 checks
that the first presented frame after the seek contains the target. C8 requires the first rendered
audio span to start within one sample of the target. The
[ladder scenario](scenarios/accurate-seek-mid-frame-ladder.json) seeks the two stamped HLS ladders
(MPEG-TS and fMP4 segments, served over loopback HTTP) to 3 s, which falls inside a frame of every
rendition. Reverting the accurate-seek rules of the reference player fails all three tests.

The [switch scenario](scenarios/switch-at-every-boundary-ladder.json) cycles through the
three qualities of the stamped DASH and separate-audio HLS ladders while each segment plays. The
`switch_every_segment` tests require C0, C1, C2, C5, C11 and C14. Playback must reach the end with all
300 frames presented and zero drops. Each stamp must match the expected stream for its 60-frame segment.
Both HLS containers use the same scenario and share an AAC audio rendition, so the player can restart
the video track independently. The separate-audio fMP4 ladder uses Constrained Baseline and High at
320 by 180 for renditions 0 and 1, and High at 640 by 360 for rendition 2. The 0-to-1 transitions
exercise a profile change at fixed dimensions, and the 1-to-2 transition exercises a resolution
change within High. The asset check verifies the profiles and dimensions with ffprobe before playback.
In the separate-audio transport stream, the generator delays the audio input by the encoder's 1024
priming samples. The first encoded audio and video packets then both start at zero, whichever playlist
the player reads first. The original HLS ladders retain multiplexed audio and exercise the player's
automatic choices in `rendition_records`.

[`evidence_playback.py`](evidence_playback.py) is the driver. Its exit status is 0 for a pass, 1 for a failed
check and 2 for a mistake in the test itself. A player that crashes, is killed by a signal, exits with a failure
status or does not finish within its time limit gives a failed C0 whatever its log holds, because a partial log
could still look complete. [`test_evidence_playback.py`](test_evidence_playback.py) tests the driver with fake
players and runs without the assets.

### Seek tests

The seek tests of [#91](https://github.com/LuisAhumadaMartens/lux/issues/91) play a seek scenario and require the
rules that read seeks.

| Test | Clips | Scenario | Rules |
|------|-------|----------|-------|
| `seek_random_accurate_frames` | MP4, MPEG-TS, WebM | 200 accurate seeks while paused, 75 ms apart for MP4 and WebM and 200 ms apart for MPEG-TS | C3: the first frame is the one that holds the target |
| `seek_random_fast_frames` | MP4, MPEG-TS, WebM | 100 fast seeks while paused, 75 ms apart for MP4 and WebM and 200 ms apart for MPEG-TS | C3: the first frame is the key frame at `resolved_us`, at most one group of pictures from the target; C12 |
| `seek_random_fast_nearest_frames` | MPEG-TS | The same 100 targets with the nearest-key-frame setting | C3, C12 |
| `seek_storm_frames` | MP4, MPEG-TS, WebM | 100 accurate seeks with no wait, while paused | C3 for the last seek, C4: no frame of an old ticket after the new one |
| `seek_random_accurate_audio` | MP4, MPEG-TS, WebM | 200 accurate seeks while playing, 75 ms apart | C8: the first audio span starts within one sample of the target |

- Outside the storm, the scenario waits a fixed time on the monotonic clock after each seek. The first frame
  can arrive after `seeked`, and the next seek can replace it before it presents. `ALLOW replaced_seeks=<n>`
  bounds those replacements. The MPEG-TS random paused tests give timestamp bisection more time and require a
  frame for every seek. C3 and C8 report how many of the requested seeks produced output they could check.
- The seeks are made while paused for the frame tests, because a paused seek presents its frame when the player is
  ready, whereas a playing seek takes its first frame from a 60 Hz sink that can pass over a frame with less than
  one period left. The playing test requires C8. For a fast seek on MPEG-TS, the source can read buffered key
  frames or scan the stream for them before the port seeks.
- The positions stay below 9 s of the 10 s clips, so that no seek lands at the end.

### Values measured for the headless run

- `clock_rate_ppm=70000` (7 %) for C13. The headless audio device is SDL's dummy driver, whose clock runs 1 % to
  4 % slow against the monotonic clock on macOS (-13 800 to -37 600 ppm per presenting stretch measured on arm64),
  so the allowance leaves room for a slower machine. A windowed run with real audio keeps the clock within 300 ppm
  over a long clip, so a windowed test would keep the default.
- `clock_rate_ppm=100000` (10 %) for C13 in the ten-minute rate tests. Over ten minutes under load the dummy driver
  had a stretch 7.0 % slow at half speed (-70 018 ppm), 18 ppm outside the allowance for the short clips.
- `lateness_us=33333` for the 60 frames per second clip. The headless sink takes due frames on a 60 Hz timer, so a
  frame is taken up to one timer period after its time: the largest lateness measured was 20 600 µs, more than one
  frame at 60 frames per second.
- C9 reports the offset at the last software hop using the SDL dummy device's buffer latency. A delayed headless
  presentation can put an individual frame outside the −60 to +40 ms bounds. The [flash and beep capture
  tests](../av_sync/README.md) gate the measured marker offsets, including the ±20 ms steady-state target.

### Reading a failing run

Each run leaves its files in `<build>/test/conformance/evidence-runs/<clip>.<NAME>/`: `log.jsonl` (the evidence
log), `expect.json` (the merged expectation), `report.json` (every rule with its status, its message, and the log lines
it names), `report.txt` (the checker's output) and `lux-cli.log` (what the player printed). A failing test prints
the report and the player output. A line such as

```text
C1 failed (required): every frame once and in order: ticket 1: frame 20 is missing [lines 75, 80]
```

names the rule, what was wrong and the lines of `log.jsonl` to read. The rules are in
[playback evidence](../../docs/architecture/playback-evidence.md#rules-of-the-checker). The Linux GCC and macOS
build jobs upload the same directory in their reports artefacts.
