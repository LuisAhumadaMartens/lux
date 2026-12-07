# Lux

**Lux is a portable C++ media player engine designed around an HTML5-shaped
(`HTMLMediaElement`) API.** It targets the web, Android and Google TV, iOS, iPadOS and tvOS, and
desktop (macOS and Linux). It is inspired by the architecture of YouTube's living-room runtime
([Cobalt](https://github.com/youtube/cobalt) and its Starboard porting layer) and by
[VLC](https://www.videolan.org/)'s philosophy that *any* media you can point at should play.

Lux is **a player, not a platform**: no CMS, no backend, no accounts. Paste a URL, press play.

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](docs/adr/0041-releases-and-package-publication.md).

[![CI](https://github.com/LuisAhumadaMartens/lux/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/LuisAhumadaMartens/lux/actions/workflows/ci.yml?query=branch%3Amain)
[Documentation](https://lux.cat/) · [Roadmap](docs/roadmap.md) · [Milestone progress](https://github.com/LuisAhumadaMartens/lux/milestones)

> **Status: early development. Desktop playback of local and HTTP files exists but is not yet reliable, and
> no end-user release exists.** M0 (foundations) is complete. M1 to M5 are partly built: the engine, the
> desktop port and `lux-cli` can demux, decode and drive a player, while several acceptance criteria remain open.
> Every significant decision is debated in a
> [definition issue](https://github.com/LuisAhumadaMartens/lux/issues?q=label%3Atype%3Adefinition)
> and recorded as an [Architecture Decision Record](docs/adr/).

## What works today

Checked on `main` (commit ce6b9a0, 6 December 2026) on macOS arm64 with the `debug` preset. The full debug
workflow passed (3,434 tests, none failing). Beyond the tests, `lux-cli` was built from a clean worktree and run
as follows:

| Source | Command | Observed |
|--------|---------|----------|
| Local MP4, H.264 and AAC, 10 s | `lux-cli --headless clip.mp4` | Exits 0 in about 0.2 s. One run in about 40 failed with `LUX-3001` under machine load. |
| Local MP4 with `--start 2` | `lux-cli --headless --start 2 clip.mp4` | Exits 0. |
| HLS, MPEG-TS segments, over loopback HTTP | `lux-cli --headless http://127.0.0.1:…/index.m3u8` | Playlist and all five segments requested, exits 0. |
| HLS, fMP4 segments, over loopback HTTP | same | Exits 0. |
| DASH, `SegmentTemplate`, over loopback HTTP | `lux-cli --headless http://127.0.0.1:…/segment-template.mpd` | Exits 0 and opens the dummy audio output. |
| Local MP4, H.264 and AAC, 30 s and 60 s test clips | `lux-cli --headless clip.mp4` | Both hung during the test ([#886](https://github.com/LuisAhumadaMartens/lux/issues/886)). |

Headless mode uses null video output and dummy audio output. These runs measured exit status,
HTTP requests and, for DASH, the audio output opening. Complete decoding, seek accuracy, and video and audio
presentation still need end-to-end verification. The decoder and pipeline tests check decoded output separately.
Windowed playback and captions remain unverified in these runs.

| Area | State | Detail |
|------|-------|--------|
| Containers | Partial | MP4 and fragmented MP4, MPEG-TS and Matroska/WebM demuxers, plus an FFmpeg fallback demuxer, with fixture and fuzz tests. |
| Video and audio codecs | Partial | Desktop software decode paths cover H.264, HEVC, VP8, VP9, AV1 (dav1d), AAC, Opus, Vorbis, MP3, AC-3, E-AC-3 and FLAC. Hardware decode and HDR are planned. |
| Progressive playback | Partial | Short MP4 smoke runs exit successfully. The hang above and seek accuracy beyond unit tests remain open ([M1](https://github.com/LuisAhumadaMartens/lux/milestone/2)). |
| HLS | Partial | TS and fMP4 headless smoke runs exit successfully. The engine can switch fMP4 video variants in tests. Live refresh, packed audio and broader rendition coverage remain open. |
| DASH | Partial | The `SegmentTemplate` headless smoke run exits successfully. `SegmentBase` and multi-period support have focused tests. Live and adaptive playback still need wider verification. |
| Adaptive bitrate | Partial | Bandwidth estimation and selection logic exist with simulation tests; end-to-end switching on the conformance set is not shown. |
| Text tracks | Partial | WebVTT, SubRip, TTML/IMSC, an ASS/SSA subset and CEA-608/708 parse or decode with unit and golden tests. Desktop caption rendering is partial and `lux-cli` does not select tracks. |
| Ads | Partial | VAST 4 parsing, ad scheduling, media-file selection and beacons are built and tested. They are not wired into `lux-cli`. IMA, DAI and SGAI playback integration is planned. |
| DRM | Partial | Key-system and session interfaces exist. Protected playback is planned for M9. |
| Desktop (macOS) | Partial | `lux-cli` with an SDL window and the desktop UI renderer; headless mode is the verified path. |
| Desktop (Linux) | Partial | Built and tested by the CI workflow; not run for this status. |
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
| Ads | Google **IMA** (client-side VAST/VMAP), **DAI/SSAI**, **SGAI** (HLS interstitials); built-in VAST 4/VMAP on desktop; Open Measurement–safe overlays |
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
The commands above were verified on macOS arm64. CI builds and tests Linux with the CMake presets.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Design discussions happen in issues labelled
[`type:definition`](https://github.com/LuisAhumadaMartens/lux/issues?q=label%3Atype%3Adefinition).

## License

[Apache License 2.0](LICENSE). Third-party components keep their own licenses; see
[ADR-0010](docs/adr/0010-license-and-visibility.md) and
[ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md) for the dependency licensing policy.
