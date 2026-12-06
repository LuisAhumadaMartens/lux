# Lux

**Lux is a portable media player engine written in C++ that exposes an HTML5-shaped
(`HTMLMediaElement`) API on every platform** — the Web on every device with a browser, Android & Google TV, iOS, iPadOS & tvOS, and
desktop (macOS & Linux). It is inspired by the architecture of YouTube's living-room runtime
([Cobalt](https://github.com/youtube/cobalt) and its Starboard porting layer) and by
[VLC](https://www.videolan.org/)'s philosophy that *any* media you can point at should play.

Lux is **a player, not a platform**: no CMS, no backend, no accounts. Paste a URL, press play.

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](docs/adr/0041-releases-and-package-publication.md).

> **Status: M0 foundations.** The desktop build skeleton is available; playback is not implemented.
> The project is being designed in the open. Every significant decision is
> debated in a [definition issue](https://github.com/LuisAhumadaMartens/lux/issues?q=label%3Atype%3Adefinition)
> and recorded as an [Architecture Decision Record](docs/adr/). Follow progress on the
> [roadmap](docs/roadmap.md) and the [project board](https://github.com/users/LuisAhumadaMartens/projects/2).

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

## Building

The desktop skeleton builds as C++23 with C++20 public headers, using CMake 4.4+
and Ninja ([ADR-0009](docs/adr/0009-toolchain.md),
[ADR-0013](docs/adr/0013-cpp-language-standard.md)). With a bootstrapped vcpkg checkout and
`VCPKG_ROOT` set, run:

```sh
cmake --workflow --preset debug
cmake --workflow --preset release
```

Both workflows run a placeholder smoke test and an installed-package consumer
test. No third-party packages are added yet. See
[CONTRIBUTING.md](CONTRIBUTING.md#building-the-desktop-skeleton) for prerequisites,
sanitizers, local overrides and a manual build without vcpkg.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Design discussions happen in issues labelled
[`type:definition`](https://github.com/LuisAhumadaMartens/lux/issues?q=label%3Atype%3Adefinition).

## License

[Apache License 2.0](LICENSE). Third-party components keep their own licenses; see
[ADR-0010](docs/adr/0010-license-and-visibility.md) and
[ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md) for the dependency licensing policy.
