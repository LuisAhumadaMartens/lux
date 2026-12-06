# lux-cli

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](../adr/0041-releases-and-package-publication.md).

`lux-cli` is the desktop reference command-line player. It accepts one URL or local path and uses the public C++ player API.

```sh
lux-cli movie.mkv
lux-cli https://example.test/video.mp4
lux-cli --headless --start 30 movie.mp4
lux-cli --list-settings
```

Use `--` before a source whose path starts with `-`, for example `lux-cli -- -movie.mkv`.
Arguments after `--` are treated as the source, not options.

Windowed playback is the default on desktop builds with the UI package enabled. `--headless` selects null video output and dummy audio output. Use `--help` to list all options. `--set key=value` can be repeated; each value is validated against the generated settings schema and applied to the player's integrator layer. Settings wired into the current playback configuration include `player.events.timeupdate_interval_ms`, `buffer.start_threshold_ms`, `buffer.rebuffer_threshold_ms`, `buffer.video_max_bytes` and `buffer.audio_max_bytes`. The CLI does not yet select caption tracks automatically.

The generated frame-numbered H.264 clip can exercise windowed CLI playback on a machine with a working
desktop GPU and display. Configure with `-DLUX_CONFORMANCE_ASSETS=ON`, then run
`LUX_RUN_WINDOWED_CONFORMANCE=1 ctest --preset debug -R '^conformance\.desktop_playback\.frame-numbered-h264-mp4\.windowed$' --output-on-failure`.
The smoke test checks successful windowed playback and exit, not whether every frame was presented.

For extensionless HLS and DASH manifests served as `text/plain`, run
`LUX_RUN_WINDOWED_CONFORMANCE=1 ctest --preset debug -R '^lux_cli_windowed_(hls|dash)_plain$' --output-on-failure`.
These smoke tests invoke the command-line tool without flags and check media requests and successful exit;
they do not verify frame presentation.

`--ca-bundle <path>` selects a PEM CA bundle for this player's HTTPS requests, replacing the default trust bundle. On macOS it bypasses SecTrust and the Keychain trust store. Certificate chain and hostname verification remain enabled. This creation-time transport option is not a runtime setting and has no effect on file or HTTP sources.

The HTTPS integration test generates a short-lived localhost-only certificate with the `openssl` command, checks that
the default trust and an IP-address hostname both reject it, then plays all four fixtures with the explicit bundle.
The HTTP and HTTPS tests also require a media GET request for each fixture. The current source-read failure path
reports TLS rejection as `LUX-1009` and exit 14.

The settings index is embedded in the executable at build time, so listing and validating settings do not depend on the build directory remaining in place.

The window uses the Antumbra desktop controls. `Space`, `k` and `MediaPlayPause` toggle playback; `j` and `l` seek back and forward; the arrow keys seek or adjust volume; `m` mutes; `f` toggles fullscreen; `Tab` and `Shift+Tab` move focus; `Enter` activates a focused control; and `Escape` backs out of a menu or hides the controls.

`--log-level` sets this player's runtime log threshold. `--trace` takes a comma-separated list of categories, such as `player,buffer`, and writes matching trace records to stderr as they occur.
When supplied, these flags override `--set` assignments for their corresponding observability settings, regardless of argument order. Without a flag, the corresponding `--set` value or schema default applies.

Playback errors are written to stderr. Usage errors return 2; playback errors return 11 through 14, matching the four `MediaError` codes. Normal end of stream returns 0.

Builds without the desktop UI package retain headless playback and argument inspection; they reject windowed playback.

With `LUX_CONFORMANCE_ASSETS=ON`, the generated frame-numbered H.264 conformance clip also runs headlessly
from a file URL and through loopback HTTP and HTTPS. These tests check successful exit; the network tests also
check media requests. They do not check frame presentation. Run them with
`ctest --preset debug -R '^conformance\.desktop_playback\.frame-numbered-h264-mp4\.(file|http|https)$' --output-on-failure`.
