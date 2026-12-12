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

Windowed playback is the default on desktop builds with the UI package enabled. On macOS the window is drawn by the native Metal presenter, and on other platforms by the SDL_GPU presenter ([desktop presenters](../architecture/desktop-presenters.md#choosing-a-presenter)). `--headless` selects null video output and dummy audio output. Use `--help` to list all options. `--set key=value` can be repeated; each value is validated against the generated settings schema and applied to the player's integrator layer. Settings wired into the current playback configuration include `player.events.timeupdate_interval_ms`, `buffer.start_threshold_ms`, `buffer.rebuffer_threshold_ms`, `buffer.video_max_bytes` and `buffer.audio_max_bytes`. The CLI does not yet select caption tracks automatically.

The generated frame-numbered H.264 clip can exercise windowed CLI playback on a machine with a working
desktop GPU and display. Configure with `-DLUX_CONFORMANCE_ASSETS=ON`, then run
`LUX_RUN_WINDOWED_CONFORMANCE=1 ctest --preset debug -R '^conformance\.desktop_playback\.frame-numbered-h264-mp4\.windowed$' --output-on-failure`.
The smoke test checks successful windowed playback and exit, not whether every frame was presented.

For extensionless HLS and DASH manifests served as `text/plain`, run
`LUX_RUN_WINDOWED_CONFORMANCE=1 ctest --preset debug -R '^lux_cli_windowed_(hls|dash)_plain$' --output-on-failure`.
These smoke tests run the CLI with the URL as its only argument and check the media requests and exit status.
For windowed frame presentation evidence, enable the conformance assets, keep the desktop window
visible and run `LUX_RUN_WINDOWED_CONFORMANCE=1 ctest --preset debug -R 'windowed_plain$' --output-on-failure`.
These cases use default playback settings and require at least 298 of 300 frames to reach the video sink,
an `ended` event and zero `waiting` events after playback starts. The two-frame allowance covers observed
skips near startup when more than one frame is due for a display refresh.
For headless presentation evidence, run
`ctest --preset debug -R 'headless_plain$' --output-on-failure`.
These cases play ten-second HLS and DASH ladders through the desktop headless player. Each check requires
300 frames in order at the video sink, zero drops, an `ended` event and zero `waiting` events after playback starts.
For DASH presentation evidence, use an `ffprobe` with the DASH demuxer when configuring and running the tests.

`--display-size <width>x<height>` gives a headless run a display of that many pixels, so that the player reports it as the video area in `PlaybackSnapshot::output` and rendition selection is capped as it would be in a window of that size ([adaptation limits](../architecture/adaptation-limits.md)). Both values must be positive integers, and the option requires `--headless`. Without it a headless run reports an unknown display and selection is not capped by display size. A windowed run reports its own drawable size.

`--ca-bundle <path>` selects a PEM CA bundle for this player's HTTPS requests, replacing the default trust bundle. On macOS it bypasses SecTrust and the Keychain trust store. Certificate chain and hostname verification remain enabled. This creation-time transport option is not a runtime setting and has no effect on file or HTTP sources.

The HTTPS integration test generates a short-lived localhost-only certificate with the `openssl` command, checks that
the default trust and an IP-address hostname both reject it, then plays all four fixtures with the explicit bundle.
The HTTP and HTTPS tests also require a media GET request for each fixture. The current source-read failure path
reports TLS rejection as `LUX-1009` and exit 14.

The settings index is embedded in the executable at build time, so listing and validating settings do not depend on the build directory remaining in place.

The window uses the Antumbra desktop controls. `Space`, `k` and `MediaPlayPause` toggle playback; `j` and `l` seek back and forward; the arrow keys seek or adjust volume; `m` mutes; `f` toggles fullscreen; `Tab` and `Shift+Tab` move focus; `Enter` activates a focused control; and `Escape` backs out of a menu or hides the controls.

`--log-level` sets this player's runtime log threshold. `--trace` takes a comma-separated list of categories, such as `player,buffer`, and writes matching trace records to stderr as they occur.
When supplied, these flags override `--set` assignments for their corresponding observability settings, regardless of argument order. Without a flag, the corresponding `--set` value or schema default applies.

`--evidence <path>` writes the playback evidence log to a file, one JSON line per line, with the header first
(see [playback evidence](../architecture/playback-evidence.md)). The file is created before the player, so a path that
cannot be written is a usage error (exit 2) and playback never starts. The player drains its log every 100 ms and once
more when it is destroyed, and the tool flushes the file before it exits, also when playback fails. A run that cannot
write the file ends with exit 1 unless playback already failed. The log has Umbra's `media_event` and `seek` records
and whatever the port records, and it holds no URL. Check it with
`python3 tools/evidence/check.py --log out.jsonl --expect clip.expect.json`.

`--stats` prints the dropped-frame count and, from the `timeupdate` events the player dispatched, `timeupdate_events`, `timeupdate_monotonic` (`false` if a position ever went backwards), `timeupdate_last_seconds` and `duration_seconds`. The pacing tests use them to check that playback ran in real time and that the positions reach the end of the clip. When the port offers a hardware video decoder (`decode.prefer_hardware` is `always`, or `auto` on a presenter that imports surfaces), the player also logs a `[decode]` line to standard error when it is destroyed, with the decoder name and the number of frames that took the `cpu`, `imported`, `mapped` and `refused` paths.

The pacing tests `lux_cli_headless_clip_paced_av`, `lux_cli_headless_clip_paced_video-only` and `lux_cli_headless_clip_paced_audio-only` play a clip that is longer than `buffer.forward_goal_ms` (set to its minimum of 1 s) and check that the run exits 0, takes at least the clip's duration minus 0.3 s, drops no frames and ends with `timeupdate` positions that increase to the duration. The headless run of a 60 s clip took 64.5 s on a MacBook, because the dummy audio driver consumes its buffers a few per cent slower than real time; the windowed run with Core Audio took 60.9 s.

`--scenario <path>` applies the steps of a scenario file to the player through its public API, so that seeks, rate changes and track selections are reproducible. The format (schema 1) is described under [Scenario](../architecture/playback-evidence.md#scenario) in the playback evidence design. With a scenario, `lux-cli` starts playback only when a step says `play`. It exits 0 at a `quit` step or when playback ends after the last step ran. It exits 3 when playback ends before the last step ran, or when the player refuses a step (a seek, a rate or a track selection that does not exist). A scenario with an unknown field, condition, action or event, or one that cannot be read, is a usage error (exit 2) reported before the player is created. `--scenario` cannot be combined with `--start`; a `seek` step does the same.

`tools/evidence/make_seek_scenario.py --seed 1 --count 200 --duration-us 10000000` writes a scenario of 200 seeks to pseudo-random positions below the duration, each after the `seeked` event of the previous one. The same seed always gives the same file. `--storm` removes the wait between seeks and `--mode fast` makes them fast seeks. `--settle-ms <n>` waits that many milliseconds on the monotonic clock after each seek instead of waiting for `seeked`, because the first frame of a seek can arrive after `seeked`, and ends the scenario with a `quit` step after the same wait. `--paused` never plays: the first seek follows `loadedmetadata`, so each seek is made while paused and presents its frame at once. A paused scenario needs `--settle-ms`, and its run stops at the `quit` step before the clip ends. Pick a duration shorter than the clip, so that no seek lands at its end.

Playback errors are written to stderr. Usage errors return 2; a scenario that did not complete returns 3; playback errors return 11 through 14, matching the four `MediaError` codes. Normal end of stream returns 0.

Builds without the desktop UI package retain headless playback and argument inspection; they reject windowed playback.

With `LUX_CONFORMANCE_ASSETS=ON`, the generated frame-numbered H.264 conformance clip also runs headlessly
from a file URL and through loopback HTTP and HTTPS. These tests check successful exit; the network tests also
check media requests. They do not check frame presentation. Run them with
`ctest --preset debug -R '^conformance\.desktop_playback\.frame-numbered-h264-mp4\.(file|http|https)$' --output-on-failure`.
