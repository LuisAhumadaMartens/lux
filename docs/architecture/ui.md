# Headless UI state machine

[ADR-0028](../adr/0028-headless-ui-state-machine.md) (D-28) chose a typed reducer over `std::variant` regions that
publishes frame-coalesced snapshots. This page documents the `umbra::ui` module that implements it (#97): the
regions, the order in which they reduce, timers, the ViewModel, the playhead, input, focus, accessibility, custom
controls and the prototype-gate results. Code comments are not used in Lux, so these rules live here.

The headers are in `umbra/ui/internal_include/umbra/ui/`. They use Abseil and the injected `TickClock`, so they are
not installed. The module depends on `umbra::base` and `penumbra::interface` only, and no renderer or platform code.

The driver that connects the machine to a player, and the projection of the machine to renderers through the C ABI,
are described in [UI projection](ui-projection.md)
([ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md)).

## Shape of the machine

```text
 renderer / engine / ads / app          UiMachine (one sequence)                       renderers
 ─────────────────────────────          ────────────────────────                       ─────────
 Intent ──────────┐
 EngineEvent ─────┤                      Normalize ─► region reducers ─► cross rules
 CatalogChange ───┼─► Dispatch(Input) ──►        (pure: Reduce)              │
 TimerFired ──────┘          │                                               ▼
                             │            UiState (immutable) ──► BuildViewModel ─► snapshot
                             ▼                                           │ at most one frame request
                      effects (sequenced)                                ▼ per frame
                      applied by a driver                        TakeSnapshot() at frame start
```

- `Reduce(previous, config, now, input)` is a pure function. It returns the next `UiState` and a list of `Effect`
  values. `UiMachine` reads the injected `TickClock`, sequences the effects and publishes the snapshot.
- Effects are values: `PlayerPlay`, `PlayerPause`, `PlayerSeek{position, precise}`, `PlayerSetVolume`,
  `PlayerSetMuted`, `PlayerToggleCaptions`, `RequestPresentation`, `StartTimer`, `BackToApp`, `CustomAction`, `MenuChoice`,
  `SkipAdRequested` and `SetCaptionMirroring{enabled}`. A thin driver applies them to the player (ADR-0023) and to the embedder's runner.
- The machine reads no system clock and uses no randomness.

## Regions

Each region is a `std::variant`, so it is never in two states at once and a state's data exists only in that state.

| Region | States |
|--------|--------|
| Playback | `Idle`, `Loading{spinner}`, `Playing`, `Paused`, `Buffering{spinner}`, `Ended`, `Error{code}` |
| Chrome | `Shown`, `AutoHiding{deadline}`, `Pinned{menu, pointer, scrub}`, `Hidden` |
| Menu | `Closed`, `Open{path, highlighted}` |
| Ad | `Content`, `Break{owner, skip}` |
| Presentation | `Inline`, `Fullscreen`, `PictureInPicture{restore, captions_mirrored, menu, focus}` |
| PiP request | `None`, `Held{automatic}` |
| Scrub | `Idle`, `Scrubbing{fraction}` |
| Focus | `None{restore}`, `On{target, restore}` |

Facts that are not modes (the `paused` attribute, volume, mute, duration, the seekable window, buffered ranges, the
playback rate and resample ratio, and the playhead) live in `Media`.

```mermaid
stateDiagram-v2
  state Playback {
    [*] --> Idle
    Idle --> Loading: LoadStarted
    Loading --> Paused: CanPlay while paused
    Loading --> Playing: CanPlay while playing
    Paused --> Playing: play (intent or event)
    Playing --> Paused: pause, PlayRejected
    Playing --> Buffering: Waiting
    Buffering --> Playing: PlaybackStarted
    Buffering --> Paused: pause
    Playing --> Ended: PlaybackEnded
    Ended --> Playing: play
    Loading --> Error: PlaybackFailed
    Playing --> Error: PlaybackFailed
    Error --> Idle: SourceCleared
  }
  state Chrome {
    [*] --> Shown
    Shown --> AutoHiding: playing, any activity
    AutoHiding --> Hidden: deadline reached
    AutoHiding --> Shown: playback stops
    Shown --> Pinned: menu open, pointer over, scrubbing
    AutoHiding --> Pinned: menu open, pointer over, scrubbing
    Hidden --> Pinned: menu open, pointer over, scrubbing
    Pinned --> AutoHiding: pins released while playing
    Pinned --> Shown: pins released while not playing
    Shown --> Hidden: HideControls
    Hidden --> AutoHiding: activity while playing
    Hidden --> Shown: activity while not playing
  }
  state Menu {
    [*] --> Closed
    Closed --> Open: OpenMenu
    Open --> Open: navigate, enter or leave a submenu
    Open --> Closed: Back at the root, choice, ad break
  }
  state Ad {
    [*] --> Content
    Content --> Break: AdBreakStarted
    Break --> Content: AdBreakEnded
  }
  state Presentation {
    [*] --> Inline
    Inline --> Fullscreen: PresentationChanged
    Fullscreen --> Inline: PresentationChanged
    Inline --> PictureInPicture: PresentationChanged, suspends the UI
    Fullscreen --> PictureInPicture: PresentationChanged, suspends the UI
    PictureInPicture --> Inline: PresentationChanged, restores the UI
    PictureInPicture --> Fullscreen: PresentationChanged, restores the UI
  }
  state PipRequest {
    [*] --> None
    None --> Held: EnterPip or AppBackgrounded in an ad break
    Held --> None: break ends (requests PiP), CancelPip, AppForegrounded if automatic
  }
  state Focus {
    [*] --> None
    None --> On: FocusChrome, Focus, FocusTraverse
    On --> None: chrome hidden
    On --> On: MoveFocus, hidden control
  }
```

The diagram is written by hand. Generating it from the variant alternatives at test time, as ADR-0028 describes,
is a follow-up.

## Order of reduction

`Reduce` runs these steps in this fixed order. Each region reducer reads the previous state of every region and the
already reduced state of the regions before it, and returns only its own region.

1. **Normalise.** Resolves what an intent means from the current state. A `Navigate` becomes a menu move, a slider
   adjustment, a focus move or a desktop shortcut. `Back` becomes `MenuBack`, `HideControls` or `PassBack`.
   `Activate{id}` becomes the control's own intent. An intent that targets a hidden or disabled control, a seek in
   an ad break, or any control input that does not target a visible, enabled control is dropped here, so a hidden
   control cannot be activated by input or through the API. Pointer input in the provider-reserved ad rectangle is
   left to the provider by each renderer; the reduced band remains interactive.
2. **Catalogue:** custom controls and the menu tree.
3. **Media**, then **Playback**, **Ad**, **Scrub** and **Menu**.
4. **Ad rule.** An ad break closes the menu and ends a scrub.
5. **Menu rule.** A menu whose path or highlight no longer exists closes.
6. **Presentation and PiP request.** See [Picture-in-picture](#picture-in-picture).
7. **PiP rule.** While in PiP, the menu is closed and a scrub ends. When PiP ends, the suspended menu reopens.
8. **Chrome.** Reads the menu, scrub and playback regions: an open menu or a scrub pins the chrome, and the chrome
   is not hidden while it is pinned. It is always hidden in PiP, and any exit from PiP wakes it.
9. **Focus.** Applies the focus intent, then hands focus to the nearest focusable control when the target stops being
   focusable, and clears focus when the chrome hides, keeping the target as the restore target. Focus moves to the
   skip control when it becomes available in an ad break.
10. **Playhead rule.** Rebases the playhead when the effective rate changes.
11. **Value rule.** Samples the slider value text and arms its timer while playing.
12. **Announcement rule.** Compares the previous and next state and queues announcements.

`CheckInvariants(state, config)` returns the violations of these invariants: no menu or scrub in an ad break; the
chrome is not hidden while a menu is open; the menu path and highlight exist; the chrome pins match the regions; the
playhead rate is the effective rate; the focus target is a visible, enabled, focusable control; every focus edge
names an existing focusable control; ad mode shows none of the controls it hides; in PiP the chrome is hidden, no
control is visible or focusable, and no menu, scrub or focus is active; and a held PiP request exists only in an ad
break, outside PiP, with playback available. `UiMachine` asserts it in
debug builds, and the tests and the fuzz call it after every step.

## Picture-in-picture

ADR-0040 (D-24) models PiP as a presentation mode whose entry suspends the UI and whose exit restores it, so every
renderer and SDK behaves the same. Like fullscreen, the machine requests PiP with an effect and the engine or SDK
confirms it with `PresentationChanged`, because only the platform knows whether it succeeded.

| Input | Meaning |
|-------|---------|
| `EnterPip` | The user pressed the PiP button. Needs playback to be available and the machine not in PiP. |
| `ExitPip` | Leave PiP. In a held state it cancels the request instead. |
| `TogglePip` | Exit when in PiP, cancel when held, otherwise enter. |
| `CancelPip` | The user no longer wants a held request. |
| `AppBackgrounded` | The app or tab went to the background. Enters like `EnterPip` when `pip_auto_enter` is on and media is playing, and marks a held request as automatic. |
| `AppForegrounded` | Drops a held request that was automatic, because the reason for it is gone. A request the user made is kept. |

Effects a renderer or SDK applies:

- `RequestPresentation{picture_in_picture}` enters native PiP: the `<video>` element, Document PiP, iOS
  `AVPictureInPictureController` or Android PiP mode.
- `RequestPresentation{mode}` with `Inline` or `Fullscreen` leaves PiP and goes to that mode. `ExitPip` requests the
  mode that PiP interrupted. When the platform ends PiP itself and reports `Inline`, the machine restores the previous
  mode and, if that was fullscreen, requests it.
- `SetCaptionMirroring{true}` is emitted on entry and `{false}` on exit when `ui.pip.mirror_captions` is on. A
  renderer mirrors the caption cues to native text tracks (#354) and removes them again. The state records whether
  mirroring was started, so the exit always undoes what the entry did.

**Suspend.** While in PiP the chrome is hidden, so no control is visible or focusable. The modes section sets
`suspended`, which tells the renderer to hide the controls and the caption overlay. An open menu is closed, a scrub
ends and focus is cleared, and the PiP state keeps the menu and the focus target. Intents that address Lux's own
surface (menu, focus, chrome, scrub, fullscreen and control activation) are dropped. Play, pause, seek, volume, mute,
`Back` and `PassBack` still work, because a media key or a native PiP control can reach them.

**Restore.** `PictureInPicture.restore` holds `Inline` or `Fullscreen`, the mode that was active on entry, and exit
returns exactly that mode (`pip_restore` in the ViewModel). The chrome returns, with auto-hide if playing. The menu
reopens when it still exists and the machine is not in an ad break. Focus returns to the control that held it.

**Ad breaks.** The machine never requests PiP while an ad break is active. A request made in a break, including one
made while an ad provider owns input, becomes `Held{automatic}` and nothing is emitted. When the break ends, the
machine emits one `RequestPresentation{picture_in_picture}` if the request is still wanted. It is dropped when the
user cancels it, when an automatic request meets `AppForegrounded`, when playback becomes unavailable and when the
platform enters PiP on its own. The modes section exposes `pip.held`. The [ADR-0040 erratum](adr-0040-erratum.md)
records that ADR-0040's "no PiP entry during breaks" means held and then entered, not dropped. If the platform enters
PiP itself during a break, the machine records the fact and emits nothing.

**Settings.** `UiConfig` has `pip_auto_enter` (`ui.pip.auto_enter`, default off) and
`pip_mirror_captions` (`ui.pip.mirror_captions`, default on). These fields stand in for the schema settings until
the runtime wires them, as for the other `UiConfig` fields.

The PiP button itself is a renderer control that sends `TogglePip`. A built-in control with capability detection
belongs to the web renderer (#155).

## Timers

Timers are events. A reducer that needs a timeout allocates a generation number from `UiState::next_timer` and emits
`StartTimer{kind, generation, delay}`. The driver posts a delayed task to the embedder's runner, which feeds back
`TimerFired{kind, generation}`. The machine ignores a timer whose generation is not the one stored in the owning
region, so a timer that was overtaken (a short stall that resolved, an auto-hide that was extended) is harmless.

| Kind | Armed | On a valid fire |
|------|-------|-----------------|
| `kAutoHide` | The chrome starts auto-hiding. Activity moves the deadline and arms no new timer. | Hides the chrome, or re-arms for the remaining time when the deadline moved. |
| `kSpinner` | Entering `Loading` or `Buffering`. | Shows the spinner, so a stall shorter than `spinner_delay_ms` never flickers. |
| `kValueText` | Playback starts and after each fire. | Samples the seek slider's value text every 5 seconds, so a screen reader does not chatter. |

Tests use `Harness` (`test/umbra/ui/harness.h`), which applies `StartTimer` effects on a `FakeTickClock` and fires
them in order as the clock advances. Nothing sleeps.

## ViewModel and snapshots

`ViewModel` has six sections, each with a `version` that increases whenever the section changes: **controls**,
**menu**, **seek bar** (with the playhead), **focus** (target, restore target and the edges in each direction),
**announcements** and **modes** (the playback phase, the spinner, the error panel with its catalogue code, the
chrome, ad mode with its phase, input owner, skip owner and state, countdown and pod position, presentation, the PiP state (`suspended`, `held`, `restore`,
`captions_mirrored`), layout direction). It holds no display text.
Labels, value text and announcements are string keys with typed arguments.

- A step builds the next ViewModel and compares it with the published one. Nothing is published when nothing
  changed. When something changed, the machine calls the renderer's frame-request hook once, and the renderer calls
  `TakeSnapshot()` at the start of its next frame. Further changes before that call do not call the hook again.
- A snapshot is an immutable `shared_ptr<const ViewModel>`. A renderer may draw from it on its own render thread.
- Announcements are never dropped by coalescing. Each has a sequence number. An announcement that a taken snapshot
  carried is removed from later snapshots, and a renderer announces only sequence numbers it has not seen.
- Each field's `stable` or `experimental` label belongs in the sidecar reference, which the documentation task adds.

## Playhead

The seek bar section carries `Playhead{position_us, rate, anchor_us}`. The anchor is on the player's monotonic clock,
which `UiMachine::NowMicros()` exposes. A renderer draws `position + rate × (t − anchor)` clamped to the seekable
window, where `t` is the frame's target presentation time when the platform reports one.

The rate is the playback rate times the resample ratio of ADR-0024. It is zero while playback is not in `Playing`,
while a seek is outstanding and while the user scrubs. A new playhead is published only when extrapolation would go
wrong: on a rate change, a seek, a `Seeked`, a state change or a `TimeUpdate` that drifts by more than 150 ms. Steady
playback publishes nothing per `timeupdate`. The elapsed-time text is formatted by renderers from the playhead.

Scrubbing follows the ADR: the thumb follows the pointer from the scrub state in every frame, the engine receives the
latest position through a non-precise `PlayerSeek` with at most one outstanding (the next goes out on `Seeked`), and
`ScrubEnd` sends a precise seek.

## Input

Renderers normalise physical input into intents. The keyboard map is data in `keyboard_map.h`
(`kKeyboardMap`, `KeyToIntent`) and shared by every renderer.

| Key | Intent | Effect |
|-----|--------|--------|
| `Space`, `k`, `MediaPlayPause` | `TogglePlay` | Toggles at once and sends `PlayerPlay` or `PlayerPause` |
| `MediaPlay`, `MediaPause` | `Play`, `Pause` | |
| `j`, `l` | `SeekSteps(∓2)` | Seeks two steps (`ui.controls.seek_step_ms`) |
| `ArrowLeft`, `ArrowRight` | `Navigate` | Desktop: seek one step. TV: wake the chrome and move focus |
| `ArrowUp`, `ArrowDown` | `Navigate` | Desktop: volume by `ui.controls.volume_step`. TV: as above |
| `m` | `ToggleMute` | |
| `c` | `ToggleCaptions` | Sends `PlayerToggleCaptions`; the driver hides the showing caption track or shows the last one shown |
| `f` | `ToggleFullscreen` | Sends `RequestPresentation`; the engine confirms with `PresentationChanged` |
| `Enter` | `ActivateFocused` | Activates the focus target or the highlighted menu item |
| `Escape` | `Back` | Closes the menu (one level at a time), then hides the chrome, then `BackToApp` |
| `Tab`, `Shift+Tab` | `FocusTraverse` | Shows the chrome and moves focus through the controls |

Touch toggles the chrome with `ToggleControls`, and
double-tap seeking waits for its setting (#53). Pointer activity is `PointerActivity`, and `PointerEntered` and
`PointerLeft` pin the chrome while the pointer is over the controls.

During an ad break, renderers wrap keyboard-derived intents as `KeyboardInput`. The live
`ads.ui.keyboard_shortcuts_during_ads` setting defaults to `media_keys_only`: `none` suppresses every shortcut
except Escape leaving fullscreen, `media_keys_only` allows play, pause and mute shortcuts, and `all` allows the
other player shortcuts. Escape never passes back to the app during an ad. Pointer and focused-control activation
remain separate inputs, so the setting does not disable the reduced ad band. Tab traversal, Enter activation and
TV arrow-key focus navigation stay available for accessible controls in every mode.

## Focus

The machine's focus target is authoritative. The focus graph follows the order of slots: the seek bar above a row of
the leading controls and then the trailing controls.

- A focused **seek bar** consumes left and right (seek one step); down goes to the primary control.
- A focused **volume slider** consumes up and down (volume step); left and right move focus.
- Every other control moves focus left and right along the row, and up to the seek bar.
- With the menu open, directions navigate the menu. With no focus on desktop, directions are the shortcuts above. With
  no focus on TV, any direction wakes the chrome and focuses the restore target, or the play button if there is none.
- A focus change the platform makes itself arrives as `FocusControl{id}`. The machine accepts it for a focusable
  control and otherwise keeps its own target.

**Right-to-left.** ADR-0028 left open whether the seek bar and transport controls mirror. The rule, for every
renderer, is that the control bar does **not** mirror, following Material Design: time still runs left to right, and
the seek bar's left and right still mean back and forward. Menus **do** mirror: with `rtl` set, left enters a
submenu and right leaves it. `rtl` and the layout are in the modes section of the ViewModel.

## Accessibility

Controls carry an APG role (`button` or `slider`), a label key, value text and states.

- Seek and volume are sliders with a minimum, maximum and current value, plus value text
  (`value.time_of_total{elapsed_s, total_s}`, `value.live{behind_s}`, `value.percent{percent}`, `value.muted`).
- Settings is a menu button with `expanded`. Play and pause is one button whose label changes
  (`control.play`, `control.pause`). Mute and fullscreen are toggle buttons with a fixed label and a `pressed`
  state, so a control never changes both its label and its pressed state.
- Announcements cover discrete events only: `announce.play`, `announce.pause`, `announce.seeked{position_s}`,
  `announce.error{code}` (assertive) and `announce.ad_started`.

## Menu tree and pointer selection

`SetMenu{root}` replaces the menu tree. Each `MenuNode` has an `id`, a `label_key`, a kind (`submenu`, `choice` or
`toggle`), a `selected` flag and children. A node whose label comes from the stream, such as an audio track name,
carries `label_args` for its `label_key`, so a generic message such as `menu.literal` can show a name that is not
localisable. `label_args` appears in the ViewModel JSON only when it is not empty.

Keyboard and D-pad input move through the menu with `MenuNavigate`, `MenuActivate` and `MenuBack`. A pointer uses
`MenuPick{index}`, which highlights the row at `index` in the current level and activates it as `MenuActivate` would:
a submenu opens, a choice emits `MenuChoice{item_id}` and closes the menu, and a toggle emits `MenuChoice{item_id}`
and stays open. An index past the end of the level, or a pick while the menu is closed, changes nothing.

## Custom controls and settings

`RegisterControl{name, label_key, icon_token, slot}` adds a control of kind `custom` after the built-in controls of
its slot. It joins the focus graph and the accessibility model. `UpdateControl{name, visible, enabled, pressed}`
changes its state, and activating it emits `CustomAction{name}`. Ad mode hides custom controls.

`UiConfig` holds the settings. `umbra::player_ui::UiConfigFromSettings` fills it from the schema keys when a UI is
created through the driver ([UI projection](ui-projection.md)); a change to a key reaches a running machine through
`UiMachine::SetConfig` ([live configuration](ui-projection.md#live-configuration)). A machine constructed directly, as the desktop window still does, uses the defaults:

| Field | Key | Default |
|-------|-------------|---------|
| `auto_hide_ms` | `ui.controls.auto_hide_ms` | 3000 |
| `seek_step_ms` | `ui.controls.seek_step_ms` | 5000 |
| `volume_step` | `ui.controls.volume_step` | 0.05 |
| `spinner_delay_ms` | `ui.spinner.delay_ms` | 500 |
| `hidden_controls` | `ui.controls.hidden` | none |
| `control_order` | `ui.controls.order` | built-in order |
| `pip_auto_enter` | `ui.pip.auto_enter` | off |
| `pip_mirror_captions` | `ui.pip.mirror_captions` | on |
| `ads_keyboard_shortcuts` | `ads.ui.keyboard_shortcuts_during_ads` | `media_keys_only` |

## Tests

`test/umbra/ui/` holds three suites for the machine and a benchmark. The suites for the driver, the menu and the
serialiser are listed in [UI projection](ui-projection.md#tests).

- **Behaviour tests** cover auto-hide, the spinner delay, the error panel, scrubbing and the seek preview, the
  playhead, frame coalescing, section versions, announcements, menus, ad mode, focus, custom controls, the keyboard
  map and presentation.
- **Golden tests** replay a scripted scenario of intents, engine events and clock advances for each of 35 states and
  compare the effects and the final snapshot, as JSON, with `test/umbra/ui/golden/<scenario>.json`. A missing golden
  is written and the test fails, so review and commit the new file. To change one on purpose, delete it and rerun.
  The `view_model` object is written by the production serialiser in `umbra/ui/view_model_json.h`, one member per
  section, so a golden file holds exactly what `lux_ui_read_section` returns.
- **Intent fuzz.** Fixed seeds drive thousands of seeded intents, engine events, catalogue changes, timer events and
  clock advances through the machine and check the invariants after every step. A hidden or disabled control must
  never produce an effect. A failure reports its seed and the last twelve inputs; turn the sequence into a golden
  scenario.
- **`ui_benchmark`** measures one input followed by one snapshot.

Run them with `ctest --preset debug -R umbra_ui`.

## Prototype gate

| Measure | Result |
|---------|--------|
| Code size | 2,501 lines in `umbra/ui`; 75.6 KB of code (`__TEXT`, Release, Apple Clang, arm64) in `libumbra_ui.a` |
| Clean compile time of `umbra_ui` | 3.0 s wall, 12.5 s CPU for eight translation units (Release, `-j4`, on a heavily loaded machine) |
| One input followed by one snapshot (Release) | 2.1 to 2.5 µs for focus moves, playhead corrections and menu navigation (`ui_benchmark`, Apple M-series), about 0.06 % of the 4.2 ms budget; Debug is about 65 µs |

The budget is 4.2 ms, one 240 Hz frame. The benchmark shows no sign that entry and exit bookkeeping is getting
messy: the cross-region rules are short and their order is fixed, and the fuzz found no failure traced to a missed
entry or exit, so the typed reducer stays.

## Follow-ups

- The diagram generator, which builds the Mermaid page from the variant alternatives at test time and checks it for
  drift.
- The `ui.*` schema keys (#53) and their wiring to `UiConfig` once the settings runtime (#54) is on `main`.
- The desktop window still applies effects itself; #928 moves it onto `UiDriver`
  ([UI projection](ui-projection.md)).
- The caption menu and its `c` shortcut (#140), the full ad region (#164), the settings panel (#160) and the
  fullscreen details of the presentation region (D-24). PiP is covered above.
- The seek bar's UI timeline, ad and cue markers (D-26).
- String catalogue, the sidecar field labels and the shared icon set.
- Playhead samples stamped with the monotonic time at which they were taken (#96, D-02).
