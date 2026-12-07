# Lux

**Lux is a portable media player engine written in C++ that exposes an HTML5-shaped
(`HTMLMediaElement`) API on every platform** — the Web on every device with a browser, Android & Google TV, iOS, iPadOS & tvOS, and
desktop (macOS & Linux). It is inspired by the architecture of YouTube's living-room runtime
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
| DASH, `SegmentTemplate`, over loopback HTTP | `lux-cli --headless http://127.0.0.1:…/segment-template.mpd` | Exits 0 and opens the audio output. |
| Local MP4, H.264 and AAC, 30 s or longer | `lux-cli --headless clip.mp4` | **Never finishes** ([#886](https://github.com/LuisAhumadaMartens/lux/issues/886)). |

What this does not show: headless mode uses a null video output and a dummy audio output and finishes faster
than real time, so these runs prove that the sources load, demux and decode to the end without an error, not
that a picture or sound was presented. Decoded output is checked by the decoder, pipeline and desktop
conformance tests, which match decoded frames and samples against reference decodes. A windowed run was not
confirmed in the unattended session that produced this status, so no screenshot is included. Captions are not
selected by `lux-cli` yet, and no ad or DRM path is reachable from it.

| Area | State | Detail |
|------|-------|--------|
| Containers | Partial | MP4 and fragmented MP4, MPEG-TS and Matroska/WebM demuxers, plus an FFmpeg fallback demuxer, with fixture and fuzz tests. |
| Video and audio codecs | Partial | H.264, HEVC, VP8, VP9, AV1 (dav1d), AAC, Opus, Vorbis, MP3, AC-3, E-AC-3 and FLAC decode in software and match reference output in tests. Hardware decode and HDR are planned. |
| Progressive playback | Partial | Works for short files; the 30 s hang above and seek accuracy beyond unit tests remain open ([M1](https://github.com/LuisAhumadaMartens/lux/milestone/2)). |
| HLS | Partial | Playlist parsing and TS and fMP4 segments play through `lux-cli`. Live refresh, packed audio and alternate renditions are in open pull requests or issues. |
| DASH | Partial | `SegmentTemplate` plays through `lux-cli`; `SegmentBase` and multi-period are partly built; live and adaptive switching are not finished. |
| Adaptive bitrate | Partial | Bandwidth estimation and selection logic exist with simulation tests; end-to-end switching on the conformance set is not shown. |
| Text tracks | Partial | WebVTT, SubRip, TTML/IMSC, an ASS/SSA subset and CEA-608/708 parse or decode with unit and golden tests. Desktop caption rendering is partial and `lux-cli` does not select tracks. |
| Ads | Partial | VAST 4 parsing, ad scheduling, media-file selection and beacons are built and tested. They are not wired into `lux-cli`. IMA, DAI and SGAI are planned. |
| DRM | Planned | M9. |
| Desktop (macOS) | Partial | `lux-cli` with an SDL window and the desktop UI renderer; headless mode is the verified path. |
| Desktop (Linux) | Partial | Built and tested by the CI workflow; not run for this status. |
| Web | Partial | WASM build, JavaScript bindings and an MSE source-buffer queue build in CI. The live demo at [lux.cat](https://lux.cat/) currently serves the documentation only. |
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

Leave out `--headless` to open the desktop window. Run the build, every test and the installed-package consumer
test with `cmake --workflow --preset debug`. [docs/apps/lux-cli.md](docs/apps/lux-cli.md) lists the options.
The commands above were run on macOS arm64 only; the Linux steps are the same and are exercised by CI.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Design discussions happen in issues labelled
[`type:definition`](https://github.com/LuisAhumadaMartens/lux/issues?q=label%3Atype%3Adefinition).

## License

[Apache License 2.0](LICENSE). Third-party components keep their own licenses; see
[ADR-0010](docs/adr/0010-license-and-visibility.md) and
[ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md) for the dependency licensing policy.
