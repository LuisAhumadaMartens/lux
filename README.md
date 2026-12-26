<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="brand/banner-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="brand/banner-light.svg">
    <img src="brand/banner-light.svg" width="1280" alt="Lux">
  </picture>
</h1>

**Lux is a portable C++ media player engine designed around an HTML5-shaped
(`HTMLMediaElement`) API.** It targets the web, Android and Google TV, iOS, iPadOS and tvOS, and
desktop (macOS and Linux). It is inspired by the architecture of YouTube's living-room runtime
([Cobalt](https://github.com/youtube/cobalt) and its Starboard porting layer) and by
[VLC](https://www.videolan.org/)'s philosophy that *any* media you can point at should play.

Lux is **a player, not a platform**: no CMS, no backend, no accounts. Paste a URL, press play.

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](docs/adr/0041-releases-and-package-publication.md).

[![CI](https://github.com/LuisAhumadaMartens/Lux/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/LuisAhumadaMartens/Lux/actions/workflows/ci.yml?query=branch%3Amain)
[![Coverage](https://codecov.io/gh/LuisAhumadaMartens/Lux/graph/badge.svg)](https://codecov.io/gh/LuisAhumadaMartens/Lux)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/LuisAhumadaMartens/Lux/badge)](https://scorecard.dev/viewer/?uri=github.com/LuisAhumadaMartens/Lux)
[Documentation](https://lux.cat/) · [Roadmap](docs/roadmap.md) · [Milestone progress](https://github.com/LuisAhumadaMartens/Lux/milestones)

> **Status: early development. Desktop playback of local and HTTP files exists but is not yet reliable, and
> no end-user release exists.** M0 (foundations) is complete. M1 to M5 are partly built: the engine, the
> desktop port and `lux-cli` can demux, decode and drive a player, while several acceptance criteria remain open.
> Every significant decision is debated in a
> [definition issue](https://github.com/LuisAhumadaMartens/Lux/issues?q=label%3Atype%3Adefinition)
> and recorded as an [Architecture Decision Record](docs/adr/).

## What works today

Checked on `main` on macOS arm64 with the `debug` preset: the rows from the first to the conformance vectors at
commit 18b60b9 (7 December 2026), the Bip Bop 16:9 playback row at commit c65e6fe (8 December 2026), and the seek rows
at commit ab65502 (10 December 2026).
`lux-cli` was built from a clean worktree following the quick start below and run on generated H.264 and AAC
clips, with `--stats` printing the dropped-frame count. The HLS rows use streams that `ffmpeg` segmented from a
10 s H.264 and AAC clip, served from a loopback HTTP server:

| Source | Command | Observed |
|--------|---------|----------|
| Local MP4, 10 s | `lux-cli --headless --stats clip.mp4` | Exits 0 after 10.8 s, 0 dropped frames, dummy audio output opened. |
| Local MP4, 60 s | `lux-cli --headless --stats clip.mp4` | Exits 0 after 64.5 s (the dummy audio driver runs a few per cent slower than real time), 0 dropped frames, `timeupdate` positions increase to 60.0 s. |
| Local MP4, 10 s, windowed | `lux-cli --stats clip.mp4` | Exits 0 after 11.1 s, 0 dropped frames, Core Audio output opened. |
| Local MP4, 60 s, windowed | `lux-cli --stats clip.mp4` | Exits 0 after 60.9 s, 0 dropped frames, Core Audio output opened, `timeupdate` positions increase to 60.0 s. |
| Video-only MP4 and audio-only M4A, 8 s, forward goal 1 s | `lux-cli --headless --stats --set buffer.forward_goal_ms=1000 clip.mp4` | Exit 0 after 8.1 s and 8.8 s, 0 dropped frames, `timeupdate` positions increase to the end. |
| Local MP4 with `--start 8` | `lux-cli --headless --start 8 clip.mp4` | Exits 0 after 2.3 s, the remaining part of the clip. |
| Local WebM (VP9 and Opus) and MPEG-TS, 5 s | `lux-cli --headless --stats clip.webm` | Both exit 0 after 5.5 s, 0 dropped frames. |
| DASH, `SegmentTemplate` with a timeline, loopback HTTP | `lux-cli --headless --stats http://127.0.0.1:…/manifest.mpd` | Exits 0 after 10.8 s, 0 dropped frames. |
| HLS media playlist, TS or fMP4 segments, loopback HTTP | `lux-cli --headless --stats http://127.0.0.1:…/index.m3u8` | Both exit 0 after 10.9 s for a 10 s stream, 0 dropped frames, dummy audio output opened. |
| HLS multivariant playlist (two TS renditions), loopback HTTP | `lux-cli --headless --stats http://127.0.0.1:…/master.m3u8` | Exits 0 after 10.9 s, 0 dropped frames, dummy audio output opened. |
| HLS TS media and multivariant playlists, windowed | `lux-cli --stats http://127.0.0.1:…/index.m3u8` | Exit 0 after 10.6 s and 10.5 s, 0 dropped frames, Core Audio output opened. |
| HLS TS media playlist with `--start 8` | `lux-cli --headless --start 8 http://127.0.0.1:…/index.m3u8` | Exits 0 after 3.9 s, the remaining part of the stream. |
| Conformance vector: Apple Bip Bop advanced fMP4 HLS (600 s, remote), `--start 592` | `lux-cli --headless --stats --start 592 https://devstreaming-cdn.apple.com/…/img_bipbop_adv_example_fmp4/master.m3u8` | Exits 0 after 14.3 s, `timeupdate` positions increase to 600.0 s, 32 dropped frames, dummy audio output opened. |
| Conformance vector: Apple Bip Bop 16:9 HLS (1,800 s, remote), `--start 1792` | `lux-cli --headless --stats --start 1792 https://devstreaming-cdn.apple.com/…/bipbop_16x9_variant.m3u8` | Exits 0 after 16 s, `timeupdate` positions increase to 1,800.045 s, 0 dropped frames ([#990](https://github.com/LuisAhumadaMartens/Lux/issues/990) is fixed). Played from the start for 100 s, no decoder error was printed; the full 30 minutes were not played. |
| Conformance vectors: DASH-IF livesim2 `testpic_2s` VOD (3,600 s), DASH-IF `MultiRatePatched` (594 s), Akamai Big Buck Bunny 30 fps (634.6 s) and the DASH-IF audio-only `SegmentBase` vector (653.8 s), remote, `--start` 8 to 10 s before the end | `lux-cli --headless --stats --start 3590 https://livesim.dashif.org/vod/testpic_2s/Manifest.mpd` | Each exits 0 after 9 to 12 s, `timeupdate` positions increase to the duration, 0 dropped frames, dummy audio output opened. |
| Conformance vector: DASH-IF multi-period (two periods, 594 s), `--start 586` | `lux-cli --headless --stats --start 586 https://dash.akamaized.net/dash264/TestCases/5a/nomor/1.mpd` | Exits 0 after 9.2 s, positions increase to 594.0 s, 0 dropped frames. Crossing the period boundary in real time was not run to the end. |
| Seeks, local MP4, 20 s | `lux-cli --headless --stats --scenario paced.json --evidence log.jsonl clip.mp4`, eight accurate seeks from `tools/evidence/make_seek_scenario.py --seed 7 --count 8 --duration-us 18000000 --settle-ms 600`, each followed by 600 ms of playback | Exits 0 after 5 s. The evidence log shows `seeking` and `seeked` for every seek, each resolved to its target. In one run the first frame presented after three of the seeks started 10 ms after the target, because the frame that covered the target had been dropped as late (3 frames dropped, the behaviour tracked in [#1050](https://github.com/LuisAhumadaMartens/Lux/issues/1050)). A repeat run of the same scenario presented a frame covering the target after all eight seeks and dropped none. |
| Seeks, local MP4, 20 s, burst | `lux-cli --headless --stats --scenario burst.json clip.mp4`, 12 accurate seeks, each after the `seeked` event of the previous one | Exits 0 after 5 s, `seeking` and `seeked` for every seek, every seek resolves to its target, 0 dropped frames. |
| Seeks, Bip Bop 16:9 HLS (1,800 s, remote) | `lux-cli --headless --stats --scenario hls.json --evidence hls.jsonl https://devstreaming-cdn.apple.com/…/bipbop_16x9_variant.m3u8`, five accurate seeks 2.5 s apart (1,054 s, 164 s, 1,709 s, 595 s, 668 s) | Exits 0 after 13 s. The first frame after four of the seeks covers the target; after the seek to 1,709 s it starts 96 ms later, in two runs. In that run 11 consecutive frames were dropped as late about 0.4 s after the seek to 164 s; another run dropped none. |
| Seeks, DASH-IF livesim2 `testpic_2s` VOD (3,600 s, remote) | `lux-cli --headless --stats --scenario dash.json --evidence dash.jsonl https://livesim.dashif.org/vod/testpic_2s/Manifest.mpd`, five accurate seeks 2.5 s apart (444 s, 1,174 s, 2,469 s, 115 s, 998 s) | Exits 0 after 14 s, 0 dropped frames, the first frame after every seek covers the target. In an earlier run the first frame after the seek to 444 s started 8 ms after the target and one frame was dropped as late. |

Headless mode uses null video output and dummy audio output. Exit status, elapsed time, dropped frames and,
where noted, the audio output opening were observed. The remote conformance vectors were played near their end
with `--start`, so those rows exercise one seek at startup, not a full run. Seek rows use the scenario files described in [docs/apps/lux-cli.md](docs/apps/lux-cli.md) and the presentation
timestamps in the evidence log; the A/V synchronisation after a seek, and whether every decoded frame is presented
over a long run, were not measured here, and the decoder, pipeline and A/V synchronisation tests check those
separately. No screenshot is included because a screen capture on the verifying machine returned a black image.
The seek rows depend on timing: repeat runs of one scenario differ in which seeks present a frame after the target
and in how many frames are dropped.

Captions were not exercised in `lux-cli`: scenarios select audio and quality tracks but not text tracks, and
`lux-cli` does not select captions on its own. They were observed in the [web demo](https://lux.cat/demo/) instead.
With the Apple advanced fMP4 Bip Bop vector playing in headless Chromium, setting the first English text track to
`showing` made its active cue "Bip!" at about 6 s and "Bop!" at about 11 s, the player drew "Bop!" over the video
at the bottom, and setting the track back to `disabled` cleared the cues.

| Area | State | Detail |
|------|-------|--------|
| Containers | Partial | MP4 and fragmented MP4, MPEG-TS and Matroska/WebM demuxers, plus an FFmpeg fallback demuxer, with fixture and fuzz tests. |
| Video and audio codecs | Partial | Desktop software decode paths cover H.264, HEVC, VP8, VP9, AV1 (dav1d), AAC, Opus, Vorbis, MP3, AC-3, E-AC-3 and FLAC. The macOS port can select VideoToolbox when available. HDR output is planned. |
| Progressive playback | Partial | MP4, WebM and MPEG-TS files play in real time in the runs above. Seeks resolve to their targets in the runs above, but an accurate seek can present the frame after the target ([#1050](https://github.com/LuisAhumadaMartens/Lux/issues/1050)) and drop frames as late. A/V synchronisation over long runs remains open ([M1](https://github.com/LuisAhumadaMartens/Lux/milestone/2)). |
| HLS | Partial | Media and multivariant playlists with MPEG-TS or fMP4 segments play in real time with audio in the runs above. The engine can switch fMP4 and MPEG-TS video variants in tests. The Apple fMP4 vector and the Bip Bop 16:9 vector (with an alternate audio rendition) play to their end after a seek, and seeks within the 16:9 vector were observed. Live playlists and a full real-time run of a vector remain open. |
| DASH | Partial | A `SegmentTemplate` stream plays in real time in the run above, and four remote DASH-IF and Akamai vectors (`SegmentTemplate`, `SegmentBase`, multi-period, one-hour VOD) play to their end after a seek, and seeks within the one-hour VOD were observed. Live playback and a full real-time run of a vector remain open. |
| Adaptive bitrate | Partial | Bandwidth estimation and selection logic exist with simulation tests; end-to-end switching on the conformance set is not shown. |
| Text tracks | Partial | WebVTT, SubRip, TTML/IMSC, an ASS/SSA subset and CEA-608/708 parse or decode with unit and golden tests. English captions on the Apple fMP4 vector were shown and cleared in the web demo. Desktop caption rendering has golden tests, and `lux-cli` does not select tracks. |
| Ads | Partial | VAST 4 parsing, ad scheduling, media-file selection and beacons are built and tested. They are not wired into `lux-cli`. IMA, SSAI and SGAI playback integration is planned. |
| DRM | Partial | Key-system and session interfaces exist. Protected playback is planned for M9. |
| Desktop (macOS) | Partial | `lux-cli` with an SDL window and the desktop UI renderer; windowed and headless runs of local MP4 files were observed to play in real time. |
| Desktop (Linux) | Partial | Built and tested by the CI workflow. On Ubuntu 26.04 with GCC 15, the quick start below built `lux-cli` and played a short H.264 MP4 test fixture headless, with exit 0 (commit de709a5). Linux playback of HLS, DASH and seeks was not observed. |
| Web | Partial | CI builds WebAssembly and runs JavaScript and MSE tests. [lux.cat](https://lux.cat/) hosts the documentation. |
| iOS, iPadOS, tvOS | Partial | The engine slices build in the Apple packaging workflow; there is no player yet. |
| Android and Google TV | Planned | M6. |
| Windows | Unsupported | The engine builds; there is no support commitment ([ADR-0031](docs/adr/0031-windows-support-scope-and-toolchain.md)). |

*Working* means verified on `main` as described above, *partial* means built but with open acceptance criteria,
and *planned* means not started. Per-milestone detail is in the [roadmap](docs/roadmap.md).

## Goals

| Area | Target |
|------|--------|
| Streaming | Progressive (MP4, TS, MKV/WebM), **HLS**, **DASH**, **LL-HLS**, **LL-DASH**; native `rtmp`, `rtsp`, `srt`, `udp` |
| Codecs | H.264/AVC, H.265/HEVC, VP9, AV1 · AAC, Opus, AC-3/E-AC-3, FLAC, MP3 · HDR10/HLG |
| Text | WebVTT, SubRip (`.srt`), ASS/SSA, TTML/IMSC1, CEA-608/708 |
| Ads | Google **IMA** (client-side VAST/VMAP), **SSAI** (stitched streams, including IMA DAI), **SGAI** (HLS Interstitials); built-in VAST 4/VMAP on desktop; Open Measurement–safe overlays |
| DRM | ClearKey/CENC → Widevine, FairPlay, PlayReady through each platform's native path |
| Platforms | Desktop (macOS, Linux) → Web (every device: desktop, phone, tablet, TV) → Android & Google TV → iOS, iPadOS & tvOS |
| UI | One design source of truth (design tokens) + shared headless UI logic + native renderers; styled fullscreen, including during ads |
| Settings | Every tunable lives in **one settings schema**, generated for every language and documented automatically |

## Architecture

Lux is organised in three layers, named after the regions of a shadow — from the hidden core
outwards to where light becomes visible:

```mermaid
flowchart TB
  subgraph Antumbra["Antumbra — user-facing"]
    SDK["SDK bindings: TS · Swift · Kotlin · C++"]
    UI["UI renderers: Web Components · SwiftUI · Compose · Desktop"]
    Tokens["Design tokens + playground"]
    Apps["Demo apps"]
  end
  subgraph Umbra["Umbra — portable C++ engine"]
    API["HTMLMediaElement-shaped API (+ MSE/EME semantics)"]
    Core["Pipeline · clock · A/V sync · sources · ABR · demux · text · AdManager · settings · UI state machine"]
  end
  subgraph Penumbra["Penumbra — porting layer"]
    Desk["Desktop: FFmpeg/dav1d · SDL3"]
    Web["Web/WASM: MSE · WebCodecs · EME · IMA HTML5"]
    And["Android/Google TV: MediaCodec · AAudio · MediaDrm · IMA"]
    Apple["Apple: VideoToolbox · AVFoundation · FairPlay · IMA"]
  end
  Antumbra --> Umbra --> Penumbra
```

| Layer | Role | Analogy |
|-------|------|---------|
| **Umbra** | Platform-agnostic C++ engine (C++23 inside, C++20 public headers). Knows nothing about any OS. | Cobalt's media stack |
| **Penumbra** | Porting layer: decoders, renderers, audio sinks, networking, DRM, ad SDK bridges. | Cobalt's Starboard |
| **Antumbra** | Everything a user or integrator touches: SDKs, UI, demo apps, design tokens. | The app |

Read more in [docs/architecture/overview.md](docs/architecture/overview.md).

## Documentation

Browse the documentation, with navigation and search, at
[lux.cat](https://lux.cat/). The site is built from
`docs/` and deployed on every push to `main`.

- [Vision & non-goals](docs/vision.md)
- [Glossary](docs/glossary.md) — including the *SubRip* vs *Secure Reliable Transport* "SRT" collision
- [Architecture overview](docs/architecture/overview.md)
- [Roadmap](docs/roadmap.md) and [compatibility matrix](docs/compatibility.md)
- [Architecture Decision Records](docs/adr/)
- [Research notes](docs/research/) — Cobalt/Starboard, iOS fullscreen & IMA, SSAI/SGAI, low latency
- [How we work](docs/process.md) — definitions, ADRs, labels and the board

## Building and playing

`lux-cli` builds as C++23 with C++20 public headers, using CMake 4.4+ and Ninja
([ADR-0009](docs/adr/0009-toolchain.md), [ADR-0013](docs/adr/0013-cpp-language-standard.md)). You need
Xcode 26.6 or newer on macOS, or GCC 15 or Clang 21 on Linux, plus a bootstrapped vcpkg checkout. The first
configure builds FFmpeg, SDL3 and the other dependencies, which takes a while; set `VCPKG_DEFAULT_BINARY_CACHE`
to reuse them. See [CONTRIBUTING.md](CONTRIBUTING.md#building-the-desktop-skeleton) for prerequisites,
sanitizers and local overrides.

```sh
git clone https://github.com/microsoft/vcpkg.git ../vcpkg
../vcpkg/bootstrap-vcpkg.sh -disableMetrics
export VCPKG_ROOT="$(cd ../vcpkg && pwd)"
cmake --preset debug
cmake --build --preset debug --target lux-cli
build/debug/antumbra/apps/lux-cli/lux-cli --headless path/to/clip.mp4
```

Leave out `--headless` to open the desktop window. Use `cmake --workflow --preset debug` for the configured
debug test suite. [docs/apps/lux-cli.md](docs/apps/lux-cli.md) lists the options.
On macOS arm64, the quick start ran from a fresh worktree at ab65502 with a new vcpkg checkout and a vcpkg binary
cache, and played a short MP4 fixture headless. A [GitHub Actions run on Ubuntu 26.04](https://github.com/LuisAhumadaMartens/Lux/actions/runs/48097266156)
executed every command from a fresh checkout after installing the prerequisites in
[CONTRIBUTING.md](CONTRIBUTING.md#building-the-desktop-skeleton). It built the dependencies from source and played the
same MP4 fixture headless.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Design discussions happen in issues labelled
[`type:definition`](https://github.com/LuisAhumadaMartens/Lux/issues?q=label%3Atype%3Adefinition).

## License

[Apache License 2.0](LICENSE). Third-party components keep their own licenses; see
[ADR-0010](docs/adr/0010-license-and-visibility.md) and
[ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md) for the dependency licensing policy.
