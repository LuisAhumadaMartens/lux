# Settings: playback

> **Generated file. Do not edit.** This page is generated from `settings/schema/*.toml` by `tools/settings/generate.py`. Change the schema and run `python3 tools/settings/generate.py`; hand edits are overwritten and fail the drift check.

18 settings in the `playback` namespace. See the [settings reference index](README.md).

<a id="playback.background.enabled"></a>

## `playback.background.enabled`

Keeps playback running after the application leaves the foreground, for applications that host a playback service.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `false` |
| Platforms | Android, Google TV |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.display.match_dynamic_range"></a>

## `playback.display.match_dynamic_range`

Whether the preferred display criteria carry the content dynamic range (SDR, HDR10, HLG or Dolby Vision), so that the television switches mode to suit it. It takes effect only while the system display-criteria matching switch is on. The default is true.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | tvOS |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.display.rate_match"></a>

## `playback.display.rate_match`

Display refresh-rate matching, ADR-0030. The default is `seamless`. On tvOS, any value other than `off` puts the content frame rate into the preferred display criteria while the system display-criteria matching switch is on; the system decides whether the switch blanks the screen. On Android 11 and later the port asks the video surface for the content frame rate; Android 11 makes only switches that do not blank the screen, and Android 9 and 10 take no request.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"seamless"` |
| Platforms | Linux, macOS, Windows, tvOS, Android, Google TV |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `off` | Matching is disabled. |
| `seamless` | Only switches that do not blank the screen are made. |
| `always` | Mode switches that blank the screen are also allowed. |

<a id="playback.enqueue_ahead_ms"></a>

## `playback.enqueue_ahead_ms`

Media time queued ahead of the render clock on ports that hand compressed samples to a platform renderer.

| Field | Value |
|-------|-------|
| Type | `integer` |
| Default | `500` |
| Range | `100` to `5000` |
| Unit | `ms` |
| Platforms | macOS, iOS, iPadOS, tvOS |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.lifecycle.pause_on_stop"></a>

## `playback.lifecycle.pause_on_stop`

Pauses playback when the lifecycle that the Kotlin SDK observes stops, unless `playback.background.enabled` is true.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Android, Google TV |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.path"></a>

## `playback.path`

Playback path preference on ports with a URL-player capability.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"auto"` |
| Platforms | macOS, iOS, iPadOS, tvOS |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `auto` | Choose the path for the session. |
| `pipeline` | Use the sample-buffer pipeline. |
| `avplayer` | Use the AVPlayer URL capability. |

<a id="playback.preserves_pitch"></a>

## `playback.preserves_pitch`

Whether audio pitch stays unchanged when playback rate changes within the audible range. The default is true, following ADR-0024.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.rate.max"></a>

## `playback.rate.max`

Highest playback rate at which audio is audible. The default is 4.0; higher finite rates are accepted with audio muted, following ADR-0024.

| Field | Value |
|-------|-------|
| Type | `double` |
| Default | `4.0` |
| Range | `0.25` to `4.0` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.rate.min"></a>

## `playback.rate.min`

Lowest playback rate at which audio is audible. The default is 0.25; lower finite non-negative rates are accepted with audio muted, following ADR-0024.

| Field | Value |
|-------|-------|
| Type | `double` |
| Default | `0.25` |
| Range | `0.25` to `4.0` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.seek.default_mode"></a>

## `playback.seek.default_mode`

Default seek mode for user interface seek controls. The default is `accurate`. HTML `currentTime` remains accurate and `fastSeek()` remains fast.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"accurate"` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `accurate` | Seek to the requested media time. |
| `fast` | Seek to a nearby keyframe. |

<a id="playback.seek.fast_mode_snap"></a>

## `playback.seek.fast_mode_snap`

Keyframe selection policy used by `fastSeek()`. The default is `previous`.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"previous"` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `previous` | Snap to the keyframe before the target. |
| `nearest` | Snap to the nearest keyframe. |

<a id="playback.sync.audio_offset_ms"></a>

## `playback.sync.audio_offset_ms`

User audio offset against video. A positive value delays audio, per ADR-0024. The default of 0 applies no offset. Replaces the proposed `audio.output.latency_compensation_ms`.

| Field | Value |
|-------|-------|
| Type | `integer` |
| Default | `0` |
| Range | `-10000` to `10000` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.sync.frame_drop_lateness_percent"></a>

## `playback.sync.frame_drop_lateness_percent`

Lateness, as a percentage of the frame interval, beyond which a video frame is dropped. The default of 100 is one whole frame interval, ADR-0024. Replaces the proposed `playback.sync.late_frame_drop_ms`.

| Field | Value |
|-------|-------|
| Type | `integer` |
| Default | `100` |
| Range | `0` to `1000` |
| Unit | `percent` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.sync.keyframe_skip_lag_ms"></a>

## `playback.sync.keyframe_skip_lag_ms`

Video lag behind the clock that triggers a skip to the next keyframe. The default of 500 ms follows ADR-0024.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `500` |
| Range | `1` to `9223372036854775807` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.sync.mode"></a>

## `playback.sync.mode`

Selects the synchronisation master. The default is `audio`, ADR-0024.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"audio"` |
| Platforms | Linux, macOS, Windows |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `audio` | The audio clock drives presentation. |
| `display_resample` | Audio is resampled against the display refresh to stay in step. |

<a id="playback.sync.resample_max_change_percent"></a>

## `playback.sync.resample_max_change_percent`

Largest speed change display resampling may apply. The default of 1.0 follows ADR-0024.

| Field | Value |
|-------|-------|
| Type | `double` |
| Default | `1.0` |
| Range | `0.0` to `100.0` |
| Unit | `percent` |
| Platforms | Linux, macOS, Windows |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="playback.video.surface_type"></a>

## `playback.video.surface_type`

Selects the Android video surface on the next load. SurfaceView is the default; TextureView requires explicit opt-in and must not be used for protected content.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"surface_view"` |
| Platforms | Android, Google TV |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `surface_view` | Use a SurfaceView. |
| `texture_view` | Use a TextureView for unprotected content. |

<a id="playback.video.tunneling"></a>

## `playback.video.tunneling`

Selects Android tunnelled playback on the next load. The compiled default is off; the port should default to auto only on TV-class devices that pass the port conformance kit. Automatic mode enables tunnelling only on eligible TV-class devices.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"off"` |
| Platforms | Android, Google TV |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `off` | Do not use tunnelled playback. |
| `auto` | Use tunnelled playback only on eligible TV-class devices. |
| `on` | Request tunnelled playback when supported. |
