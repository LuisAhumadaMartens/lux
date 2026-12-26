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
  `SelectQuality`, `SelectAutomaticQuality`, `SelectText`, `HideText`, `SetRate` and `SeekToLive`. A precise seek is `currentTime`;
  the other is `fastSeek`.
- **State:** `Sample()` returns a `PlayerSample`: whether a source is set, whether playback can start, paused,
  ended, seeking, the position, the duration and whether it is known or live, whether a live presentation is at its live edge, the seekable window, the buffered
  ranges, volume, muted, rate, resample ratio, the catalogue code of the current error and, when the player reports it, the picture's display size,
  sample aspect ratio, rotation and period number. `Tracks()` returns the
  audio and quality options, the subtitle and caption options (identifier, label, language, kind and whether it
  is showing) and the current playback rate.
- **Signals:** one observer receives a `PlayerSignal`. A signal carries no data. The driver reads the sample when
  it needs it.

`PlayerUiAdapter` forwards each call to `Player` and each player event to the matching signal. A `play()` that is
rejected as not allowed or not supported raises `kPlayRejected`; an aborted one raises nothing, because the pause
that aborted it raises `kPause`. `Player` does not expose a resample ratio, so the adapter reports 1. The adapter fills
the sample's picture from the player's internal accessor, and forwards the `resize` event as `kResize` so that the
driver samples it when the size changes.

### Picture geometry

The picture geometry crosses Umbra's playback state machine, `Player` and the UI adapter, and it does not touch the
public API.

- **Seam.** `PlaybackStateMachine::Picture()` returns a `PictureInfo` with the display width and height and a period
  number, or nothing before the first usable picture. `internal::PlayerAccess::Picture` reads it from the ad machine
  while a creative plays and from the content machine otherwise, and `PlayerUiAdapter::Sample` converts it into a
  `PictureGeometry`. The accessor is internal, so no installed header, `kApiVersion` or binding changes. A public
  `videoWidth` and `videoHeight` stay possible later, built on the same state, and are recorded in
  `pending-decisions.md`.
- **Size.** The display size is `VideoInfo::display_width` by `display_height`, which already include the sample
  aspect ratio. A URL player reports the size its engine gives. Each is the value of the picture the viewer sees, and
  the machine fires `resize` when it changes, as HTML defines for `videoWidth` and `videoHeight`.
- **Timing.** A stream's size comes from the configuration announced on a sample. The machine notes each change with
  the sample's presentation time and applies it when the playback position reaches that time, so a rendition that is
  buffered but not yet on screen changes nothing. A seek drops the changes not yet applied, and the size stays as it was until the next
  announcement.
- **Period.** The period number comes with the rendition provenance of each sample. For DASH it is the start, in
  microseconds, of the period that owns the rendition, which a refresh of the manifest does not change. For HLS it
  is the segment's discontinuity sequence. It is zero for URL playback and for a stream whose source reports no
  provenance. A period change alone raises no `resize`; the driver reads it with the next sample, so a period whose
  size does not change never moves the latch.
- **Rotation.** The accessor carries none. A URL player's size is already rotated, and no demuxer reads a rotation
  matrix yet, so the adapter reports zero.

## Signals to engine events

The driver turns a signal into engine events for the machine.

| Signal | Engine events, in order |
| --- | --- |
| `kLoadStart` | `LoadStarted{paused}`, then every media event below from a fresh sample, then the menu. The manual quality choice and the last shown caption track are cleared. |
| `kEmptied` | `SourceCleared{paused}`, then the menu. The manual quality choice and the last shown caption track are cleared. |
| `kCanPlay` | Changed media events, then `CanPlay` |
| `kPlaying` | `PlaybackStarted` |
| `kPause` | `PlaybackPaused` |
| `kWaiting` | `Waiting` |
| `kSeeking` | `Seeking` |
| `kSeeked` | `Seeked{position}` |
| `kTimeUpdate` | Changed ranges, then `TimeUpdate{position, anchor}` with the machine's clock as the anchor |
| `kDurationChange`, `kVolumeChange`, `kResize` | Changed media events |
| `kLiveEdgeChange` | Changed media events, which include `LiveEdgeChanged{at_live_edge}` for a live presentation |
| `kRateChange` | Changed media events, then `SetMenu` when the speed selection moved |
| `kProgress` | Changed ranges |
| `kEnded` | `PlaybackEnded` |
| `kError` | `PlaybackFailed{code}` |
| `kTracksChanged` | `SetMenu`, when the menu differs |
| `kPlayRejected` | `PlayRejected` |

`LoadStarted` and `SourceCleared` carry the player's `paused` attribute. The media load algorithm pauses a playing
element without firing `pause`, so this is the only signal that moves the play button back to Play on a source change. A
`play()` made before these signals arrive is kept, because the sample already reads as not paused.

The **media events** are `DurationChanged` (only once the duration is known), `LiveEdgeChanged` (only for a live
presentation), `VolumeChanged`, `RateChanged` and `PictureChanged` (only once the sample carries a picture, and marked
`new_period` when its period number differs from the last content period sent, or, in an ad break, from the last one
sent; an ad's picture is sent again when a new break has cleared its latch). The **ranges** are `SeekableChanged` and
`BufferedChanged`. The driver remembers what it last sent and sends an event only when the value differs, so a
`timeupdate` with unchanged ranges reduces one input, not three.

### Attaching

A driver can be created over a player in any state. It reads one sample and dispatches, in order: `LoadStarted`
when a source is set; the media events and ranges; the menu; then `PlaybackFailed` when there is an error, or
otherwise `CanPlay` when playback can start, `PlaybackStarted` when it can start and is not paused, `Seeking` or
`Seeked{position}`, and `PlaybackEnded` when ended. A player that is not paused but cannot play yet shows as
loading until its `canplay` or `playing` event arrives.

## Effects

| Effect | Route |
| --- | --- |
| `PlayerPlay`, `PlayerPause`, `PlayerSeek`, `PlayerSetVolume`, `PlayerSetMuted` | Called on the `UiPlayer` |
| `PlayerSeekToLive` | Called as `UiPlayer::SeekToLive()`, which the adapter forwards to `Player::SeekToLive()`; the result is ignored because the next `liveedgechange` carries the outcome |
| `PlayerToggleCaptions` | The driver hides the showing caption track, or shows the one shown last, or the first; then the menu is rebuilt |
| `StartTimer{kind, generation, delay}` | Posted as a delayed task that dispatches `TimerFired{kind, generation}` |
| `MenuChoice` with `audio:<id>`, `quality:track:<id>`, `quality:auto`, `captions:track:<id>`, `captions:off` or `speed:<rate>` | Called on the `UiPlayer`, then the menu is rebuilt |
| Any other `MenuChoice`, `RequestPresentation`, `BackToApp`, `CustomAction`, `SkipAdRequested`, `SetCaptionMirroring`, `AdClickThroughRequested`, `AdPauseRequested`, `AdResumeRequested` | Appended to the host-effect queue |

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
a running machine. The desktop window and the C ABI follow the setting through the watch described under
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
The desktop window installs the same watch when it is created.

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
| `lux_ui_create(player, config, &ui)` | Attach. `config` gives the layout (`LUX_UI_LAYOUT_*`), the direction and whether the renderer draws [theme layouts](#layout). The other machine settings are read from the player's `ui.*` and `ads.ui.*` settings and from `playback.seek.default_mode` at this moment, and follow later changes to those settings. |
| `lux_ui_destroy(ui)` | Detach. The player keeps playing. |
| `lux_ui_dispatch(ui, &intent)` | Reduce one intent. |
| `lux_ui_dispatch_key(ui, key, size, &handled)` | Map a key name to an intent and reduce it. `handled` is 1 when the map knows the key. |
| `lux_ui_notify_presentation(ui, mode)` | Report the mode the platform is in. |
| `lux_ui_report_gamut(ui, gamut)` | Report the widest colour gamut that the display and the renderer show. It selects the palette of the theme sections. |
| `lux_ui_report_contexts(ui, &contexts)` | Report the scheme, contrast, density, motion and dynamic range the renderer shows. It selects the token overlays of the theme sections. |
| `lux_ui_report_ad_event(ui, &event)` | Report one event of an ad provider that the host runs ([ADR-0077](../adr/0077-report-provider-ad-events-to-the-ui-over-the-c-abi.md)). |
| `lux_theme_register(player, &registration, &registered)` | Register a theme bundle with the player ([ADR-0080](../adr/0080-register-run-time-themes-with-the-player-and-follow-the-theme-settings-live.md)). It needs a build with the runtime loader. |
| `lux_theme_read_report(player, json, &size)` | Read the report of the player's latest theme registration or selection. |
| `lux_ui_take_frame(ui, &frame)` | Take and pin the latest snapshot. |
| `lux_ui_read_section(ui, section, json, &size)` | Read one section of the pinned snapshot. |
| `lux_ui_poll_effect(ui, &effect, text, &size, &available)` | Take the oldest host effect. |
| `lux_ui_get_time(ui, &now_us)` | Read the machine's clock in microseconds. |
| `lux_ui_register_control(ui, name, label_key, icon_token, slot, &control_id)` | Add an application control. Each text is a pointer and a byte count. |
| `lux_ui_update_control(ui, name, visible, enabled, pressed)` | Change a registered control. Each field is a `LUX_UI_TRISTATE_*` value. |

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
| `POINTER_TRACK_DISTANCE` | — | Distance from the pointer to the progress track in logical pixels; zero or less means over the track |
| `CYCLE_TIME_MODE` | — | — |
| `ENTER_PIP`, `EXIT_PIP`, `TOGGLE_PIP`, `CANCEL_PIP`, `APP_BACKGROUNDED`, `APP_FOREGROUNDED`, `TOGGLE_CAPTIONS`, `SEEK_TO_LIVE`, `AD_CLICK_THROUGH` | — | — |

The kinds are numbered in the order of the `Intent` variant, and a static assertion ties the last one to the
variant's size. The machine clamps fractions and volumes and ignores an intent its state does not allow, so a
renderer does not need to know whether a control is enabled before it dispatches.

Key names are those of the [shared keyboard map](ui.md#input): `Space`, `k`, `j`, `l`, `m`, `f`, `ArrowLeft`,
`ArrowRight`, `ArrowUp`, `ArrowDown`, `Enter`, `Escape`, `Tab`, `Shift+Tab`, `MediaPlayPause`, `MediaPlay` and
`MediaPause`. A web renderer passes `KeyboardEvent.key`, with `" "` written as `Space` and Shift with Tab written
as `Shift+Tab`. A renderer calls `preventDefault()` when `handled` is 1.

### Custom controls

An application adds a control to the chrome with `lux_ui_register_control`, as ADR-0028's `RegisterControl` does. The
control joins the controls section with kind `custom`, in the `LUX_UI_SLOT_*` group it names. Its `control_id` is 64
or more, in the order of registration, and the call writes it. Activating it, with `ACTIVATE_CUSTOM` and that
identifier or through focus, queues `CUSTOM_ACTION` with the control's name as text.

`lux_ui_update_control` takes three `LUX_UI_TRISTATE_*` fields: `OFF`, `ON` or `UNCHANGED`. A control keeps a
pressed state once it has one; a renderer draws a control with no pressed state as a plain button. During an ad break
the controls section reports every custom control as hidden, whatever its own visibility, and the control returns
with the visibility it was last given when the break ends.

Both calls return `LUX_STATUS_INVALID_ARGUMENT` and change nothing for an empty name, a name already registered, the
name of a built-in control (`seek_bar`, `play_pause`, `mute`, `volume`, `live`, `settings`, `fullscreen`, `skip_ad` or `ad_learn_more`), an
unknown slot, a registration after 64 controls, an update of a name that was never registered, or a field outside
its range. The machine itself ignores such changes silently, so the projection checks them and reports them. A
refused registration leaves `control_id` as it was.

The contract is narrow on purpose, because each rule can be relaxed later without breaking a caller and none can be
added later:

- A name belongs to one control, built-in or custom, because the focus section, `ui.controls.hidden` and
  `ui.controls.order` refer to controls by name. Names are compared byte for byte and are UTF-8.
- At most 64 custom controls exist per UI, so identifiers are 64 to 127. Controls cannot be removed; an application
  hides one with `lux_ui_update_control`. A new UI starts with none, and the caller registers again.
- The tristate constants are `OFF` and `ON`, the names every generated binding uses, because `true` and `false` are
  keywords in Swift.
- Neither call causes a player command, so neither runs the player's tasks a second time. A status other than
  `LUX_STATUS_OK` therefore means nothing was registered or changed.

### Frames and sections

`lux_ui_frame` is `{struct_size, changed_sections, now_us, section_versions[16]}`: the six view model sections, then the
five theme sections of [Theme sections](#theme-sections), then the `layout` (11) and `progress` (12) sections of the view
model, then the size section (13) of [Size section](#size-section), the theme fonts section (14) and the `animation`
section (15) of the view model.

- `section_versions[s]` is the version of section `s` (`LUX_UI_SECTION_*`) in the pinned snapshot.
- Bit `s` of `changed_sections` is set when that version differs from the previous take. The first take sets the
  six view model bits, the `layout`, `progress`, size and `animation` bits, and the five theme bits.
- A caller sets `struct_size` to the size of the structure it was built with, and the call writes only what fits: the
  header and at least the six view model versions, and the later versions when the caller has room for them. A
  renderer built before those sections therefore keeps working. It sees no later bit and no later version, and never
  asks for a later section.
- `now_us` is the machine's clock at the take.
- Taking a frame marks its announcements as delivered. The machine removes them at the next input, so each
  announcement appears in exactly one changed announcements section. Animation starts are delivered the same way.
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
| `AD_CLICK_THROUGH` | — | Ask the ad provider to register a click on the ad; the provider's click event names the page to open ([ADR-0065](../adr/0065-draw-learn-more-in-the-ad-band-and-keep-the-click-through-url-with-the-provider.md)) |
| `AD_PAUSE` | — | Ask the ad provider to pause the creative |
| `AD_RESUME` | — | Ask the ad provider to resume the creative |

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
| `name` | Stable name, such as `play_pause`, `seek_bar`, `mute`, `volume`, `settings`, `fullscreen`, `skip_ad`, `ad_learn_more`, or the name a custom control was registered with. The focus section refers to controls by name. |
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

`playhead` (`{position_us, rate, anchor_us}`), `duration_us`, `duration_known`, `live`, `at_live_edge`, `window_us` (`[start, end]`),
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
(`desktop`, `mobile` or `tv`), `rtl` (locale and menu direction), `control_bar_rtl` (control and timeline
direction) and `video_fit` (`contain`, `cover` or `stretch`, the value of `ui.video.fit`). Both direction fields are
booleans. A true value means right to left. A renderer that draws the picture itself applies `video_fit`; the layout
of captions and controls does not depend on it, because they sit in the player box and not in the cropped picture.
`video_fit` is absent from sections written before the key existed, and a renderer then takes `contain`.
`video_fill_mode` (`solid` or `ambient`) and `video_fill_color` are the values of `ui.video.fill.mode` and
`ui.video.fill.color`, and they are absent from older sections too. The colour is the setting as written, a token
reference such as `{player.video.backdrop}` or a colour in `#RRGGBB` or `#RRGGBBAA` form, so a renderer that draws the
picture in the DOM resolves a token reference through its own style variables, as the web element does, while Umbra
resolves the same value for the native presenters. A renderer without an ambient pass shows the solid colour for both
modes.

### `layout`

Section 11. `active` (false unless a theme is attached and `lux_ui_config::draws_theme_layout` is 1, with an empty
`name` and no regions), `name` (the layout in use),
`regions` (`{region, surface, rows}` in the order `top`, `centre`, `bottom`, `edge`; `surface` is `null` when the region
has none) and `ad_band` (control names). Each row is a list of items `{item, grow}`. A `slot` item adds `slot` and
`controls`, and a `progress` item adds `controls`. [UI](ui.md#theme-layouts) says how controls are placed.

A theme layout reorders the `controls` section and the focus graph, so it applies only to a renderer that places its
controls from this section. Such a renderer sets `draws_theme_layout`. A renderer that places controls by their `slot`
leaves it at 0: the colours, tokens, icons, animations and surfaces of the theme still reach it, and the controls,
their focus graph and this section are those of a UI without a layout.

The layout class is the `layout` of `lux_ui_create`. The `ui.layout.<class>` setting names the layout, and an empty value
selects the theme's default for the class. A theme that has no layout for the class, or a setting that names a layout
that does not serve it, is refused when the theme attaches to a UI that draws layouts. A later change to such a value
keeps the current layout.
`lux_ui_create` does not refuse the UI for this: for such a setting it takes the theme's default layout of the class, and
for a theme with no layout of the class it publishes an inactive `layout` section.

### `progress`

Section 12. It is published with or without a theme: `visible`, `awake`, `rest` (`hidden`, `line` or `buffered`), `wake`
(`always`, `hover` or `proximity`), `proximity_px`, `knob` (`always`, `awake` or `never`), `segments` (`none` or
`chapters`), `preview` (`none`, `time` or `thumbnail`), `idle` (`hidden` or `progress`), `time_mode` and `time_toggle`.
[UI](ui.md#progress-track-time-display-and-idle-state) defines each one.

### `animation`

Section 15. It holds what to animate now, and [`theme_animations`](#theme_animations) holds how. `give_way` asks the
renderer to stop animating while the device is under pressure. `starts` lists `{sequence, slot, direction, mirrored,
at_end, reduced, at_us, control, from, to}` and `loops` lists `{slot, static_icon, reduced}`.
[UI](ui.md#animation-slots) says when each one is published.

A renderer plays a start once, so it ignores a `sequence` that it has seen. With `at_end` it jumps to the end state, and
with `static_icon` it shows the icon without its loop. With `reduced` it plays the animation of the slot from
`theme_animations`, which holds the reduced forms once the renderer has reported reduced motion. A UI whose theme fills
no slot publishes no start and no loop.

### Text safety

Track labels and identifiers come from manifests and containers. The serialiser escapes quotation marks, backslashes
and control characters, passes well-formed UTF-8 through and writes U+FFFD for every byte that is not part of a
well-formed sequence. A number that is not finite is written as `null`.

## Theme sections

[ADR-0069](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md) step 4 publishes the
resolved theme beside the view model. The sections follow the six view model sections, in the order of
`LUX_UI_SECTION_*`: `THEME_PALETTE` (6), `THEME_TOKENS` (7), `THEME_ICONS` (8), `THEME_ANIMATIONS` (9) and
`THEME_SURFACES` (10). `THEME_FONTS` (14) joined later, so it follows the `layout`, `progress` and `size` sections.

`lux_ui_create` opens the theme before it returns: the theme that `ui.theme.id` names, or the build's first theme when
the setting is empty, with the entries of `ui.theme.options`
([ADR-0069](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md), "One resolver"). The
build [compiled](compiled-and-runtime-themes.md) its embedded themes, so the call parses none of them. A build with
`LUX_THEME_RUNTIME_LOADER` also accepts a theme registered with the player. The call fails with
`LUX_STATUS_INVALID_ARGUMENT` when no theme of the player has that identifier, so a UI always has a theme and every
theme section has a version of at least one. `LUX_THEMES` fixes the embedded set at build time ([embedding
themes](theme-bundle.md#embedding-themes-in-the-build)).

The call also installs the theme's [settings](theme-bundle.md#theme-layer-settings) in the player's theme layer, before
it reads the UI settings, so the first frame already draws them. `lux_ui_destroy` removes the layer. A theme with a
value that the settings store rejects leaves no theme layer and logs a warning, and the UI still attaches.

### Version negotiation

Two numbers keep an old renderer and a new engine apart.

- **The section count.** A section number is never reused and a number is only ever appended. A renderer built against
  `n` sections passes a frame structure that holds `n` versions, and the engine writes only those. It never sets a bit
  above `n`, so it neither sees nor reads a section it does not know. A new renderer on an old engine finds the version
  of the new section is zero and the read refused.
- **The document schema.** Every theme document carries `schema`, the number of its format, which is 1. A schema only
  grows by adding members, so a reader ignores a member it does not know. A change that cannot be an addition takes a
  new section number.

The JSON of a theme section is the canonical form of RFC 8785 behind a leading `version` and `schema`, so equal themes
give equal bytes. `version` is the revision of the section, which the engine raises when the published text of that
section changes. Setting the same theme or the same gamut again publishes nothing.

### Context selection

The renderer reports what it shows with `lux_ui_report_contexts`: a `lux_ui_contexts` of `scheme` (`LUX_UI_SCHEME_*`),
`contrast`, `density` (`desktop`, `phone`, `tablet` or `tv`), `motion` and `dynamic_range`. Zero in every member means a
dark, standard contrast, desktop, full motion, SDR renderer. The engine takes the matching
variant of a compiled theme, or resolves a runtime theme again with the overlays, and publishes the sections that
changed. A report made before a theme exists applies when the theme attaches. The reported motion also decides how later
slot starts and running loops of the [`animation`](#animation) section play, so a renderer reports again when the
preference of the platform changes.

- A renderer that has reported nothing gets the contexts of the attached theme, with the density of its layout class:
  `desktop`, `phone` for mobile, or `tv`.
- `ui.motion.reduce` set to `always` or `never` overrides the reported motion. `platform` follows the report.
- A theme need not offer both schemes. When it does not offer the reported one, it keeps its default scheme, the first in
  its manifest.
- If the theme cannot be resolved for the reported contexts, the call returns `LUX_STATUS_UNSUPPORTED` and the previous
  contexts stay.

A setting that changes only the theme sections wakes the renderer through the player's notify hook.

### Palette selection

The renderer reports the widest gamut that the display and the renderer both show with `lux_ui_report_gamut`: sRGB,
Display P3 or Rec. 2020. A UI starts in sRGB, which every renderer supports. The engine resolves the whole theme again
in that one palette, so a gamut change moves every colour in `THEME_TOKENS`, `THEME_ANIMATIONS` and `THEME_SURFACES`,
and the palette that those sections and `THEME_PALETTE` name, in one snapshot. `THEME_ICONS` does not change, because an
icon or a decoration carries no colour of its own. A gamut reported before a
theme exists applies when the theme attaches. The engine checks contrast in all three palettes when it registers a
theme, so a theme that resolves in sRGB resolves in the others. If a palette cannot be resolved, the call returns
`LUX_STATUS_UNSUPPORTED` and the previous palette stays.

### Switching and registering themes

[ADR-0080](../adr/0080-register-run-time-themes-with-the-player-and-follow-the-theme-settings-live.md) decides this
part. A UI follows `ui.theme.id`, `ui.theme.options` and `ui.theme.signature`. When one of them changes, the UI opens
the selected theme with the reported gamut and contexts and attaches it before the call that wrote the setting returns.
The renderer's next frame carries the theme sections that changed together with the `layout` section, and the notify
hook fires. A theme whose content equals the previous one publishes nothing. The pipeline is not touched, so playback
continues.

A selection that fails keeps the previous theme: an identifier that no theme has, a malformed option entry, a
contrast error for the options and contexts in use, or no layout for a UI that draws layouts.

`lux_theme_register` adds a `.lux` bundle to the themes of the player, with the rules of [the theme
registry](compiled-and-runtime-themes.md#the-theme-registry). It exists in every build. One without
`LUX_THEME_RUNTIME_LOADER` registers nothing: the call writes a report with the rule `theme.registry.unavailable` and
returns `LUX_STATUS_UNSUPPORTED`. The themes belong to the player, so a bundle can be registered before the UI is
created. A UI whose settings select the `id` of the bundle selects it at once, and the report says whether that
succeeded. On the web, `LuxPlayer.registerTheme` passes the bytes of a bundle and returns the parsed report, and
`LuxPlayer.getThemeReport` reads the latest one.

The Swift and Kotlin SDKs wrap the same two functions. `registerTheme` takes the bytes of a bundle, an optional digest
and the two choices, and returns a `LuxThemeReport`; `LuxPlayer.themeReport` reads the latest one. A refused bundle is
a report, not an error, so the caller reads `registered` in the report it gets back. `registerTheme` throws, as for
any unsupported call, when the library has no theme registration at all. The released Apple and Android libraries have
no runtime loader, so they switch between their compiled themes through `ui.theme.id` and report that they register
nothing.

In every SDK a digest that is given but empty is an invalid argument, as an empty bundle is, and the call throws
without writing a report. The digest is the only check on the bytes of a bundle until signatures are verified, so a
digest that the app failed to load must not read as no digest.

`lux_theme_read_report` returns canonical JSON for the latest registration or selection of the player, including the
selection that `lux_ui_create` makes:

| Member | Meaning |
| --- | --- |
| `operation` | `registration` or `selection` |
| `registered` | Registration only: whether the player holds the bundle |
| `version` | Registration only: the version of the bundle, empty when it was not read |
| `applied` | Whether this operation attached the theme named by `id` to the UI |
| `id` | The identifier of the bundle or of the selected theme |
| `diagnostics` | An array of objects with `severity` (`error` or `warning`), `rule`, `file`, `member` and `message` |

`applied` says what the operation did, not what the UI draws. A refused registration and a failed selection report
false and leave the drawn theme alone, also when they name the theme that is drawn. A bundle that is refused for its
version or its publisher still gives its `id` and `version`, so the report says which theme was refused. A bundle that
is refused before its manifest is read, for example on a digest mismatch or a contrast error, gives neither.

With `ui.theme.signature` set to `required`, a registration is refused and a selection sees only the themes of the
build. Setting it while the UI draws a registered theme returns the UI to the build's theme of that `id`, or to the
build's default theme, without the entries of `ui.theme.options` when they do not apply to it.

### `theme_palette`

| Member | Value |
| --- | --- |
| `theme` | The theme's identifier. |
| `palette` | `srgb`, `display-p3` or `rec2020`. |
| `contexts` | `{scheme, contrast, density, motion, dynamic_range}`: `dark` or `light`, `normal` or `high`, the density, `full` or `reduced`, and `sdr` or `hdr`. |
| `options` | The option values the theme resolved with, as an object. |

### `theme_tokens`

`palette` repeats the palette of the snapshot, and `tokens` maps each token name of the contract to `{type, value}`. The
`type` is the token's contract type. A renderer looks a token up by the name that the generated identifiers carry, which
are `ThemeIds` for TypeScript, Swift and Kotlin and `lux/design_tokens/theme_ids.h` for C++. The generators emit names
and types and no value. The value has one plain form for each type.

| Type | `value` |
| --- | --- |
| `color` | `{space, red, green, blue, alpha}` in the palette: `space` is the palette and the channels are encoded values rounded to five decimal places. |
| `dimension` | Pixels, as a number. A `rem` is 16 pixels. |
| `duration` | Milliseconds, as a number. |
| `number`, `fontWeight` | A number. |
| `fontFamily` | A list of family names, most preferred first. |
| `cubicBezier` | Four numbers. |
| `shadow` | A list of layers `{color, offsetX, offsetY, blur, spread, inset}`, outermost first, with the colour as above and lengths in pixels. |

An alias has been resolved by then, and a colour is never in the form that the theme was authored in.

### `media`

The picture behind the controls can be any colour, so what is drawn over the video takes the values of the dark scheme.
When the resolved scheme is light and the theme also has a dark one, `theme_tokens` and `theme_surfaces` each carry a
`media` member next to `tokens` and `surfaces`. It has the same shape and holds only the entries whose dark value differs,
resolved with the other contexts unchanged. It is absent in the dark scheme, for a theme without one and when nothing
differs.

### `theme_icons`

`icons` maps the name of each replaceable icon to `{view_box, nodes}`. A theme that does not supply an icon gets the
embedded one. `view_box` is `[x, y, width, height]`. `nodes` lists the elements of the icon in document order, each as
`{element, parent, attributes, commands}`: `parent` is the index of the parent node or `null`. A shape carries its
geometry as `commands` and not in `attributes`. A command is `["M", x, y]`, `["L", x, y]`, `["C", x1, y1, x2, y2, x, y]`
or `["Z"]`, always absolute. The other attributes keep their validated text, so a paint can name `data-token`. The icons
for platform routes (`airplay` and `cast`) are not replaceable and are not in the section.

`decorations` maps the name of each decoration of the theme to `{view_box, nodes}` of the same form. A surface names a
decoration, and a `path` or `clip` keyframe can.

### `theme_animations`

`palette` repeats the palette of the snapshot, and `animations` maps the name of each animation slot that the theme fills
to `{loop, alternate, duration_ms, delay_ms, tracks}`. The animations are those of the active motion context: with reduced
motion, a slot that the theme gives no reduced form is absent. `slots` lists every slot that the theme fills and
`reduced_slots` those with a reduced form; both are the same in either motion context. The engine schedules the
[`animation`](#animation) section from them. A track is
`{target, property, origin, stop, stagger_ms, keyframes}`, where `origin` is `[x, y]` as fractions of the target and
`stop` is the index of a gradient stop. A keyframe is `{offset, value, easing}`, with `offset` from 0 to 1. The `value`
depends on the property.

| Property | `value` |
| --- | --- |
| `opacity`, `rotate`, `dashOffset`, `stopOffset` | A number. |
| `translate`, `scale`, `trim` | Two numbers. |
| `path`, `clip` | The name of an icon or a decoration, or `from` or `to` for the icons of the slot. |
| `fill`, `stroke`, `stopColor` | A colour, in the form of a `color` token. |

`easing` shapes the way from its keyframe to the next one. It is `{kind: "linear"}`, `{kind: "curve", curve}` with the
four numbers of a cubic Bézier curve, or `{kind: "samples", samples}` with progress values at equal steps of time, which
is how a spring arrives. The engine has already sampled a colour change into linear steps along the OKLCH path, so a
renderer mixes neighbouring colour keyframes linearly.

### `theme_surfaces`

`palette` repeats the palette of the snapshot. `surfaces` maps the name of each surface to `{kind}` and the members that
its kind has: `color` for `solid` and `scrim`, and `tint`, `fallback` and `filter` for `glass`. A surface can also name a
`decoration`. A renderer that cannot draw glass, or must not under
[ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md),
fills with `fallback`.

`filters` maps the name of each filter stack to `{operations}`, in the order to apply them. An operation is `{op}` with
the parameters of that operation as numbers, and `color` as a colour for `tint`. A stack that names a registered effect
also has `effect`, which is `{name, parameters}`, and its `operations` are then the built-in fallback for a renderer that
does not know the effect. The `ui.video.fill.filter` setting and the `filter` of a glass surface refer to these names.

### `theme_fonts`

`fonts` maps each key of the manifest's `fonts` section to `{family, faces}`, and is empty for a theme that ships no
font. A face is `{data, style, weight}`: `data` is the whole font file in padded base64, `style` is `normal` or
`italic`, and `weight` is the lowest and highest weight as two numbers. A `fontFamily` token refers to a font by its
key. A key with no entry here falls to the next entry of the token's list, which is how a skipped font behaves.

The bytes are the sanitiser's rewritten font, never the file that the theme shipped. `lux-theme compile` and
`lux-theme pack` apply the [font rules](../guides/theme-fonts.md) and keep what they rewrite, in the format of the file,
so an embedded theme can publish WOFF2. The runtime loader applies the rules again to a bundle and publishes what the
sanitiser returns, which is TrueType or OpenType even for a WOFF2 file. A renderer reads the format from the bytes. A
build without the sanitiser publishes no font from a runtime bundle and reports `font_sanitiser_unavailable`. The
section does not change with the palette or the contexts, so its version stays the same while a theme is attached.

## Size section

The size section (`SIZE`, 13) publishes the preferred aspect ratio that [Preferred aspect ratio](ui.md#preferred-aspect-ratio)
computes. It is a view model section, but its number follows the theme, `layout` and `progress` sections because a section number is never
reused and a number is only ever appended. It is not one of the first `LUX_UI_VIEW_MODEL_SECTION_COUNT` entries, and a
renderer that wants it passes a frame structure that holds all `LUX_UI_SECTION_COUNT` versions.

The JSON is the output of `SizeSectionToJson`:

| Member | Value |
| --- | --- |
| `version` | The section's version. It rises once for each change of the section's content. |
| `active` | `true` while the presentation is inline. Full screen and picture-in-picture ignore the section, so a renderer does not apply the ratio while it is `false`. |
| `mode` | `"fixed"` or `"dynamic"`, from `ui.size.mode`. |
| `latched` | `true` once the ratio comes from the picture of the source. It is `false` in `fixed` mode and before the first picture in `dynamic` mode. |
| `aspect_ratio` | `{"width": w, "height": h}`, two positive integers. |

The version follows the section, so a renderer re-reads it when the bit is set. A new latch raises it once. A
rendition switch that keeps the ratio within one per cent of the latched one does not change the section, and so does
not raise the version.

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
| `region_backgrounds` | The background of every region that has showing cues and an authored background, one per track and region, each `{track, region, x, y, width, height, colour}`: the region rectangle in percent of the safe rectangle, clipped to it, and `colour` as `#rrggbbaa` with the region's opacity applied. A renderer paints each one beneath every cue, so cues of one region never stack their backgrounds. It follows the first cue of its region when the renderer moves that cue, and the viewer's window colour or opacity preference replaces it |
| `region_flows` | The WebVTT regions that have showing cues, one per track and region, each `{track, region, x, y, width, height, scroll}`: the region rectangle in percent of the safe rectangle, clipped to it, and `scroll` true for `scroll:up`. A renderer lays the cues that name the region out inside the rectangle instead of using their own placement: each cue is as wide as the region, cues stack from the bottom edge in the order of `cues`, and the overflow is clipped. When `scroll` is true the older cues move up over 0.433 seconds as a newer one starts, as the WebVTT rendering rules ask. A cue whose region is not listed keeps its own placement |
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
| `writing_mode` | `horizontal`, `vertical_rl` when the lines of a vertical cue progress from right to left, or `vertical_lr` when they progress from left to right |
| `direction` | `ltr` or `rtl` |
| `text_align` | `left`, `centre` or `right`, resolved against the direction |
| `placement` | `flow` for cues that avoid each other, or `fixed` for a positioned ASS cue that stays where its author put it |
| `box` | `{horizontal, vertical}`, two axis placements, below |
| `fade_in_us`, `fade_out_us` | Fade durations, 0 when none |
| `line_height` | 0 for the renderer's normal line height. Otherwise the line pitch in the units of `font_size_basis_height`, which is then not 0, so a renderer scales it as it scales run sizes. TTML cues take it from `tts:lineHeight` |
| `font_size_basis_height` | 0 when every run `font_size` is in CSS pixels. Otherwise the height of the video rectangle, in the units of `font_size`, so a renderer scales each run size by the height of the video rectangle divided by this value. TTML cues use 100 (percentages of the frame height) |
| `runs` | The styled runs: `{text, voice, language, classes, bold, italic, underline, font_family, font_size, colour, background}`, where `font_size` is in CSS pixels, or in the cue's `font_size_basis_height` units when that is not 0, or 0 for the default, `colour` is `#rrggbbaa` or `null`, and `background` is the author's `#rrggbbaa` run background or `null` when the author set none |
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
alignment as the anchor. The lines of a vertical cue run across the horizontal axis. They count from the right
edge for `vertical_rl` and from the left edge for `vertical_lr`, whatever the sign of the line. A renderer keeps the box inside the safe rectangle and moves overlapping `flow` cues apart.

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
| `CApiUiTest` in `lux_c_api_consumer` (`c_api_ui_test.cc`, `c_api_ui_consumer.c`) | Handle lifetime, the owner thread, argument checks, frames, pinned sections, every intent kind, keys, effects with and without text, live `ui.*` and seek-mode settings, custom controls, the second pump and a pure C11 consumer |
| `lux_c_api_ui_unsupported_test` | The functions of a build without the UI module |

## Not yet covered

- The browser's picture-in-picture and iOS fullscreen calls (#155). The web binding is `LuxUi`, described in
  [Web binding for the UI projection](web-ui-binding.md), and `<lux-player>` renders its sections
  ([the element](web-player-element.md)). The caption layer that paints the [caption frames](#caption-frames) is
  described in [Web caption layer](web-caption-layer.md).
- The web binding reads `SIZE` through `section("size")`, and the web player element
  [applies it](web-player-element.md#preferred-aspect-ratio). The desktop window does not read it yet (#1891).
- A provider written in C++ feeds the driver through `umbra::ads_ui::AdUiBridge`. A provider that the host runs, such as
  web IMA, reports its events with `lux_ui_report_ad_event`. Both use `umbra::ads_ui::AdUiTranslator`.
- `UiDriver` reports no resample ratio from `Player`, so the playhead rate is the playback rate.
