\file penumbra/interface/interface.h
Version of the Penumbra port contract.

\namespace penumbra
Penumbra interface: the value types and hooks shared by Umbra and the platform ports.

These headers use only the C++20 standard library and never include Umbra or platform headers. The abstract
player, component and platform-hook interfaces that use these types are internal and not installed; the
[port contract](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/architecture/port-contract.md)
documents every call, and [media types](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/architecture/media-types.md)
explains the design of the value types.

\var penumbra::kApiVersion
Version of the port contract, currently 41.

Version 2 replaced the decoder factory calls with decoder candidates and added the HTTP transport and stream-provider interfaces to the port. Version 3 added port-provided audio and video buffer budgets and a normal memory-pressure signal. Version 4 added the optional fallback-demuxer slot to the port. Version 5 added VP8, Vorbis and Theora codec identifiers. Version 6 added H.264, HEVC and AAC sample framing to StreamInfo. Version 7 adds the optional AES-128-CBC crypto provider to the port. Version 8 carries H.273 colour, HDR static metadata and Dolby Vision configuration in `VideoInfo`, and HDR dynamic metadata on encoded samples. Version 9 adds `PlayerConfig.allow_preroll` and `Port::SetControlTaskRunner` for control-sequence binding and preroll before playback. Version 10 adds pitch-preservation control, the initial playback rate and audible playback-rate bounds. Version 11 adds the caption preference provider and change observer. Version 12 adds sibling-file enumeration to byte-stream providers. Version 13 adds the post-quantum TLS mode to the HTTP transport. Version 14 adds a per-instance CA bundle to the default port. Version 15 adds the audio preference provider. Version 16 adds PlayerState::kStarved and fixes the meaning of kReady and kPresenting. Version 17 adds track truncation. Version 18 adds the presentation timeline: `Timeline`, `PlayerConfig::timeline` and `Player::SetTimeline`. Version 19 adds `HttpMetrics::network_interval`, the time a response body spent crossing the network. Version 20 adds the display settings: `DisplayRateMatch`, `DisplaySettings`, `PlayerConfig::display` and `Player::SetDisplaySettings`. Version 21 adds `CryptoProvider::CreateAes128Cipher`, an optional raw AES-128 cipher for CENC decryption. Version 22 adds `Port::GetDeviceMemorySignals`, which reports the device memory signals for memory profile selection. Version 23 adds `OutputModes`, `DecodingCapability::output_modes` and `PlayerConfig::output_mode`, with which Umbra commits one output mode for a load. Version 24 adds the optional URL player: its capabilities, configuration and media description, the `MediaChanged` event and the network and source error categories. Version 25 adds `PortLimits::may_refuse_start` and defines a transient permission-denied platform error as a refused start. Version 26 adds `CryptoProvider::ComputeHash` and `HashAlgorithm`, an optional one-shot MD5 and SHA-256 digest that RTSP Digest authentication uses. Version 29 adds the platform playback request, `PlaybackRequested`, and the audio session settings: `AudioSessionSettings`, `PlayerConfig::audio_session` and `PlaybackControl::SetAudioSessionSettings`.
Version 27 adds `AudioSink::OutputLatencyIncludesQueue` so the reference player can recognise queue timing for an audio read.
Version 28 adds `HashAlgorithm::kSha384` and `CryptoProvider::VerifySignature`, an optional strict verification of ECDSA P-256, ECDSA P-384 and Ed25519 signatures.
Version 29 adds `PlaybackRequested`, the event with which a port asks Umbra to pause or resume playback.
Version 30 adds `SubtitleCharsetConverter` and `Port::GetSubtitleCharsetConverter`, an optional strict conversion of Shift_JIS and GB18030 subtitle bytes to UTF-8.
Version 31 adds `Port::SetVideoOutput` and `VideoFrameSource::TakeDueFrameAhead`, with which an embedder gives the port its video window.
Version 32 adds `VideoFit` and `DisplaySettings::fit`, the value of the setting `ui.video.fit` that a presenter applies to the picture.
Version 35 adds `PlaybackRateSupport` and `PortLimits::playback_rates`.

Version 37 adds `VideoFill`, `VideoColour` and `DisplaySettings::fill`, the solid fill that a presenter draws where the picture does not, and `FrameSampling` with `VideoSink::GetFrameSampling` and `PlaybackSnapshot::frame_sampling`, the port capability that tells Umbra whether it can read the presented picture back.
Version 38 adds `VideoFilterStack` and `VideoFill::filter`, the filter stack that an ambient fill applies to its copy of the picture.
Version 39 adds `VideoFilterEffect` and `VideoFilterStack::effect`, the registered effect that a filter stack names beside its built-in fallback.
Version 40 adds `PlayerConfig::enqueue_ahead`, the media time a port queues ahead of the render clock.
Version 41 adds `EncodedSample::protected_content`, the mark of a sample in a load that reached Umbra encrypted, which stays set when Umbra decrypts the sample itself, so its pictures stay protected.
PlayerConfig::api_version, UrlPlayerConfig::api_version and PortLimits::api_version must equal it, and a port rejects a mismatch with
`kInvalidArgument` instead of guessing a compatible layout. A source-incompatible change, such as a new pure
virtual method, changed ownership or thread semantics, or a changed enumerator meaning, increments it. There is
no stable binary ABI: Umbra and the ports are rebuilt together with one toolchain.
