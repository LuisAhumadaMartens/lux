# Documentation

| Start here | Contents |
|------------|---|
| [Vision](vision.md) | Why Lux exists, goals and non-goals |
| [Architecture overview](architecture/overview.md) | Umbra, Penumbra and Antumbra, and how a frame flows |
| [Headless UI](architecture/ui.md) | The `umbra::ui` state machine, ViewModel, focus and tests |
| [Theme folders and bundles](architecture/theme-bundle.md) | How `umbra::theme` reads a theme folder or a `.lux` bundle, its format, its content rules and its limits |
| [Compiled and runtime themes](architecture/compiled-and-runtime-themes.md) | Why a player embeds themes that `lux-theme` resolved at build time, and when to load themes at run time |
| [Desktop UI renderer](architecture/desktop-ui.md) | The SDL_GPU renderer that draws the ViewModel on desktop: layout, text, icons, input and tests |
| [C++ with CMake](guides/cpp-cmake.md) | Build, install and play a file with the public C++ player API |
| [The web](guides/web.md) | Build the engine and play a stream in a `<lux-player>` element |
| [Apple platforms](guides/apple.md) | Build the XCFramework, add it to a Swift package and observe a player |
| [lux-cli](guides/lux-cli.md) | Build the command-line player, play a stream and read the result |
| [Sample videos](sample-videos.md) | Render, encode and lay out the clips served from `media.lux.cat`, with their credits |
| [A/V sync capture](guides/av-sync-capture.md) | Measure flash and beep timing with an iPhone in Slo-mo |
| [HLS, DASH and live](guides/live-streaming.md) | Load a stream, hold a live latency and use low-latency mode |
| [Text and captions](guides/text-and-captions.md) | Add and show text tracks and apply caption preferences |
| [Quality, tracks and buffering](guides/quality-tracks-and-buffering.md) | Steer rendition selection, pick audio and video tracks, tune the buffer and read the statistics |
| [HDR and colour](guides/hdr.md) | How PQ and HLG video is shown or tone-mapped, and the settings that steer it |
| [Accessibility](guides/accessibility.md) | Captions, audio description, keyboard, screen readers and reduced motion, by platform |
| [Troubleshooting](guides/troubleshooting.md) | Read an error, turn on logs, record evidence and narrow a failure down |
| [IMA DAI on the web](guides/ima-dai-web.md) | Play an IMA DAI stitched stream with snapback through `@lux.cat/player/ima` |
| [IMA client-side ads on the web](guides/ima-ads-web.md) | Load the IMA SDK, request ad tags and read break and ad events through `@lux.cat/player/ima-ads` |
| [Network protocols](guides/network-protocols.md) | Play RTMP, RTSP, SRT, UDP and RTP sources, with their addresses, credentials and settings |
| [DRM and encrypted streams](guides/drm.md) | Play encrypted HLS and ClearKey content, choose a key system and fetch licences |
| [Ads](guides/ads.md) | The ad models, what works today, the ad settings and the controls rules during an ad |
| [Performance](guides/performance.md) | Measure a session, choose decoders, size memory and the web bundle, and see what is not measured yet |
| [Versioning and migration](guides/versioning-and-migration.md) | What each surface promises, how a name is retired and what to check when you upgrade |
| [Design your own theme](guides/designing-a-theme.md) | Turn a copy of an official theme into your own: colours, layouts, icons, options, contrast, checking and packing |
| [Theme icons](guides/theme-icons.md) | Which icons a theme can replace, the accepted SVG, colour, parts and the AirPlay and Cast buttons |
| [Theme fonts](guides/theme-fonts.md) | The font order, how to bundle a face, the rules it must pass and how `lux-theme pack` subsets it |
| [Animating a theme](guides/animating-a-theme.md) | The animation slots and primitives of the planned theme format, with worked examples and limits |
| [Signing a theme](guides/signing-a-theme.md) | How a theme author will sign releases from Lux 1.0, what becomes public and what a player shows |
| [Roadmap](roadmap.md) | Milestones M0–M11, their exit criteria and where things stand |
| [What works today](https://github.com/LuisAhumadaMartens/Lux#what-works-today) | The verified state of playback, by area |
| [Compatibility](compatibility.md) | Target support matrix per platform |
| [Glossary](glossary.md) | Every term and acronym used in the project |
| [How we work](process.md) | Definitions → ADRs → issues → code |
| [Testing guide](testing.md) | Test kinds, CTest labels, deterministic time and the flaky-test policy |
| [Decisions (ADRs)](adr/README.md) | Accepted architecture decisions |
| [C++ API reference](https://lux.cat/api/cpp/) | Generated reference for the installed C++ headers ([sidecars](https://github.com/LuisAhumadaMartens/Lux/tree/main/docs/api/cpp)) |
| [TypeScript API reference](https://lux.cat/api/typescript/) | Generated reference for the web SDK |
| [Research](research/) | Sourced studies behind the decisions |
