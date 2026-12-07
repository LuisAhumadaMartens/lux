# Settings: drm

> **Generated file. Do not edit.** This page is generated from `settings/schema/*.toml` by `tools/settings/generate.py`. Change the schema and run `python3 tools/settings/generate.py`; hand edits are overwritten and fail the drift check.

9 settings in the `drm` namespace. See the [settings reference index](README.md).

<a id="drm.distinctive_identifier"></a>

## `drm.distinctive_identifier`

Whether the key system may use a distinctive identifier for the device or origin.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"optional"` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `optional` | The key system may use a distinctive identifier if needed. |
| `required` | Require a distinctive identifier. |
| `not_allowed` | Forbid distinctive identifiers. |

<a id="drm.hdcp.minimum_version"></a>

## `drm.hdcp.minimum_version`

Minimum HDCP output protection version required for encrypted playback. The default `none` imposes no HDCP requirement.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"none"` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `none` | No HDCP version requirement. |
| `hdcp_1_0` | Require HDCP 1.0 or higher. |
| `hdcp_1_1` | Require HDCP 1.1 or higher. |
| `hdcp_1_2` | Require HDCP 1.2 or higher. |
| `hdcp_1_3` | Require HDCP 1.3 or higher. |
| `hdcp_1_4` | Require HDCP 1.4 or higher. |
| `hdcp_2_0` | Require HDCP 2.0 or higher. |
| `hdcp_2_1` | Require HDCP 2.1 or higher. |
| `hdcp_2_2` | Require HDCP 2.2 or higher. |
| `hdcp_2_3` | Require HDCP 2.3 or higher. |

<a id="drm.persistent_state"></a>

## `drm.persistent_state`

Whether the key system may persist state across sessions. Persistent licences are out of scope before offline playback.

| Field | Value |
|-------|-------|
| Type | `enum` |
| Default | `"optional"` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

| Value | Meaning |
|-------|---------|
| `optional` | The key system may persist state if needed. |
| `required` | Require persistent state support. |
| `not_allowed` | Forbid persistent state. |

<a id="drm.robustness.audio"></a>

## `drm.robustness.audio`

Portable audio robustness requirement forwarded to the active key system. An empty value uses the key system's default robustness.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="drm.robustness.video"></a>

## `drm.robustness.video`

Portable video robustness requirement forwarded to the active key system. An empty value uses the key system's default robustness.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="drm.servers.com_apple_fps"></a>

## `drm.servers.com_apple_fps`

Licence server URL for the FairPlay Streaming key system (`com.apple.fps`). An empty value uses a configured request hook or manual session handling.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="drm.servers.com_microsoft_playready"></a>

## `drm.servers.com_microsoft_playready`

Licence server URL for the PlayReady key system (`com.microsoft.playready`). An empty value falls back to the PlayReady Object licence URL header or a configured request hook.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | Android, Google TV, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="drm.servers.com_widevine_alpha"></a>

## `drm.servers.com_widevine_alpha`

Licence server URL for the Widevine key system (`com.widevine.alpha`). An empty value uses a configured request hook or manual session handling.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | Android, Google TV, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="drm.servers.org_w3_clearkey"></a>

## `drm.servers.org_w3_clearkey`

Licence server URL for the ClearKey key system (`org.w3.clearkey`). An empty value uses a configured request hook or manual session handling.

| Field | Value |
|-------|-------|
| Type | `string` |
| Default | `""` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |
