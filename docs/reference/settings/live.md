# Settings: live

> **Generated file. Do not edit.** This page is generated from `settings/schema/*.toml` by `tools/settings/generate.py`. Change the schema and run `python3 tools/settings/generate.py`; hand edits are overwritten and fail the drift check.

3 settings in the `live` namespace. See the [settings reference index](README.md).

<a id="live.catchup.max_rate_percent"></a>

## `live.catchup.max_rate_percent`

Upper catch-up rate as a percentage of normal speed. ADR-0046 sets the default to 103; a manifest may narrow the configured band.

| Field | Value |
|-------|-------|
| Type | `integer` |
| Default | `103` |
| Range | `100` to `200` |
| Unit | `percent` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="live.catchup.min_rate_percent"></a>

## `live.catchup.min_rate_percent`

Lower catch-up rate as a percentage of normal speed. ADR-0046 sets the default to 97; a manifest may narrow the configured band.

| Field | Value |
|-------|-------|
| Type | `integer` |
| Default | `97` |
| Range | `50` to `100` |
| Unit | `percent` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="live.low_latency.enabled"></a>

## `live.low_latency.enabled`

Whether low-latency mode may be used when the server profile qualifies. The provisional default is off; incomplete profiles fall back to standard latency.

| Field | Value |
|-------|-------|
| Type | `boolean` |
| Default | `false` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |
