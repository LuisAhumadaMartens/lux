# Adaptation limits

Rendition selection is limited by more than bandwidth: by the size at which the video is shown, by what the device
decodes in time, and by two preferences that change while a stream plays. This page describes how those values
reach the [rendition filter](abr-filter.md). The decision and the options weighed are in
[ADR-0054](../adr/0054-publish-output-conditions-in-the-port-snapshot-and-let-the-source-pull-its-adaptation-limits.md).

## Flow

```text
port surface ──cache──▶ PlaybackSnapshot::output          (penumbra, levels)
                              │  GetSnapshot, control sequence
                              ▼
                    OutputConditionsTracker                (umbra::pipeline, one presentation)
settings store ──hook──▶ PlaybackStateMachine
                              │  SampleSink::AdaptationLimitsFor(ticket)
                              ▼
                    source, at each decision               (umbra::pipeline)
                              │  ApplyOutputCaps(output, cap_to_display, shapes, policy)
                              ▼
                    FilterRenditions                       (umbra::abr)
```

Everything runs on the control sequence. No value is pushed: the port caches, the state machine reads the snapshot,
and the source asks when it is about to decide.

## Pieces

| Piece | Where | Responsibility |
|-------|-------|----------------|
| `penumbra::OutputConditions` | `penumbra/interface/port_types.h` | The display box and the overload height of one port player. Rules in the [port contract](port-contract.md#output-conditions). |
| `OutputConditionsTracker` | `umbra/pipeline/output_conditions_tracker.h` | The same two facts for one presentation, across seeks and recreated port players. |
| `PlaybackStateMachine::Config::adaptation_limits` | `umbra/pipeline/playback_state_machine.h` | A hook that returns the live preferences. The machine overwrites `output` in what it returns. |
| `SampleSink::AdaptationLimitsFor` | `umbra/pipeline/sample_source.h` | The pull. No value for a stale ticket, after shutdown or without a machine. |
| `SampleSink::StartupAdaptationLimits` | `umbra/pipeline/sample_source.h` | The same limits without a ticket, for the startup decision made before the first request. No value after shutdown or without a machine. |
| `pipeline::AdaptationLimits` | `umbra/pipeline/sample_source.h` | `automatic`, `cap_to_display` and `output`. |
| `abr::FittedHeight`, `abr::OverloadCap`, `abr::ApplyOutputCaps` | `umbra/abr/output_caps.h` | From the output conditions and rendition shapes to the three output-dependent fields of `FilterPolicy`. |

## The tracker

The tracker starts with an unknown display and no overload.

| Report | Display | Overload |
|--------|---------|----------|
| Both display values positive | Replaced | Unchanged |
| Display unknown (both zero) | Kept | Unchanged |
| Display malformed (one zero, or a negative value) | Kept | Unchanged |
| Overload positive, and none held or the held one is larger | Unchanged | Replaced |
| Overload zero, negative, or larger than the held one | Unchanged | Kept |
| `Reset` (a new load) | Unknown | None |

Invariants, each with a test in `OutputConditionsTrackerTest` or `MachineTest`:

1. Within a presentation the overload never rises and never clears.
2. A known display is never replaced by an unknown one.
3. A recreated port player, whose own levels start again, changes nothing.
4. A new load forgets both values, and the previous load's sink answers with no value.
5. The preferences in the answer come from the hook at the time of the call, and `output` always comes from the
   tracker, whatever the hook put there.

The state machine observes every snapshot it reads for the position, and reads one more when the source asks. An
overload that the port reports and that no decision asks about is therefore still held when the port player is
recreated.

## From limits to the filter

`ApplyOutputCaps` takes the output conditions, the `cap_to_display` preference and the shapes (width and height) of
the candidate renditions. The ABR library sees values only and does not depend on the pipeline.

**Display.** The viewport height that the filter compares with is the height of the video as drawn, not of the box:

```text
fitted = min(display_height, ceil(display_width × content_height / content_width))
```

The content shape is that of the tallest candidate with a known width. Without one, the box height is used.

| Display box | Content | Fitted height | Eligible from 360, 720, 1080, 2160 |
|-------------|---------|---------------|-------------------------------------|
| unknown | 16:9 | none | all |
| 1280 × 900 | 16:9 | 720 | 360, 720 |
| 1300 × 900 | 16:9 | 732 | 360, 720, 1080 |
| 1179 × 2556 (a phone in portrait) | 16:9 | 664 | 360, 720 |
| 2560 × 720 | 16:9 | 720 | 360, 720 |
| 7680 × 4320 | 16:9 | 4320 | all |

The filter admits the smallest rendition that covers the fitted height, so a 732-pixel display plays 1080p and not
an upscaled 720p. With `cap_to_display` false the viewport height is zero and the display is ignored.

**Overload.** The cap is the tallest candidate height strictly below the overload height. If no candidate is below
it, the cap is the lowest candidate height: the trigger never empties the ladder, and "the overload is at or below
the lowest rendition" is the condition for the next decoder candidate of ADR-0029.

| Overload height | Cap from 360, 720, 1080, 2160 |
|-----------------|--------------------------------|
| none | none |
| 2160 | 1080 |
| 1080 | 720 |
| 1000 | 720 |
| 360 or lower | 360 |

The two caps are independent, and the filter applies the lower. The overload cap applies with the display cap off.

## What a source does with the limits

At each automatic decision a source that selects renditions:

1. calls `sink->AdaptationLimitsFor(ticket)`; without a value it decides as if the limits were the defaults;
   The startup decision before the first request has no ticket yet, so it calls `sink->StartupAdaptationLimits()`
   and applies the same caps;
2. keeps the selected rendition when `automatic` is false;
3. builds its `FilterPolicy` from the load snapshot (`abr.max_height`, `abr.max_bitrate_bps`) and its own state
   (CMSD, a manual selection), then calls `ApplyOutputCaps` with `output`, `cap_to_display` and the shapes of its candidates;
4. runs the policy.

A limit changes the next segment the source requests. Media already buffered plays out, with one exception: a lowered
overload cap replaces the forward buffer of the video track, because the buffered media is the media that fails. The
state machine restarts the video track as it does for a manual choice ([overload
replacement](playback-state-machine.md#overload-replacement)) when the source answers `VideoReplacementBelow` with
`kAvailable`. `AdaptiveSource::RestartTrack` runs the automatic decision again, checks that the restart window is
available for the chosen rendition, and then selects the rendition and restarts the stream under one fetcher scheduling
hold, so no request is planned at the old position and a refused restart leaves the rendition unchanged. A manual video
choice, switched-off adaptation and an active switching set whose lowest rendition is not below the overload keep the
buffer. Renditions of other switching sets, and renditions that an HLS audio group excludes, are not replacements.

The first segment of a presentation is chosen before a port player exists and is not capped by the display.

The `stamped-display-cap-dash` conformance tests play the same 360p, 720p, and 1080p ladder over loopback.
With a 640 × 360 headless viewport, every presented stamp after the first segment must name the 360p rendition.
Without a reported display size or with `abr.cap_to_viewport=false`, the final segment must play at 1080p.
The evidence checker compares each presented stamp with its rendition record and checks every record from the
second segment onward against the cap.

## What is on `main`

The contract field, the tracker, the hook, the pull and the three functions are in place and tested. The
source and the player now use them:

- `AdaptiveSource` asks the sink at each automatic decision, keeps the selected rendition when `automatic` is false, and
  calls `ApplyOutputCaps` with the shapes (width and height) of its candidates before the CMSD cap and the policy.
  Without an answer it decides with the default limits.
- `SourceRouter` hands the settings snapshot of the load to `AdaptiveSourceConfig::settings`, so `abr.max_height`,
  `abr.max_bitrate_bps` and `abr.rendition_exclusion_ms` take effect. The player takes that snapshot when it resolves
  the source, in the same step as the CMCD options and the manifest size limit.
- `umbra::player::Player` sets `PlaybackStateMachine::Config::adaptation_limits` to a function that reads `abr.enabled`
  and `abr.cap_to_viewport` from its settings store at the time of the call, so changing either while a stream plays
  applies at the next decision.

The web port reports both facts (#1011, [MSE player](web-mse-player.md#output-conditions)). The forward-buffer replacement for an overload is in place (#1016). The remaining work is one issue each, listed in #997: the desktop port, the statistics, and the evidence tests.

## Statistics

The debug statistics (`Player::Statistics(true)`) show the limits, all unstable and each absent when unknown:

| Field | Meaning |
|-------|---------|
| `display_width`, `display_height` | The display box of the tracker. Absent until the port reports a known box and after a new load. |
| `overload_height` | The lowest overload height of the load. Absent when there is none. |
| `rendition_cap_height` | The height of the tallest rendition that the lowest height limit admits at the last automatic decision. Absent when no limit excludes a rendition. |
| `rendition_cap_reason` | `kDisplay`, `kDecode` or `kSetting` (`abr.max_height`). |

`abr::LowestHeightCap` computes the cap from the `FilterPolicy` that the source built for the decision and the shapes
of its candidates. Each limit names a candidate height: the display the smallest rendition that covers the fitted
height, the overload its `OverloadCap`, and the setting the tallest rendition within `abr.max_height`, or the lowest
rendition when none is. A limit that does not exclude the tallest rendition is no cap. The lowest height wins, and
equal heights go to the display, then to the overload, then to the setting. The CMSD cap and the bit rate settings
are not height caps and are not reported.

The source passes the cap to the state machine with `SampleSink::OnRenditionCap` after each automatic decision that
builds a policy, so a source in manual selection (`automatic` false) leaves the last cap in place. The machine turns
the display box and the overload of its tracker, and the cap, into `OutputConditionsUpdate` and `RenditionCapUpdate`
metrics, which the statistics model keeps. The C ABI and the web binding expose the fields through `lux_statistics`
(`display_width` to `rendition_cap_reason`, presence bits 10 to 14), and the `<lux-player>` statistics panel shows
"Display 1280×720" and "Capped at 720p (display)", "(decode)" or "(setting)".

## Tests

- `umbra_abr_unittests`: `FittedHeightTest`, `OverloadCapTest` and `ApplyOutputCapsTest` (20 cases), the
  last through the real `FilterRenditions`.
- `umbra_pipeline_unittests`: `OutputConditionsTrackerTest` (8 cases) and seven `MachineTest` cases that script the
  fake port's snapshot and ask through the fake source's sink; `AdaptationLimitsTest` runs `AdaptiveSource` on a ladder
  of 360, 720, 1080 and 2160 with a sink that answers `AdaptationLimitsFor`, and checks the requested renditions
  against the display, the overload, `automatic`, `cap_to_display` and the load settings.
- `umbra_player_unittests`: `AdaptationLimitsPlayerTest` drives a `Player` with the fake port and the same ladder, and
  checks the requests against `FakePlayer::SetOutputConditions`, `abr.max_height`, `abr.cap_to_viewport` and
  `abr.enabled`.
- `LowestHeightCapTest` (8 cases) in `umbra_abr_unittests`; `AdaptationLimitsTest` checks what the source reports with
  `OnRenditionCap`; four `MachineTest` cases cover the metrics of the state machine; `OutputLimitsStatisticsPlayerTest`
  (8 cases) reads the debug statistics of a `Player` with the fake port; `StatisticsModelTest` covers the model.
- The web binding test reads the five fields through the mocked module, and the statistics panel is checked with the
  fake player and with the wasm engine in Chromium (a 160-pixel element on the 90p and 180p ladder).
- The port conformance kit: `OutputConformance.OutputConditionsAreWellFormedAndStartWithoutOverload`, which the
  broken port `broken_half_known_display` fails.
