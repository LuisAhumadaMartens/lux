# Architecture Decision Records

Settled decisions. Open questions live in
[definition issues](https://github.com/LuisAhumadaMartens/Lux/issues?q=label%3Atype%3Adefinition); see
[how we work](../process.md).

| # | Decision | Status |
|---|----------|--------|
| [0001](0001-record-architecture-decisions.md) | Record architecture decisions, debate them in definition issues | Accepted |
| [0002](0002-portable-engine-porting-layer-html5-api.md) | One portable C++ engine behind a porting layer, with an HTMLMediaElement-shaped API | Accepted |
| [0003](0003-layer-naming.md) | Name the layers Umbra, Penumbra and Antumbra | Accepted |
| [0004](0004-web-output-hybrid-mse-webcodecs.md) | Web output: MSE by default, WebCodecs + WebGL fallback | Accepted |
| [0005](0005-drm-scope.md) | DRM in stages: ClearKey/CENC, then platform DRM | Accepted |
| [0006](0006-platform-order.md) | Platform order: Desktop → Web → Android/Google TV → Apple (platform scope superseded in part by [0031](0031-windows-support-scope-and-toolchain.md)) | Accepted |
| [0007](0007-ui-architecture.md) | UI: design tokens + headless UI state machine + native renderers | Accepted |
| [0008](0008-ads-architecture.md) | Ads: vendor-neutral AdManager, IMA per platform, built-in VAST/VMAP (ad model names fixed by the [glossary](../architecture/ad-insertion-models.md)) | Accepted |
| [0009](0009-toolchain.md) | Toolchain: C++20, CMake presets, vcpkg, Google style, GoogleTest, Abseil (language standard superseded by [0013](0013-cpp-language-standard.md)) | Accepted |
| [0010](0010-license-and-visibility.md) | Public, Apache-2.0, LGPL/permissive-only dependencies | Accepted |
| [0011](0011-sources-open-network-stream.md) | Accept any typed source URL (VLC "Open Network Stream") | Accepted |
| [0012](0012-repository-topology-and-packaging.md) | One repository, modular packages per ecosystem, apps as thin reference embedders | Accepted |
| [0013](0013-cpp-language-standard.md) | Build with C++23, keep public headers at C++20, allow library features one by one | Accepted |
| [0014](0014-dependency-and-licensing-policy.md) | Permissive dependencies, platform-constrained weak copyleft and reproducible licence review (web restriction superseded in part by [0036](0036-web-output-selection-and-ffmpeg-wasm-addon.md)) | Accepted |
| [0015](0015-threading-and-task-runners.md) | Order engine work on sequenced task runners | Accepted |
| [0016](0016-penumbra-port-contract.md) | Define the port contract as a push-model player with a shared reference implementation | Accepted |
| [0017](0017-settings-schema-and-configuration.md) | Define settings in a TOML schema with layered, validated, generated access (precedence extended with a theme layer by [0069](0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md)) | Accepted |
| [0018](0018-error-model-and-recovery.md) | Carry errors as `absl::Status` with a public catalogue and one recovery ladder | Accepted; URL redaction refined by [0020](0020-observability-logging-tracing-qoe-metrics.md) |
| [0019](0019-design-tokens.md) | Generate design tokens from pure DTCG sources with wide-gamut and HDR support | Accepted; generated colour rules updated by [0068](0068-author-token-colours-in-oklch-and-map-gamuts-in-the-generator.md); runtime themes and generated token values superseded by [0069](0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md) |
| [0020](0020-observability-logging-tracing-qoe-metrics.md) | Build a platform-neutral observability facade for playback | Accepted |
| [0021](0021-testing-strategy.md) | Use deterministic in-process testing with mandatory real-port conformance | Accepted on merge |
| [0022](0022-documentation-site-and-api-reference.md) | Build the documentation site with Starlight and keep API documentation in sidecar files | Accepted |
| [0023](0023-public-api-surface-and-media-error.md) | Expose a strict HTMLMediaElement subset, checked against browsers, with attachable modules | Accepted |
| [0024](0024-media-clock-and-av-sync.md) | Drive media time from a smoothed audio clock, pick frames by cadence and offer display resample | Accepted |
| [0025](0025-demuxing-strategy.md) | Parse core containers in Umbra and use libavformat only as a desktop fallback | Accepted |
| [0026](0026-network-stack-and-http-transport.md) | Fetch through each platform's HTTP stack behind one streaming transport interface | Accepted |
| [0027](0027-protocol-scope-and-url-resolution.md) | Resolve URLs through a scheme registry and build live protocols on libsrt and shared native code | Accepted |
| [0028](0028-headless-ui-state-machine.md) | Build the headless UI as typed region reducers that publish frame-coalesced snapshots | Accepted |
| [0029](0029-decoder-selection-and-fallback.md) | Select decoders in the reference player through an ordered fallback chain | Accepted |
| [0030](0030-desktop-graphics-audio-and-ui-renderer.md) | Build the desktop port on SDL3 and SDL_GPU, with Lux's own UI renderer and a replaceable presenter | Accepted |
| [0031](0031-windows-support-scope-and-toolchain.md) | Build and test the engine on Windows 11 with clang-cl from M1, and defer playback until after M7 | Accepted |
| [0032](0032-unified-presentation-model.md) | Parse HLS and DASH into one presentation model with explicit periods | Accepted |
| [0033](0033-abr-algorithm-and-bandwidth-estimation.md) | Ship a hybrid ABR policy over a dual-EWMA estimator, with caps applied first | Accepted |
| [0034](0034-buffer-model-and-memory-budgets.md) | Set buffer goals in time, clamp them by byte budgets and keep pull-based pacing in the port | Accepted |
| [0035](0035-text-cue-model-styling-and-ass-renderer.md) | Resolve text layout in Umbra, merge user styles field by field and render ASS with Lux's own subset renderer | Accepted |
| [0036](0036-web-output-selection-and-ffmpeg-wasm-addon.md) | Select the web output path by probe and add an on-demand FFmpeg WASM add-on for full compatibility | Accepted |
| [0037](0037-wasm-threading-and-cross-origin-isolation.md) | Build the web engine twice, threaded when the page is cross-origin isolated and single-threaded otherwise | Accepted |
| [0038](0038-sdk-bindings-through-a-public-c-abi.md) | Bind every SDK through one public C ABI that stays experimental until 1.0 | Accepted |
| [0039](0039-compatibility-matrix-and-support-tiers.md) | Support platforms in evidence-based tiers, with Apple 17/14 and Android 9 floors | Accepted |
| [0040](0040-fullscreen-and-picture-in-picture.md) | Use element or pseudo-fullscreen, and hand off to picture-in-picture by suspending and restoring the UI | Accepted |
| [0041](0041-releases-and-package-publication.md) | Publish nothing before 1.0.0, release by tag and keep package names provisional | Accepted |
| [0042](0042-keep-player-chrome-off-the-ad-and-reduce-it-to-an-ad-band.md) | Keep player chrome off the ad and reduce it to an ad band during ad breaks | Accepted |
| [0043](0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md) | Normalise ads in one AdManager with capability-negotiating providers (model of a load chosen by [0086](0086-commit-one-ad-model-per-load-from-explicit-offers.md)) | Accepted |
| [0044](0044-use-surfaceview-java-mediacodec-and-audiotrack-on-android.md) | Use SurfaceView, Java MediaCodec and AudioTrack on Android, with opt-in tunnelling | Accepted |
| [0045](0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) | Render Apple playback from sample buffers and build an AVPlayer capability in M7 | Accepted |
| [0046](0046-hold-live-latency-with-one-controller-and-a-narrow-catch-up-rate-band.md) | Hold live latency with one controller and a narrow catch-up rate band (behind-window error class amended by [0060](0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md); DASH latency with early availability defined by [0084](0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md)) | Accepted |
| [0047](0047-shape-drm-like-eme-and-ship-playready-on-edge-and-android-tv.md) | Shape DRM like EME and ship PlayReady on Edge and Android TV | Accepted |
| [0048](0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md) | Map ad timelines explicitly and split `currentTime` by ad model (model of a load chosen by [0086](0086-commit-one-ad-model-per-load-from-explicit-offers.md)) | Accepted |
| [0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) | Report port readiness and starvation, pace decoding by decoded output and keep the forward buffer in Umbra | Accepted |
| [0050](0050-import-hardware-frames-in-the-presenter-and-build-the-native-metal-presenter.md) | Import hardware frames in the presenter and build the native Metal presenter | Accepted |
| [0051](0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) | Drive the headless UI from one shared driver and project it to renderers as versioned sections over the C ABI | Accepted |
| [0052](0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md) | Record what a player presents in one log, identify frames by a stamp and check every port with one tool | Accepted |
| [0053](0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) | Replace buffered media at a splice when a selection changes, and stall only when the port starves | Accepted |
| [0054](0054-publish-output-conditions-in-the-port-snapshot-and-let-the-source-pull-its-adaptation-limits.md) | Publish output conditions in the port snapshot and let the source pull its adaptation limits | Accepted |
| [0055](0055-make-each-seek-generation-self-describing.md) | Make each seek generation self-describing: a configuration on every sample, a timeline for element ports and a recreate budget refilled by progress (reset order superseded in part by [0058](0058-seek-the-element-before-clearing-buffers-that-do-not-hold-the-destination.md)) | Accepted |
| [0056](0056-measure-the-link-calibrate-the-policy-and-let-one-window-own-forward-depth.md) | Measure the link, calibrate the policy, and let one window own forward depth | Accepted |
| [0057](0057-play-the-webcodecs-path-through-the-reference-player.md) | Play the WebCodecs path through the reference player, with browser-backed decoders and sinks (switching-set rule superseded by [0061](0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md), decoder in-flight count superseded by [0063](0063-count-a-webcodecs-chunk-as-in-flight-until-its-frame-comes-out.md)) | Accepted |
| [0058](0058-seek-the-element-before-clearing-buffers-that-do-not-hold-the-destination.md) | Seek the element before clearing its buffers when no old media holds the destination (start of the removals superseded by [0081](0081-empty-the-buffers-of-a-seek-ahead-only-after-the-element-announces-the-seek.md)) | Accepted |
| [0059](0059-justify-each-dependency-against-an-internal-implementation.md) | Justify each dependency against an internal implementation, or as actively and continuously improved | Accepted |
| [0060](0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md) | Publish one live timeline from the source and decide live state in the state machine (latency origin for DASH with early availability amended by [0084](0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md)) | Accepted |
| [0061](0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md) | Commit one output mode per load and filter every rendition against it | Accepted |
| [0062](0062-deliver-ll-hls-parts-as-chunks-of-their-parent-segment.md) | Deliver LL-HLS parts as chunks of their parent segment | Accepted |
| [0063](0063-count-a-webcodecs-chunk-as-in-flight-until-its-frame-comes-out.md) | Count a WebCodecs chunk as in flight until its frame comes out | Accepted |
| [0064](0064-hold-play-promises-until-a-port-that-can-refuse-to-start-presents.md) | Hold play promises until a port that can refuse to start presents | Accepted |
| [0065](0065-draw-learn-more-in-the-ad-band-and-keep-the-click-through-url-with-the-provider.md) | Draw Learn more in the ad band and keep the click-through URL with the provider | Accepted |
| [0066](0066-compute-rtsp-digest-hashes-through-the-crypto-provider.md) | Compute RTSP Digest hashes through the crypto provider | Accepted |
| [0067](0067-play-apple-sample-buffers-through-a-port-owned-player-that-reuses-the-presentation-controller.md) | Play Apple sample buffers through a port-owned player that reuses the presentation controller | Accepted |
| [0068](0068-author-token-colours-in-oklch-and-map-gamuts-in-the-generator.md) | Author token colours in OKLCH and map gamuts in the generator | Accepted |
| [0069](0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md) | Load every look from a theme folder through one resolver in Umbra | Accepted |
| [0070](0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md) | Size the player from a preferred aspect ratio and fill the frame through bounded filter stacks | Accepted |
| [0071](0071-replay-the-api-conformance-traces-through-each-sdk-with-a-test-only-c-driver.md) | Replay the API conformance traces through each SDK with a test-only C driver | Accepted |
| [0072](0072-hand-one-output-between-the-content-and-a-creative-state-machine.md) | Hand one output between the content and a creative state machine | Accepted |
| [0073](0073-route-ad-band-playback-to-the-provider.md) | Route ad band playback to the provider | Proposed |
| [0074](0074-let-a-port-ask-umbra-to-pause-and-resume-and-pass-audio-session-settings-in-the-player-config.md) | Let a port ask Umbra to pause and resume, and pass audio session settings in the player config | Accepted |
| [0075](0075-create-the-web-ima-provider-from-one-attach-call-after-the-output-commits.md) | Create the web IMA provider from one attach call after the output commits | Accepted |
| [0076](0076-draw-android-video-into-the-application-window.md) | Draw Android video into the application's window | Accepted on merge |
| [0077](0077-report-provider-ad-events-to-the-ui-over-the-c-abi.md) | Report provider ad events to the UI over the C ABI | Accepted |
| [0078](0078-let-an-application-supply-the-http-transport-through-the-c-abi.md) | Let an application supply the HTTP transport through the C ABI | Accepted |
| [0079](0079-integrate-apple-system-playback-in-the-swift-sdk.md) | Integrate Apple system playback in the Swift SDK, over the public player API | Accepted |
| [0080](0080-register-run-time-themes-with-the-player-and-follow-the-theme-settings-live.md) | Register run-time themes with the player and follow the theme settings live | Accepted |
| [0081](0081-empty-the-buffers-of-a-seek-ahead-only-after-the-element-announces-the-seek.md) | Empty the buffers of a seek ahead only after the element announces the seek | Accepted |
| [0082](0082-composite-the-desktop-overlay-in-extended-srgb-and-let-each-target-offer-its-gamut.md) | Composite the desktop overlay in extended sRGB and let each target offer its gamut | Accepted on merge |
| [0083](0083-register-native-video-effects-per-renderer-and-draw-them-as-the-final-pass.md) | Register native video effects per renderer and draw them as the final pass | Accepted |
| [0084](0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md) | Measure DASH latency from the clock when segments are available early | Accepted |
| [0086](0086-commit-one-ad-model-per-load-from-explicit-offers.md) | Commit one ad model per load from explicit offers and report the choice | Accepted |

New ADRs start from [0000-template.md](0000-template.md).
