# Settings: ui

> **Generated file. Do not edit.** This page is generated from `settings/schema/*.toml` by `tools/settings/generate.py`. Change the schema and run `python3 tools/settings/generate.py`; hand edits are overwritten and fail the drift check.

14 settings in the `ui` namespace. See the [settings reference index](README.md).

<a id="ui.controls.auto_hide_ms"></a>

## `ui.controls.auto_hide_ms`

Inactivity before the controls hide. The default of 3000 ms follows #97.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `3000` |
| Range | `1` to `9223372036854775807` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.controls.hidden"></a>

## `ui.controls.hidden`

Built-in controls to hide. The empty default hides none.

| Field | Value |
|-------|-------|
| Type | `string_list` |
| Default | `[]` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.controls.order"></a>

## `ui.controls.order`

Order of built-in controls within their slots. The empty default keeps the built-in order.

| Field | Value |
|-------|-------|
| Type | `string_list` |
| Default | `[]` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.controls.seek_step_ms"></a>

## `ui.controls.seek_step_ms`

Keyboard and D-pad seek step. The default of 5000 ms follows #97. Ports may supply a different port default.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `5000` |
| Range | `1` to `9223372036854775807` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.controls.volume_step"></a>

## `ui.controls.volume_step`

Keyboard volume step as a fraction of full scale. The default of 0.05 follows #97.

| Field | Value |
|-------|-------|
| Type | `double` |
| Default | `0.05` |
| Range | `0.0` to `1.0` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.double_tap_seek.enabled"></a>

## `ui.double_tap_seek.enabled`

Whether a double tap on the left or right half of a touch screen seeks by the seek step. The default is on, offered on touch platforms only, following ADR-0028 and the maintainer default recorded for #97.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Android, iOS, iPadOS |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.fullscreen.lock_orientation"></a>

## `ui.fullscreen.lock_orientation`

Orientation lock requested in fullscreen where the platform supports it.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"none"` |
| Platforms | Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `none` | Leave orientation unchanged. |
| `landscape` | Request landscape orientation when supported. |

<a id="ui.fullscreen.mode"></a>

## `ui.fullscreen.mode`

Fullscreen presentation preference. Auto selects pseudo-fullscreen on iPhone and element fullscreen where supported. Native video fullscreen is not permitted during an ad break.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"auto"` |
| Platforms | Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `auto` | Select the platform fullscreen mode. |
| `element` | Prefer element fullscreen. |
| `pseudo` | Prefer pseudo-fullscreen. |
| `native_video` | Prefer native video fullscreen where allowed. |

<a id="ui.keyboard_shortcuts.enabled"></a>

## `ui.keyboard_shortcuts.enabled`

Whether the web player handles its single-key shortcuts for playback, seeking, volume, mute and captions while it has focus. Native control keys such as Space on a focused button always work.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Web |
| Mutability | Live |
| Audience | End user |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.pip.auto_enter"></a>

## `ui.pip.auto_enter`

Requests picture-in-picture when playback is backgrounded where the platform supports automatic entry.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `false` |
| Platforms | Android, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.pip.enabled"></a>

## `ui.pip.enabled`

Allows picture-in-picture where the platform supports it.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Android, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.pip.mirror_captions"></a>

## `ui.pip.mirror_captions`

Mirrors captions to the platform while the caption overlay is suspended in picture-in-picture.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `true` |
| Platforms | Android, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="ui.spatial_navigation"></a>

## `ui.spatial_navigation`

Arrow-key focus navigation between player controls, for TV remotes that deliver arrow and Enter keys.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"auto"` |
| Platforms | Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `auto` | Enable arrow-key focus navigation when no fine pointer such as a mouse is detected. |
| `on` | Always move focus between controls with the arrow keys. |
| `off` | Never use arrow-key focus navigation; arrow keys seek and change the volume. |

<a id="ui.spinner.delay_ms"></a>

## `ui.spinner.delay_ms`

Delay before the buffering spinner appears. The default of 500 ms follows #97.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `500` |
| Range | `0` to `9223372036854775807` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Live |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |
