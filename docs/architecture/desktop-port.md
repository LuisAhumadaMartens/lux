# Desktop port assembly

`penumbra::desktop::CreatePort` assembles the desktop implementations behind
the current Penumbra `Port` contract. Its options are resolved values supplied by
the embedder; it does not read the settings registry itself. The embedder maps
`audio.output.device`, decoder limits and options, HTTP connection and redirect
settings, and the buffer byte budgets into those values.

The port provides the desktop capability query, FFmpeg and dav1d decoder
factory, SDL audio and video sinks, curl transport, file and HTTP(S) byte-stream
providers, task runners, a stderr log sink and a memory-pressure observer slot.
Headless audio selects SDL's dummy driver. Headless video presents nothing but takes frames as a display would: its
sink polls the frame source every 1/60 s on the port's control sequence, offers it the media time of the player's own
clock and discards the frame it receives at once. No frame is copied, converted or uploaded. A held clock therefore
takes at most the one frame that shows the current position, a 30 frames per second clip is taken frame by frame, and
a clip above 60 frames per second has frames passed over by the frame selector instead of expiring in the output poll.
The poll is a delayed control task, so a fake clock drives it in tests. A headless port with no control task runner
creates an inert sink.
Windowed mode creates an SDL window when the first video sink is requested.

The internal `av_sync_capture` port option replaces the headless sinks with an
offscreen GPU presenter and a paced PCM capture sink. The presenter reads back
newly presented frames and records their media timestamps and luminance; the
audio sink records RMS windows with sample positions. The capture session is
owned by the port instance and is used by the A/V synchronisation integration
runner. Its presenter advances its media-time selection clock at the capture's
configured playback rate using an independent monotonic clock, not the player's
shared media clock. It does not change installed headers or the public player
API.

`DesktopPortOptions` carries the resolved decoder settings, decoder capability
limits, display rate-match choice, audio device, HTTP timeouts and redirect
policy, user agent, buffer budgets and optional CA bundle. The source pipeline
owns the HTTP idle-read timeout; the HTTP transport enforces connection timeout
and redirect policy. Decoder fallback policy takes effect in the reference
player. Display rate matching remains an integration point until the player
receives presenter timing.

For decoder blocklist exclusions and ignored entries, the port combines its
options with the per-load player settings. Other decoder options come from the
port options.

The reference-player target remains an in-tree, uninstalled implementation
library. Its internal Penumbra dependencies include Abseil and non-installed
contract headers, so it does not meet the installed C++20 header boundary.
`CreatePlayer` composes the decoder chain, media clock, audio conversion, and
output sinks. The reference player reports the presentation states of the port
contract: `kReady` once every stream is prerolled, `kPresenting` while the clock
runs and `kStarved` when the clock master runs dry. Decoder requests reach Umbra
only while a stream is below its watermark, and decoded output that does not fit
waits in a staging list instead of being dropped. Audio conversion runs on the
control sequence and feeds a bounded PCM ring read by the desktop audio callback. The
conformance kit is registered against the headless desktop port, which claims
`kAsyncGrants` so the flow-control and seek-ticket cases run against its own
grants and `kVsyncDrive`: the harness installs real `DesktopVideoSink` objects over a recording presenter, so the
sink lifecycle and due-frame pull cases run. Test-hook-only and unsupported output-mode cases are skipped. Its transport cases
run the curl transport against an in-process loopback server, and its
fallback-demuxer cases play the AVI clip of `test/fixtures/fallback_demux/`. When conformance
assets are enabled, a headless CLI integration test loads the generated
frame-numbered MP4 through the Umbra player and desktop port and checks that
the player reaches its end state. It does not check that every frame was
presented. The current Umbra MP4/TS demuxers are prerequisites for this
conformance-clip integration path.

The catalogue exposes file, HTTP and HTTPS byte streams. `Player::Create`
registers them with the source scheme registry. Progressive file and HTTP
resources pass through source detection and the Umbra demuxer registry; HLS and
DASH manifests use the shared curl transport for segment requests. HTTP byte
streams carry range requests through that transport and inherit its
cancellation and pause controls.
