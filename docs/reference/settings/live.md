# Settings: live

> **Generated file. Do not edit.** This page is generated from `settings/schema/*.toml` by `tools/settings/generate.py`. Change the schema and run `python3 tools/settings/generate.py`; hand edits are overwritten and fail the drift check.

6 settings in the `live` namespace. See the [settings reference index](README.md).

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

<a id="live.max_latency_ms"></a>

## `live.max_latency_ms`

Maximum live latency in milliseconds; beyond this threshold the controller seeks to live under ADR-0046. The 10000 ms default is provisional; #219 owns cross-key bounds validation against minimum and target latency.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `10000` |
| Range | `500` to `120000` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="live.min_latency_ms"></a>

## `live.min_latency_ms`

Minimum live latency in milliseconds for the ADR-0046 controller band. The 2000 ms default is provisional; #219 owns cross-key bounds validation against target and maximum latency.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `2000` |
| Range | `500` to `120000` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |

<a id="live.target_latency_ms"></a>

## `live.target_latency_ms`

Target live latency in milliseconds. The 3500 ms default is provisional until #219 settles latency defaults; per-source overrides and app settings take precedence over manifest signalling.

| Field | Value |
|-------|-------|
| Type | `duration` |
| Default | `3500` |
| Range | `500` to `120000` |
| Unit | `ms` |
| Platforms | Linux, macOS, Windows, Android, Google TV, iOS, iPadOS, tvOS, Web |
| Mutability | Next load |
| Audience | Integrator |
| Stability | Experimental |
| Since | 0.1.0 |
