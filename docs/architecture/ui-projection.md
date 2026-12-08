# UI projection

[ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) puts one
driver between a player and the [headless UI state machine](ui.md), and projects the machine to renderers through
the C ABI. This page is the model: who owns what, the states, the invariants and the tests that hold them, the
tables that translate between the player and the machine, and the format of everything that crosses the ABI.

## Pieces and ownership

```text
 renderer (DOM, Compose, SwiftUI, desktop)
   │ intents, keys, presentation reports            ▲ sections (JSON), host effects
   ▼                                                │
 lux_ui_* (umbra/c_api/ui_c_api.cc) ── one UI per player, on the player's owner thread
   │                                                ▲
   ▼                                                │
 umbra::ui::UiDriver ── owns ──► UiMachine (reducers, snapshots)
   │  ▲ signals                  │ effects
   ▼  │                          ├─ player effects ──► UiPlayer
 umbra::ui::UiPlayer (interface) ├─ timers ─────────► embedder's runner ──► TimerFired
   ▲                             └─ host effects ───► queue, polled by the renderer
   │ implements
 umbra::player_ui::PlayerUiAdapter ── borrows ──► umbra::player::Player
```

| Piece | Where | Owns | Borrows |
| --- | --- | --- | --- |
| `UiMachine` | `umbra/ui` | UI state, the latest snapshot | The tick clock |
| `UiDriver` | `umbra/ui/driver.h` | The machine, the input queue, the host-effect queue, the menu, the manual quality choice, the last shown caption track | The `UiPlayer`, the runner, the frame hook |
| `UiPlayer` | `umbra/ui/ui_player.h` | Nothing: it is an interface | — |
| `PlayerUiAdapter` | `umbra/player_ui` | Its event subscriptions | The `Player` |
| UI handle | `umbra/c_api/ui_c_api.cc` | The adapter, the driver, the pinned snapshot, cached section text | The player handle |

The adapter must outlive the driver, and the player must outlive both. The C ABI enforces that order:
`lux_player_destroy` releases the player's UI before it releases the player.

`umbra::ui` still depends only on `umbra::base` and `penumbra::interface`. `umbra::player_ui` is the one target that
depends on both `umbra::ui` and `umbra::player`. Both are built when `LUX_BUILD_UI` is on.

## The player interface

`UiPlayer` is the player as the UI needs it.

- **Commands:** `Play`, `Pause`, `Seek(position, precise)`, `SetVolume`, `SetMuted`, `SelectAudio`,
  `SelectQuality`, `SelectAutomaticQuality`, `SelectText`, `HideText` and `SetRate`. A precise seek is `currentTime`;
  the other is `fastSeek`.
- **State:** `Sample()` returns a `PlayerSample`: whether a source is set, whether playback can start, paused,
  ended, seeking, the position, the duration and whether it is known or live, the seekable window, the buffered
  ranges, volume, muted, rate, resample ratio and the catalogue code of the current error. `Tracks()` returns the
  audio and quality options, the subtitle and caption options (identifier, label, language, kind and whether it
  is showing) and the current playback rate.
- **Signals:** one observer receives a `PlayerSignal`. A signal carries no data. The driver reads the sample when
  it needs it.

`PlayerUiAdapter` forwards each call to `Player` and each player event to the matching signal. A `play()` that is
rejected as not allowed or not supported raises `kPlayRejected`; an aborted one raises nothing, because the pause
that aborted it raises `kPause`. `Player` does not expose a resample ratio, so the adapter reports 1.

## Signals to engine events

The driver turns a signal into engine events for the machine.

| Signal | Engine events, in order |
| --- | --- |
| `kLoadStart` | `LoadStarted`, then every media event below from a fresh sample, then the menu. The manual quality choice and the last shown caption track are cleared. |
| `kEmptied` | `SourceCleared`, then the menu. The manual quality choice and the last shown caption track are cleared. |
| `kCanPlay` | Changed media events, then `CanPlay` |
| `kPlaying` | `PlaybackStarted` |
| `kPause` | `PlaybackPaused` |
| `kWaiting` | `Waiting` |
| `kSeeking` | `Seeking` |
| `kSeeked` | `Seeked{position}` |
| `kTimeUpdate` | Changed ranges, then `TimeUpdate{position, anchor}` with the machine's clock as the anchor |
| `kDurationChange`, `kVolumeChange` | Changed media events |
| `kRateChange` | Changed media events, then `SetMenu` when the speed selection moved |
| `kProgress` | Changed ranges |
| `kEnded` | `PlaybackEnded` |
| `kError` | `PlaybackFailed{code}` |
| `kTracksChanged` | `SetMenu`, when the menu differs |
| `kPlayRejected` | `PlayRejected` |

The **media events** are `DurationChanged` (only once the duration is known), `VolumeChanged` and `RateChanged`.
The **ranges** are `SeekableChanged` and `BufferedChanged`. The driver remembers what it last sent and sends an
event only when the value differs, so a `timeupdate` with unchanged ranges reduces one input, not three.

### Attaching

A driver can be created over a player in any state. It reads one sample and dispatches, in order: `LoadStarted`
when a source is set; the media events and ranges; the menu; then `PlaybackFailed` when there is an error, or
otherwise `CanPlay` when playback can start, `PlaybackStarted` when it can start and is not paused, `Seeking` or
`Seeked{position}`, and `PlaybackEnded` when ended. A player that is not paused but cannot play yet shows as
loading until its `playing` event arrives.

## Effects

| Effect | Route |
| --- | --- |
| `PlayerPlay`, `PlayerPause`, `PlayerSeek`, `PlayerSetVolume`, `PlayerSetMuted` | Called on the `UiPlayer` |
| `PlayerToggleCaptions` | The driver hides the showing caption track, or shows the one shown last, or the first; then the menu is rebuilt |
| `StartTimer{kind, generation, delay}` | Posted as a delayed task that dispatches `TimerFired{kind, generation}` |
| `MenuChoice` with `audio:<id>`, `quality:track:<id>`, `quality:auto`, `captions:track:<id>`, `captions:off` or `speed:<rate>` | Called on the `UiPlayer`, then the menu is rebuilt |
| Any other `MenuChoice`, `RequestPresentation`, `BackToApp`, `CustomAction`, `SkipAdRequested`, `SetCaptionMirroring` | Appended to the host-effect queue |

The menu lists, in order, `audio` and `quality` when there is more than one choice, `captions` when the player has a
subtitle or caption track (`captions:off`, then one `captions:track:<id>` per track; the chosen track is selected,
otherwise off) and `speed` always (`speed:0.5`, `0.75`, `1`, `1.25`, `1.5` and `2`, the current rate selected when it
is one of them). Choosing a track shows it and disables every other subtitle and caption track; off disables all of
them. Descriptions, chapters and metadata tracks are not listed and are never touched. The `c` key sends
`ToggleCaptions`: it hides the showing track, and shows the last one shown, or the first when there is none.

A quality choice the player accepts becomes the manual choice, which the menu shows as selected. Choosing
automatic, a new load or an emptied source clears it. A choice the player refuses changes nothing.

A `PlayerSeek` is precise or fast as the machine decided. A step, a click on the seek bar and the end of a scrub
that did not move follow `UiConfig::default_seek_mode`, which `UiConfigFromSettings` reads from
`playback.seek.default_mode`; the end of a drag is always precise. `UiDriver::SetDefaultSeekMode` changes the mode of
a running machine. The desktop window calls it before a seek gesture, as it does on its own machine today, so the
setting stays live there. Through the C ABI the mode follows the setting, as described under
[Live configuration](#live-configuration).

## Live configuration

`UiMachine::SetConfig` (and `UiDriver::SetConfig` above it) replaces the whole `UiConfig` of a running machine. A
configuration equal to the current one changes nothing. Otherwise the machine:

- keeps every running timer and every stored deadline, so an auto-hide that is already counting down ends when it
  would have ended; the next arm reads the new delay;
- settles the focus with the rule a dispatched input uses at its end: a focus target the new configuration hides or
  disables moves to the nearest focusable control, and with no focusable control the region becomes `none`;
- rebuilds the view model, so a hidden control disappears from the next `controls` section, and requests one frame
  when any section changed;
- asserts the invariants in debug builds, as after an input.

`umbra::player_ui::WatchUiConfig` connects a player to a driver. It subscribes to the player's setting changes through
an internal hook beside the player's own change handler (`internal::PlayerAccess::AddSettingsListener`), because
`Settings` keeps a single handler. The hook runs on the player's control sequence, after the player has applied the
setting, so the driver sees the same sequence as its timers. For every key that `IsUiConfigSetting` accepts, which
means `ui.*`, `ads.ui.*` and `playback.seek.default_mode`, the watch calls `UiConfigFromSettings` with the layout and
direction given at creation and hands the result to its callback. The returned subscription cancels the watch; a
callback queued before the cancellation does not run.

`lux_ui_create` installs a watch that calls `UiDriver::SetConfig`, and `lux_ui_destroy` removes it. A change made with
`lux_settings_set` therefore takes effect at the next call that pumps the player, which every `lux_ui_*` function does.
The desktop window installs the same watch when it moves to the driver (#928).

## Invariants

Each invariant has a test in `test/umbra/ui/driver_test.cc` (`UiDriverTest`) unless another file is named.

1. **Single writer.** Only the driver dispatches into its machine. Every input, from a renderer, the player, a
   timer or the ads module, goes through `UiDriver::Dispatch`.
2. **Run to completion.** An input dispatched while another is being reduced is queued. It is reduced after the
   current input's effects have all been applied. `ASignalRaisedInsideAnEffectRunsAfterTheCurrentStep`.
3. **Effects in order, before return.** When `Dispatch` returns, every player effect of that input, and of the
   inputs it caused, has been called on the player in sequence order, and every host effect is in the queue.
   `PlayerEffectsAreAppliedInOrderBeforeDispatchReturns`, `HostEffectsAreQueuedBeforeDispatchReturns`.
4. **Request, then confirm.** The presentation region changes only when the host reports a mode.
   `PresentationChangesOnlyWhenTheHostConfirms`.
5. **Attach equals history.** The attach sequence yields the phase the player's own events would have produced.
   `AttachesToAnIdlePlayer` and the five `AttachReproduces…` cases.
6. **Timers are harmless after the end.** A timer task that runs after the driver is destroyed does nothing, and
   the machine ignores a timer whose generation is stale. `TimersPostedBeforeDestructionAreIgnored`.
7. **One frame request per take.** The frame hook is called once between two takes, however many inputs change the
   snapshot. `OneFrameIsRequestedUntilTheSnapshotIsTaken`.
8. **Bounded host queue.** The queue holds at most its capacity (64 by default). A new effect beyond that drops the
   oldest and increases a counter. `TheHostEffectQueueDropsTheOldestBeyondItsCapacity`.
9. **Unchanged values publish nothing.** `UnchangedRangesPublishNothing`.
10. **The player is observed exactly while a driver exists.** The driver sets the observer when it is constructed
    and clears it when it is destroyed. `ThePlayerIsObservedExactlyWhileADriverExists`.
11. **One UI per player, released with it.** `CApiUiTest.APlayerHasAtMostOneUi`, `EachPlayerHasItsOwnUi` and
    `DestroyingThePlayerReleasesItsUi` in `test/c_api/c_api_ui_test.cc`.
12. **A pinned frame is consistent.** Sections read after one `lux_ui_take_frame` come from one snapshot.
    `CApiUiTest.APinnedFrameIsConsistentAcrossDispatches`.
13. **Wire format equals golden format.** `test/umbra/ui/golden_test.cc` writes its `view_model` object with the
    production serialiser, one member per section.
14. **An input is finished when its call returns.** The player commands of an input, the tasks they post with no
    delay and the events they raise have all run when an input call of the C ABI returns.
    `CApiUiTest.IntentsReachThePlayerBeforeDispatchReturns`.

## Lifetime of a UI handle

```text
            lux_ui_create                 lux_ui_destroy, or lux_player_destroy
 (no UI) ───────────────────► attached ───────────────────────────────────────► released
                                 │  ▲                                             │
                                 └──┘ dispatch, take, read, poll                  └─► every call: INVALID_HANDLE
```

- `lux_ui_create` fails with `LUX_STATUS_INVALID_ARGUMENT` while the player already has a UI.
- A released slot is reused with a new generation, so an old handle never reaches a new UI.
- Every call checks the player's owner thread and returns `LUX_STATUS_WRONG_THREAD` from another one.
- The notify hook must not call back into the UI. It schedules work; the work calls.

## The C ABI

All functions return a `lux_status`. In a build without the UI module every one of them returns
`LUX_STATUS_UNSUPPORTED`, so a binding learns from `lux_ui_create` whether a UI exists. The functions are additions:
`LUX_C_API_VERSION` does not change.

| Function | Purpose |
| --- | --- |
| `lux_ui_create(player, config, &ui)` | Attach. `config` gives the layout (`LUX_UI_LAYOUT_*`) and the direction. The other machine settings are read from the player's `ui.*` and `ads.ui.*` settings and from `playback.seek.default_mode` at this moment, and follow later changes to those settings. |
| `lux_ui_destroy(ui)` | Detach. The player keeps playing. |
| `lux_ui_dispatch(ui, &intent)` | Reduce one intent. |
| `lux_ui_dispatch_key(ui, key, size, &handled)` | Map a key name to an intent and reduce it. `handled` is 1 when the map knows the key. |
| `lux_ui_notify_presentation(ui, mode)` | Report the mode the platform is in. |
| `lux_ui_take_frame(ui, &frame)` | Take and pin the latest snapshot. |
| `lux_ui_read_section(ui, section, json, &size)` | Read one section of the pinned snapshot. |
| `lux_ui_poll_effect(ui, &effect, text, &size, &available)` | Take the oldest host effect. |
| `lux_ui_get_time(ui, &now_us)` | Read the machine's clock in microseconds. |

Every call that takes a UI handle first runs the player's due tasks and dispatches its events, as the player's poll
functions do. `lux_ui_create` does not. `lux_ui_dispatch`, `lux_ui_dispatch_key` and `lux_ui_notify_presentation`
run them a second time after the input is reduced. A command that the input caused, such as `play()`, has then
done everything it can do without waiting, and the events it raised have reached the driver, before the call
returns. In a browser that keeps the port's call to `HTMLMediaElement.play()` inside the user's gesture.

In a build without the UI module the functions also clear the outputs that say something is there: `*ui`,
`*handled`, `*available` and the two sizes become 0.

### Intents

`lux_ui_intent` is `{struct_size, kind, argument, reserved, value}`. `argument` is an `int32_t` and `value` a
`double`; `reserved` is written as 0. A field an intent does not use is ignored. An argument outside its range, a
value that is not finite or an unknown kind returns `LUX_STATUS_INVALID_ARGUMENT` and reduces nothing.

| Kinds (`LUX_UI_INTENT_…`) | `argument` | `value` |
| --- | --- | --- |
| `TOGGLE_PLAY`, `PLAY`, `PAUSE`, `TOGGLE_MUTE`, `TOGGLE_FULLSCREEN` | — | — |
| `SEEK_STEPS`, `VOLUME_STEPS` | Signed number of steps | — |
| `SEEK_TO_FRACTION`, `SCRUB_BEGIN`, `SCRUB_MOVE` | — | Fraction of the seek bar, 0 to 1 |
| `SCRUB_END`, `SCRUB_CANCEL` | — | — |
| `SET_VOLUME` | — | Volume, 0 to 1 |
| `SHOW_CONTROLS`, `HIDE_CONTROLS`, `TOGGLE_CONTROLS`, `POINTER_ACTIVITY`, `POINTER_ENTERED`, `POINTER_LEFT` | — | — |
| `NAVIGATE`, `MOVE_FOCUS`, `MENU_NAVIGATE` | `LUX_UI_DIRECTION_*` | — |
| `BACK`, `ACTIVATE_FOCUSED`, `FOCUS_CHROME`, `PASS_BACK` | — | — |
| `ACTIVATE`, `FOCUS_CONTROL`, `ACTIVATE_CUSTOM` | A `control_id` from the controls section, 1 to 65535 | — |
| `FOCUS_TRAVERSE` | 0 forwards, 1 backwards | — |
| `OPEN_MENU`, `MENU_BACK`, `MENU_ACTIVATE` | — | — |
| `MENU_PICK` | Index in the open menu level, 0 or more | — |
| `SKIP_AD` | — | — |
| `ENTER_PIP`, `EXIT_PIP`, `TOGGLE_PIP`, `CANCEL_PIP`, `APP_BACKGROUNDED`, `APP_FOREGROUNDED`, `TOGGLE_CAPTIONS` | — | — |

The kinds are numbered in the order of the `Intent` variant, and a static assertion ties the last one to the
variant's size. The machine clamps fractions and volumes and ignores an intent its state does not allow, so a
renderer does not need to know whether a control is enabled before it dispatches.

Key names are those of the [shared keyboard map](ui.md#input): `Space`, `k`, `j`, `l`, `m`, `f`, `ArrowLeft`,
`ArrowRight`, `ArrowUp`, `ArrowDown`, `Enter`, `Escape`, `Tab`, `Shift+Tab`, `MediaPlayPause`, `MediaPlay` and
`MediaPause`. A web renderer passes `KeyboardEvent.key`, with `" "` written as `Space` and Shift with Tab written
as `Shift+Tab`. A renderer calls `preventDefault()` when `handled` is 1.

### Frames and sections

`lux_ui_frame` is `{struct_size, changed_sections, now_us, section_versions[6]}`.

- `section_versions[s]` is the version of section `s` (`LUX_UI_SECTION_*`) in the pinned snapshot.
- Bit `s` of `changed_sections` is set when that version differs from the previous take. The first take sets all
  six bits.
- `now_us` is the machine's clock at the take.
- Taking a frame marks its announcements as delivered. The machine removes them at the next input, so each
  announcement appears in exactly one changed announcements section.
- `lux_ui_read_section` returns `LUX_STATUS_INVALID_ARGUMENT` before the first take. It follows the size protocol
  of the rest of the ABI: the caller passes the capacity in `*size`, with a null buffer only when the capacity is 0.
  When the capacity is too small the call writes the needed size and returns `LUX_STATUS_BUFFER_TOO_SMALL`. The
  text has no terminator.

A renderer's frame is therefore: take; for each changed bit, read and parse the section; render what changed. A
renderer schedules that frame when the player's notify hook fires and after each of its own dispatches.

### Playhead

The seek bar section carries the playhead as a position, a rate and an anchor on the machine's clock. Between
frames a renderer computes `position + rate × (t − anchor)` and clamps it to the window, as ADR-0028 describes.
`t` must be on the machine's clock: a renderer reads `lux_ui_get_time` once, beside its own frame clock, and keeps
the difference. On the web both are `performance.now()` underneath, and the difference removes the time origin.

### Host effects

`lux_ui_effect` is `{struct_size, kind, sequence, presentation, enabled}`.

| Kind (`LUX_UI_EFFECT_…`) | Fields | What the host does |
| --- | --- | --- |
| `REQUEST_PRESENTATION` | `presentation` | Ask the platform for the mode, then report the mode it reaches with `lux_ui_notify_presentation` |
| `BACK_TO_APP` | — | Leave the player, as a TV back key does |
| `CUSTOM_ACTION` | text: the control's name | Run the application's handler |
| `MENU_CHOICE` | text: the item identifier | Handle a menu item the driver does not own |
| `SKIP_AD` | — | Ask the ad provider to skip |
| `SET_CAPTION_MIRRORING` | `enabled` | Mirror captions to native text tracks, or stop |

When `available` is 0 there is no effect and the text size is 0. An effect without text needs no buffer. When an
effect has text and the buffer is too small, the call sets `available` to 1, writes the needed size, returns
`LUX_STATUS_BUFFER_TOO_SMALL` and leaves the effect in the queue.

**A binding drains the effects inside each dispatch call it makes.** The browser allows `requestFullscreen()` and
`requestPictureInPicture()` only while the user's gesture is being handled, and invariant 3 guarantees the effect is
in the queue when `lux_ui_dispatch` returns.

The platform also changes mode by itself: the user presses Escape in fullscreen, or closes a picture-in-picture
window. The host reports every change with `lux_ui_notify_presentation`, requested or not.

## Section documents

A section is one JSON object. Its first member is `version`. Enumerations are lower-case names. Times are integer
microseconds. A member whose value does not apply is `null`, not absent, except where noted. The golden files in
`test/umbra/ui/golden/` hold each section under `view_model`, indented; the ABI returns the same members without
whitespace.

### `controls`

`items` is the ordered list of controls. Each has:

| Member | Value |
| --- | --- |
| `control_id` | Number to pass in `ACTIVATE`, `FOCUS_CONTROL` and `ACTIVATE_CUSTOM`. Built-in controls use 1 to 7; custom controls start at 64. |
| `name` | Stable name, such as `play_pause`, `seek_bar`, `mute`, `volume`, `settings`, `fullscreen`, `skip_ad`, or the name a custom control was registered with. The focus section refers to controls by name. |
| `kind` | `button`, `toggle_button`, `slider`, `menu_button` or `custom` |
| `role` | `button`, `slider`, `menu`, `menuitem`, `menuitemradio` or `menuitemcheckbox` |
| `slot` | `progress`, `leading` or `trailing` |
| `visible`, `enabled`, `focusable` | Booleans |
| `pressed`, `expanded` | Boolean or `null` |
| `label_key`, `icon_token` | Keys in the string catalogue and the icon set |
| `value_min`, `value_max`, `value_now` | Present only for sliders |
| `value_text` | Present only when the control has one: `{key, args}` |

`args` is an object of named arguments whose values are integers, numbers or strings.

### `menu`

`open`, `path` (the indices of the open submenus), `highlighted` (an index in the open level) and `root`. `root` is
`null` or a node: `{id, label_key, kind, selected, label_args, children}`. `kind` is `submenu`, `choice` or `toggle`.
`label_args` is present only when the label has arguments; a track label arrives as `label_key` `menu.literal` with
the argument `text`.

### `seek_bar`

`playhead` (`{position_us, rate, anchor_us}`), `duration_us`, `duration_known`, `live`, `window_us` (`[start, end]`),
`buffered_us` (a list of `[start, end]`) and `scrub` (`null` or `{fraction, position_us}`).

### `focus`

`target` (a control name or `null`), `restore` (a control name) and `edges`: for each focusable control
`{id, up, down, left, right}`, where `id` and each direction are control names or `null`.

### `announcements`

`queue`: a list of `{sequence, key, args, politeness}`, with `politeness` `polite` or `assertive`.

### `modes`

`phase` (`idle`, `loading`, `playing`, `paused`, `buffering`, `ended` or `error`), `spinner`, `error` (`null` or
`{code, retryable}` with the catalogue code), `chrome_visible`, `ad` (`{active, owner, skip, phase,
provider_owns_skip, show_countdown, show_pod_position, countdown_seconds, pod_index, pod_size}`), `presentation`
(`inline`, `fullscreen` or `picture_in_picture`), `pip` (`{suspended, held, restore, captions_mirrored}`), `layout`
(`desktop`, `mobile` or `tv`) and `rtl`.

### Text safety

Track labels and identifiers come from manifests and containers. The serialiser escapes quotation marks, backslashes
and control characters, passes well-formed UTF-8 through and writes U+FFFD for every byte that is not part of a
well-formed sequence. A number that is not finite is written as `null`.

## Caption frames

Captions are not a UI section. ADR-0035 resolves timing, layout and style in Umbra and leaves shaping and painting to
each renderer, so a renderer that lets the browser shape and wrap text needs the cue model, not glyph boxes. Two
functions on the player project it. They work without a UI handle and in every build that has the UI module; a
build without it returns `LUX_STATUS_UNSUPPORTED`.

| Function | Purpose |
| --- | --- |
| `lux_player_take_caption_frame(player, &frame)` | Read the showing cues and the caption preferences, pin the result and report its version. |
| `lux_player_read_caption_frame(player, json, &size)` | Copy the pinned document with the size protocol of the sections. Before the first take it returns `LUX_STATUS_INVALID_ARGUMENT`. |

`lux_caption_frame` is `{struct_size, changed, version, showing, cue_count}`. `version` is a counter that starts at 1
and increases whenever the document changes: a cue appears, ends or changes content, or a resolved preference
changes. `changed` is 1 when the version differs from the previous take. `showing` is the number of text tracks
whose mode is showing and whose kind is captions or subtitles. `cue_count` is the number of text cues in the
document. While nothing is showing the document is empty and cheap, and a renderer that knows no track is showing
does not call at all.

### The document

The first member is `version`. Times are integer microseconds and percentages are numbers from 0 to 100, as in
the sections.

| Member | Value |
| --- | --- |
| `showing` | As in the frame |
| `safe_area` | `{inset_percent}`: the inset of the safe rectangle on every side, `(100 − text.layout.safe_area_percent) / 2`. Cue boxes are placed in this rectangle |
| `avoid_controls` | The `text.layout.avoid_controls` setting |
| `preferences` | The resolved style, below |
| `cues` | The showing text cues of every showing track, in track order and then cue order |
| `bitmap_cues` | The bitmap cues of those tracks that are active at the current time, each `{id, start_us, end_us, width, height}` with `id` a string; pixels do not cross the ABI |

`preferences` is the result of `ResolveCaptionPreferences`: the field-by-field merge of the user's `text.*` settings
and the platform. Every member is `null` when nothing overrides the author's value, so a renderer overrides exactly
the fields that are not `null`: `enabled`, `font_family` (`default`, `monospace_serif`, `proportional_serif`,
`monospace_sans`, `proportional_sans`, `casual`, `cursive` or `small_caps`), `font_size_scale`, `text_color`
and `background_color` and `window_color` (`#rrggbb`), `text_opacity`, `background_opacity` and `window_opacity`
(0 to 1), `edge_style` (`none`, `raised`, `depressed`, `uniform` or `drop_shadow`) and `position_offset_percent`.

Each cue has:

| Member | Value |
| --- | --- |
| `track` | The position of the cue's track in the player's text track list. Cue identifiers are only unique within a track, so a renderer keys a cue by `track` and `id` together |
| `id`, `start_us`, `end_us` | The cue identifier as a decimal string, because it can exceed 2^53, and the cue's times |
| `region` | The region identifier or `null` |
| `writing_mode` | `horizontal` or `vertical_rl` |
| `direction` | `ltr` or `rtl` |
| `text_align` | `left`, `centre` or `right`, resolved against the direction |
| `placement` | `flow` for cues that avoid each other, or `fixed` for a positioned ASS cue that stays where its author put it |
| `box` | `{horizontal, vertical}`, two axis placements, below |
| `fade_in_us`, `fade_out_us` | Fade durations, 0 when none |
| `runs` | The styled runs: `{text, voice, language, classes, bold, italic, underline, font_family, font_size, colour}`, where `font_size` is in CSS pixels or 0 for the default and `colour` is `#rrggbbaa` or `null` |
| `ruby` | The ruby annotation or `null` |

An axis placement is `{from, anchor, unit, offset, extent}`. The box edge or point named by `anchor` (`start`,
`centre` or `end`) sits `offset` from the `from` edge (`start` or `end`) of the safe rectangle, in `unit`
`percent` of the rectangle's extent or `lines` of the caption line height. `extent` is the largest size of the box
in percent of the rectangle's extent on that axis, or `null` when the content decides. Along the inline axis the
extent of a cue that is not ASS is also limited to the room that its position leaves, as WebVTT requires: the whole
remainder for a start anchor, the offset for an end anchor and twice the distance to the nearer edge for a centred
anchor. With `from` `end` the anchor
is always `end`. The placement follows the desktop compositor: the position and its alignment place the box along the
inline axis; the line places it across, as a number of lines when the cue snaps to lines (`line_auto` and a missing
line become the bottom line, and a negative line counts from the bottom) and as a percentage otherwise, with the line
alignment as the anchor. A renderer keeps the box inside the safe rectangle and moves overlapping `flow` cues apart.

The document is deterministic for a given cue set and settings, so its serialisation is the golden format of the
caption suite (`test/umbra/player_ui/golden/`).

## What a renderer does

A renderer holds no player state and no UI state beyond what it needs to draw.

1. Create the UI after the player, with the layout and direction of its surface.
2. Translate pointer, touch, key and remote input into intents and keys. It does not decide what an input means.
3. After every dispatch it makes, poll and perform the host effects.
4. On notify, and after its own dispatches, schedule one frame. In the frame: take, read the changed sections,
   update what they describe, move focus to `focus.target`, and speak new announcements.
5. Between frames, move the seek bar from the playhead.
6. Report every presentation change of its platform.
7. Format strings from keys and arguments with the shared catalogue.

Animation, layout and the platform's accessibility objects stay with the renderer, as ADR-0028 decided.

## Tests

| Suite | What it holds |
| --- | --- |
| `UiDriverTest` (`test/umbra/ui/driver_test.cc`) | Attach, the signal table, effect order, run to completion, timers, the menu, the seek mode, live configuration changes, host effects, the queue bound and the frame hook, against a fake player and the fake clock |
| `IntentFuzz` (`test/umbra/ui/fuzz_test.cc`) | Random inputs, including random configuration changes, with the invariants checked after every step |
| `PlayerMenuTest` | The audio, quality, captions and speed menus and their item identifiers |
| `JsonWriterTest`, `SectionJsonTest` | Compact and indented output, escaping, UTF-8 repair and the section members |
| `GoldenTest` | The 37 scenarios, through the production serialiser |
| `umbra_player_ui_unittests` | The adapter against a real `Player` on the fake port, the settings mapping, `WatchUiConfig`, and a driver end to end |
| `CApiUiTest` in `lux_c_api_consumer` (`c_api_ui_test.cc`, `c_api_ui_consumer.c`) | Handle lifetime, the owner thread, argument checks, frames, pinned sections, every intent kind, keys, effects with and without text, live `ui.*` and seek-mode settings, the second pump and a pure C11 consumer |
| `lux_c_api_ui_unsupported_test` | The functions of a build without the UI module |

## Not yet covered

- The browser's picture-in-picture and iOS fullscreen calls (#155). The web binding is `LuxUi`, described in
  [Web binding for the UI projection](web-ui-binding.md), and `<lux-player>` renders its sections
  ([the element](web-player-element.md)). The caption layer that paints the [caption frames](#caption-frames) is
  described in [Web caption layer](web-caption-layer.md).
- The desktop window still runs its own driver until #928.
- Captions and speed in the web element's own menus (#929 still has to remove them) and custom controls through the ABI (#931).
- Ad events reach the driver through `UiDriver::Dispatch` from C++ only; the `AdManager` feeds them in M5 (#164).
- `UiDriver` reports no resample ratio from `Player`, so the playhead rate is the playback rate.
