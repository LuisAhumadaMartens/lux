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
  `PlayerSetMuted`, `PlayerToggleCaptions`, `PlayerSeekToLive`, `RequestPresentation`, `StartTimer`, `BackToApp`, `CustomAction`, `MenuChoice`,
  `SkipAdRequested`, `SetCaptionMirroring{enabled}`, `AdClickThroughRequested`, `AdPauseRequested` and
  `AdResumeRequested`. A thin driver applies them to the player (ADR-0023) and to the embedder's runner.
- The machine reads no system clock and uses no randomness.

## Regions

Each region is a `std::variant`, so it is never in two states at once and a state's data exists only in that state.

| Region | States |
|--------|--------|
| Playback | `Idle`, `Loading{spinner}`, `Playing`, `Paused`, `Buffering{spinner}`, `Ended`, `Error{code}` |
| Chrome | `Shown`, `AutoHiding{deadline}`, `Pinned{menu, pointer, scrub}`, `Hidden` |
| Menu | `Closed`, `Open{path, highlighted}` |
| Ad | `Content`, `Break{owner, skip, click_through}` |
| Presentation | `Inline`, `Fullscreen`, `PictureInPicture{restore, captions_mirrored, menu, focus}` |
| PiP request | `None`, `Held{automatic}` |
| Scrub | `Idle`, `Scrubbing{fraction}` |
| Focus | `None{restore}`, `On{target, restore}` |

Facts that are not modes (the `paused` attribute, volume, mute, duration, the seekable window, buffered ranges, ad
markers, the playback rate and resample ratio, and the playhead) live in `Media`.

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
3. **Media**, then **Playback**, **Ad**, **Scrub** and **Menu**. When the menu tree changes under an open menu, the
   path and the highlight follow their items by id, so a row that arrives above them, such as Audio or Quality once
   the tracks are known, does not move the highlight to another item. A submenu on the path that no longer exists
   closes the menu.
4. **Ad rule.** An ad break closes the menu and ends a scrub.
5. **Menu rule.** A menu whose path or highlight no longer exists closes.
6. **Presentation and PiP request.** See [Picture-in-picture](#picture-in-picture).
7. **PiP rule.** While in PiP, the menu is closed and a scrub ends. When PiP ends, the suspended menu reopens.
8. **Chrome.** Reads the menu, scrub and playback regions: an open menu or a scrub pins the chrome, and the chrome
   is not hidden while it is pinned. It is always hidden in PiP, and any exit from PiP wakes it.
9. **Focus.** Applies the focus intent, then hands focus to the nearest focusable control when the target stops being
   focusable, and clears focus when the chrome hides, keeping the target as the restore target. Focus moves to the
   skip control when it becomes available in an ad break. When the break ends, focus returns to the control the viewer
   was on before the break moved it, unless the viewer has chosen another control since. Skip and Learn more are never
   returned to.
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
| `EnterPip` | A request to enter PiP. Needs playback to be available and the machine not in PiP. |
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
  renderer mirrors the caption cues to native text tracks and removes them again (the web renderer does, #354). The state records whether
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

**The button.** `pip` is a built-in toggle control in the trailing slot. Capability detection belongs to the host,
which reports the answer for each mode with `PresentationAvailabilityChanged`. The control is visible only while the
last report for picture-in-picture said available, `ui.pip.enabled` is on and no ad break is active, and it is enabled
once playback is available. Activating it acts as `TogglePip`. A host that never reports availability, such as the
desktop window, shows no button. The report describes the host and not the media, so it outlives a change of source.

**Fullscreen availability.** The same event carries the answer for fullscreen, which starts available. While the host
says it is unavailable the `fullscreen` control is hidden, unless the platform is in fullscreen, where the control
stays so that the viewer can leave. The report for inline is ignored. Availability decides what the built-in controls
offer: an intent that a host or a key dispatches still raises `RequestPresentation`, and the host answers it.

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
| `kLateFrame` | The host reports a late frame (`FrameLate`). Each report re-arms it and takes the newer generation. | Ends the two-second hold during which animations give way. |

Tests use `Harness` (`test/umbra/ui/harness.h`), which applies `StartTimer` effects on a `FakeTickClock` and fires
them in order as the clock advances. Nothing sleeps.

## Preferred aspect ratio

[ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md)
sizes the player from a preferred aspect ratio that a renderer applies when the host leaves one dimension free. The
machine computes it and publishes it in the **size** section, which holds `active`, `mode`, `latched` and the
`aspect_ratio` as two integers. The section's JSON is `SizeSectionToJson`, and the C ABI frame publishes it as `LUX_UI_SECTION_SIZE` (see [Size section](ui-projection.md#size-section)).

The configuration comes from five settings: `ui.size.mode`, `ui.size.aspect_ratio`,
`ui.size.dynamic.min_aspect_ratio`, `ui.size.dynamic.max_aspect_ratio` and `ui.size.dynamic.follow_ads`, carried
in `UiConfig::size`. In `fixed` mode the preferred ratio is `ui.size.aspect_ratio` and the picture is never read.

In `dynamic` mode the state keeps a **latch** for the content item and another for the current ad.
The `PictureChanged` event carries the picture's display size, sample aspect ratio, rotation and a period number.
The driver sends it when the sampled geometry changes, or when an ad break is waiting for a picture, and marks
it `new_period` when the period number differs from the last one it sent.

- The latch is empty until the first usable picture. Before then the preferred ratio is `ui.size.aspect_ratio`
  and `latched` is false.
- A picture in a rendition switch, which keeps the period number, never changes a latch that is set.
- A new period replaces the latch only when its ratio differs by more than 1%, so renditions of one item that
  differ by less are the same ratio and publish nothing.
- `LoadStarted` and `SourceCleared` clear both latches. `AdBreakEnded` clears the ad latch.
- `AdBreakStarted` is dispatched for each ad of a pod. It keeps the ad latch until the next picture, which
  replaces it, so the ratio does not return to the content's between two ads.
- A picture that arrives during an ad break updates the ad latch. The content latch is untouched, and the ad
  latch affects the preferred ratio only when `ui.size.dynamic.follow_ads` is set.
- A client-side ad plays in its own pipeline, which raises no player signal, so the desktop ad session calls
  `UiDriver::RefreshPicture` as the ad progresses. A provider that draws the ad itself, such as IMA on the web,
  reports no picture geometry, and the ratio stays the content's.
- The driver sends the picture again on the first time update after an ad break, so a content picture that was
  sampled during a preroll still sets the content latch.
- The bounds clamp the latch when the ViewModel is built, so a change of bound applies at once. A minimum wider
  than the maximum is ignored.
- `active` is false in full screen and picture-in-picture, which ignore sizing. The ratio is unchanged.

A new latch changes the section once, so its `version` is the renderer's cue for one transition of
`motion.duration.medium`, or an immediate change under reduced motion.

The player reports the picture through an internal accessor, described in [Picture
geometry](ui-projection.md#picture-geometry). It reports the display size with the sample aspect ratio already applied,
so the adapter sends a sample aspect ratio of 1:1, and no rotation, because no demuxer or URL player reports one yet. A
rotation that a platform applies before it reports the size is already in the size. The [web
element](web-player-element.md#preferred-aspect-ratio) applies the ratio; applying it in the desktop window is open
under #1741.

## ViewModel and snapshots

`ViewModel` has six core sections for renderers, each with a `version` that increases whenever the section changes: **controls**,
**menu**, **seek bar** (with the playhead), **focus** (target, restore target and the edges in each direction),
**announcements** and **modes** (the playback phase, the spinner, the error panel with its catalogue code, the
chrome, ad mode with its phase, input owner, skip owner and state, countdown and pod position, presentation, the PiP state (`suspended`, `held`, `restore`,
`captions_mirrored`), layout direction). It holds no display text.
Labels, value text and announcements are string keys with typed arguments. A seventh, **layout**, carries the theme's
regions, rows and items when the configuration names one; see [Theme layouts](#theme-layouts). An eighth,
**animations**, publishes the slot starts and loops of the theme; see [Animation slots](#animation-slots). A ninth, **size**,
carries the preferred aspect ratio; see [Preferred aspect ratio](#preferred-aspect-ratio).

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

## Ad markers

`AdMarkersChanged` replaces the seek bar's `ad_markers`, one per ad break on the UI timeline of
[ADR-0048](../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md): `start_us`, `duration_us`,
`occupies` (`point` or `range`, from `X-TIMELINE-OCCUPIES`), `style` (`highlight` or `primary`, from
`X-TIMELINE-STYLE`) and `played`. The machine sorts them by start, clamps negative starts to zero and gives a point a
zero duration. A new source clears them. The web component and the desktop renderer draw `highlight` markers on the
track, as a point or a range, in a muted colour once played, and draw nothing for `primary` breaks, which the HLS
specification shows as part of the content. Seeks during a break stay disabled by the ad mode, and the AdManager
applies `ads.seek.play_skipped_breaks` and the `X-RESTRICT` rules to the seeks that reach it.

## Play and pause during ads

During a break the play/pause button shows Play when the provider reports a paused ad. In every other ad phase it
shows Pause. Activating the button or using an enabled media shortcut requests the corresponding action from the
provider. The provider's event updates the label and icon. The content keeps its paused flag, playhead and pending
play requests, including during a pre-roll or after the content has ended.
[ADR-0073](../adr/0073-route-ad-band-playback-to-the-provider.md)

## Learn more

`ad_learn_more` is the built-in control that opens the advertiser's page during an ad break
([ADR-0065](../adr/0065-draw-learn-more-in-the-ad-band-and-keep-the-click-through-url-with-the-provider.md)). It sits
in the leading slot after the live badge and is visible only while the break's input owner is the UI and
`AdBreakStarted{click_through}` said the current ad has a click-through. Activating it, or dispatching
`OpenAdClickThrough` while it is enabled, emits `AdClickThroughRequested`. The effect carries no URL: the machine
never sees one. `umbra::ads_ui::AdUiBridge` turns the effect into `ProviderLifecycle::ClickAd()`, and opens the page
the provider's click event names once that URL has passed the click-through check.

`AdBreakStarted` is sent again for each ad of a pod, so the control follows the ad that is playing. It has no
keyboard shortcut: Tab and Enter, or focus navigation on a remote, reach it under every value of
`ads.ui.keyboard_shortcuts_during_ads`, and Escape never activates it. The desktop renderer draws it as an icon with
its label, like the live badge, and the web component gives it the part `ad-learn-more-button`.

## Input

Renderers normalise physical input into intents. The keyboard map is data in `keyboard_map.h`
(`kKeyboardMap`, `KeyToIntent`) and shared by every renderer.

| Key | Intent | Effect |
|-----|--------|--------|
| `Space`, `k`, `MediaPlayPause` | `TogglePlay` | Requests play or pause from the ad provider during a break or from the player during content |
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

Touch toggles the chrome with `ToggleControls`. The integrator setting `ui.double_tap_seek.devices` selects
which devices recognise two presses on the same half of the video surface as `SeekSteps`. The left half
seeks back one step and the right half seeks forward one step. The default `touch` covers touchscreen
laptops as well as phones and tablets. An empty list disables seeking. Menus, controls and ad playback
keep ownership of their input. When double-click seeking is enabled for a mouse, a standalone click
on the video surface toggles the controls.

With `lux-cli`, pass a comma-separated list such as `--set ui.double_tap_seek.devices=touch,desktop`.
`--list-settings` displays list defaults as JSON arrays.

- The web uses pointer capabilities and the existing spatial navigation mode. With a coarse primary pointer,
  a screen shorter than 600 CSS pixels on its shortest edge is classified as a phone and a larger one as a
  tablet. The TV layout selects `tv`. A touchscreen laptop with a fine primary pointer is a desktop, and
  its touch events also match `touch`.
- The SDL desktop renderer recognises touch through SDL's touch-generated mouse events. SDL releases that
  mouse button both when a finger lifts and when the system cancels the touch, so the renderer acts on the
  release only once `SDL_EVENT_FINGER_UP` follows. A cancelled touch activates nothing, seeks nothing and
  cancels a scrub. An integrator can opt in to mouse double-clicks with `desktop`.
- iPhone and iPad use the native phone and tablet idioms. The existing `ui.double_tap_seek.enabled` setting
  can disable their gesture. The Siri Remote has no tap location on the video surface.

Pointer activity is `PointerActivity`, and `PointerEntered` and `PointerLeft` pin the chrome while the pointer
is over the controls.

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

### Theme layouts

`UiConfig::theme_layout` holds the layout a theme selected for the active class (ADR-0069, "Layout"). It is null when no
theme is active, and every rule above applies unchanged. When it is set, `umbra::ui` consumes it:

- The **layout section** lists the layout's regions in the order `top`, `centre`, `bottom`, `edge`. Each row holds its
  items, and a `slot` item carries the ordered control names the slot resolves to. The `progress` item carries
  `seek_bar`. `time_primary`, `time_secondary`, `title` and `spacer` carry no controls. The section also lists the ad
  band, `ad_learn_more` and `skip_ad`, which every layout leaves to the player.
- A slot holds the controls it lists that exist and are not hidden. The `rest` slot also receives every custom control
  and every placeable built-in that no slot of the layout lists, in the order of `ui.controls.order`. A control that
  two slots list is placed where the layout reaches it first.
- The controls section follows the layout order: row by row and item by item, then the ad band. Tab and Shift+Tab
  therefore walk the layout.
- Left and right move along a row, and swap in a right-to-left control bar. Up and down move to the nearest focusable
  item at the same position in the row above or below, so a renderer never reports geometry for focus. Rows without a
  focusable item are skipped, and the ad band is the last row. A volume slider consumes up and down, so it has no
  vertical edges and no vertical edge lands on it while another item of the row can take it.
- The seek bar consumes left and right, so it forms a focus row of its own, directly above the other controls of its
  layout row. In an inline layout, left and right therefore pass from the controls before the progress item to the
  controls after it, and up reaches the seek bar. Tab keeps the left-to-right order of the layout.
- A volume slider that would be alone in its row joins the end of the nearest row above that is not the seek bar, or
  the start of the nearest one below, so that left or right can leave it. When the seek bar is the only other row,
  left and right on the volume slider move to the seek bar.
- A control the layout does not place has no edges. The seek bar is placed only by a `progress` item, so a layout that
  omits it leaves the seek bar out of the graph and the controls order places it last.

`LayoutSelector` in `umbra/theme/layout.h` chooses the layout. An empty `ui.layout.<class>` selects the manifest's
`layoutDefaults` entry for the class, whatever the key order of `layouts`. A named layout must exist and serve the class.
A failed selection returns a diagnostic with the rule `theme.layout.select` and keeps the previous layout. The C ABI
selects the layout when a theme attaches and again when a `ui.layout.<class>` setting changes, and publishes the result
as the [`layout` section](ui-projection.md#layout). The theme's own settings layer is not applied yet.

### Progress track, time display and idle state

The theme layer sets the parameters of the progress track and the time display, and `umbra::ui` implements the
behaviour once (ADR-0069, "Themes are a settings layer"). The **progress section** of the ViewModel carries the result
and is not yet one of the sections the C ABI projects.

- `ui.progress.rest`, `ui.progress.knob`, `ui.progress.segments` and `ui.progress.preview` pass through as parameters
  for the renderer. `visible` says whether the track is drawn at all and `awake` says whether it takes its awake look
  instead of the `rest` look.
- `ui.progress.wake` decides what wakes the track. `always` keeps it awake whenever it is visible. `hover` wakes it
  while the pointer is over it, and `proximity` while the pointer is within `ui.progress.proximity_px` logical pixels.
  The renderer reports the distance from the pointer to the track with `PointerTrackDistance`, and `PointerLeft`
  forgets it. A distance of zero or less means the pointer is over the track. A scrub, or focus on the seek bar, also
  wakes the track.
- On the mobile and television layouts no pointer hovers, so a track that wakes on `hover` or `proximity` is awake
  whenever the controls are visible.
- `ui.controls.idle` decides what is left when the controls hide. `hidden` hides the track with them. `progress` keeps
  the track visible, in its resting look unless something wakes it. The track is never visible in an ad break or in
  picture-in-picture, because the seek bar is not.
- `ui.time.mode` is the time display's mode until the viewer clicks it. `CycleTimeMode` then moves to the entry of
  `ui.time.toggle` after the current mode, wraps from the last entry to the first, and starts at the first entry when
  the current mode is not in the list. An empty list makes the intent a no-op. The viewer's choice lasts until
  `ui.time.mode` changes. Names in `ui.time.toggle` that are not time modes are ignored when the settings are read.

### Animation slots

`UiConfig::animated_slots` is a bit set of the slots the active theme assigns an animation to (ADR-0069, "Animation").
The bit for a slot is `AnimationSlotBit(slot)`. It is empty by default, so a theme with no animations publishes no slot
starts and no loops. The theme layer fills it from the resolved theme; the player never names a preset. The C ABI fills
it, and `reduced_animation_slots`, from the `slots` and `reduced_slots` of the attached theme.

When a reduction changes what a slot reflects, the machine appends an `AnimationStart` to `UiState::animations`. A start
holds a sequence number, the slot, the direction, whether horizontal offsets are mirrored, the UI clock time, the control
the slot targets and the outgoing and incoming icon tokens. The renderer plays the animation on its own clock. An
in-between frame is never a snapshot.

| Slot | Starts when | Direction |
|------|-------------|-----------|
| `controls.show`, `controls.hide` | The chrome becomes visible or hidden. | Forwards. |
| `playPause` | The icon of the play control changes. | Forwards when it becomes `pause`, backwards when it becomes `play`. |
| `volume` | The icon of the mute control changes. | Forwards, with `from` and `to`. |
| `captionsToggle` | The driver reports captions switched by the user (`CaptionsChanged` with `animate`). | Forwards for on, backwards for off. |
| `fullscreenToggle` | The presentation enters or leaves full screen. | Forwards entering, backwards leaving. |
| `seek` | A step seek (`SeekSteps`) the machine accepts. | Forwards, mirrored for a backward seek. |
| `scrub` | Scrubbing starts or ends. | Forwards starting, backwards ending. |
| `error` | The playback region enters `Error`. | Forwards. |

`loading` and `buffering` are loops. The section lists them in `loops` while the spinner shows.

Starts wait in a queue of at most 32, newest kept, until the renderer has read them. Reading a snapshot marks its
starts as delivered, and the next snapshot omits them, so each start is published once. The section's `version`
increases only when a start arrives or a loop begins or ends.

Nothing starts while the controls are hidden or the player is not visible, whether it is backgrounded
(`AnimationEnvironmentChanged` with `visible` false) or in picture-in-picture, except `loading`, `buffering` and
`error`; `controls.show` and `controls.hide` are the transition itself and start whenever the player is visible.

Reduced motion follows `ui.motion.reduce`. With `always` or `never` the setting decides; with `platform` the machine
uses the system preference the renderer last reported with `SystemMotionChanged`. `UiConfig::reduced_animation_slots`
is the bit set of the slots whose theme animation has a `reduced` variant. While motion is reduced, a start or loop
for one of those slots carries `reduced`, which asks the renderer to play the variant. Any other start carries
`at_end`, and any other loop `static_icon`. A change applies to the next slot start; a loop that is already running
changes at once. The announcements and the spinner state are the same with and without reduced motion. Loading and
buffering have no spoken phrase of their own. The desktop accessibility tree records the busy state on its root
element and the web spinner exposes it through `aria-busy`.

The desktop window reports the macOS preference while the setting is `platform`. A renderer on the C ABI reports the
preference of its platform in the `motion` member of `lux_ui_report_contexts`.

The section's `give_way` flag is set under low memory, power saving or thermal pressure
(`AnimationEnvironmentChanged`), and for two seconds after each `FrameLate`. While it is set, every start carries
`at_end`, which asks the renderer to jump to the end state, and every loop carries `static_icon`, which asks for the
static icon.

The C ABI publishes the starts and loops as the [`animation` section](ui-projection.md#animation).

### Right-to-left controls

In an Arabic or Hebrew interface, the play button starts on the right and elapsed time fills the seek bar from
right to left. Setting `ui.controls.rtl_layout` to `menus-only` keeps the control bar and timeline left to right.
Menus follow the locale in both modes. In a right-to-left menu, Left enters a submenu and Right leaves it.
Both settings give the same layout in a left-to-right locale.

The modes section exposes the locale direction as `rtl` and the effective bar direction as `control_bar_rtl`.
Renderers lay out the leading and trailing slots from the bar's start edge. Logical control order, Tab order and
media times stay stable. Pointer coordinates measured from the left edge map to `1 − x / width` on a mirrored
timeline. Renderers apply the same mapping to the thumb, buffered ranges and ad markers. The machine publishes
physical focus edges and interprets horizontal navigation, so a remote's Left key moves focus left and seeks
forward on a mirrored timeline. The J and L shortcuts and accessibility increment actions keep their meanings.
Changing the setting preserves the current focus target and playhead.

Transport glyphs keep their conventional shapes when their buttons move across the bar. See
[Microsoft’s mirroring guidance](https://learn.microsoft.com/en-us/globalization/fonts-layout/mirroring) and
[UIKit playback semantics](https://developer.apple.com/documentation/uikit/uisemanticcontentattribute/playback).

| Glyph | Direction on the bar |
|-------|----------------------|
| Play, pause | Keep the conventional right-pointing play triangle and vertical pause bars. |
| Seek forward (fast-forward), seek back (rewind), skip ad | Keep the double triangles pointing right for fast-forward and left for rewind. The skip triangle points right towards its end bar. |
| Seek slider | Keep the track and thumb shape. The fill starts at the timeline's start edge. |
| Volume on, low, off | Keep the speaker and sound waves in their original orientation. |
| Enter and exit fullscreen, picture-in-picture, captions | Keep the screen and caption symbols in their original orientation. |
| Settings, error, dot, spinner, open external | Keep the original symbol. |

## Accessibility

Controls carry an APG role (`button` or `slider`), a label key, value text and states.

- Seek and volume are sliders with a minimum, maximum and current value, plus value text
  (`value.time_of_total{elapsed_s, total_s}`, `value.live{behind_s}`, `value.percent{percent}`, `value.muted`).
- The live badge is a button. Its label states the state in words: `control.live` ("LIVE") at the live edge and
  `control.go_live` ("Go to live") behind it, so the state never relies on colour alone. See
  [Live badge](#live-badge).
- Settings is a menu button with `expanded`. Play and pause is one button whose label changes
  (`control.play`, `control.pause`). Mute, Picture in Picture and fullscreen are toggle buttons with a fixed label and
  a `pressed` state, so a control never changes both its label and its pressed state.
- Announcements cover discrete events only: `announce.play`, `announce.pause`, `announce.seeked{position_s}`,
  `announce.error{code}` (assertive), `announce.ad_started` and, for live media, `announce.live_edge` and
  `announce.behind_live_edge`.

## Live badge

A live presentation (`DurationChanged{live}`) shows the built-in `live` control (`ControlId::kLive`, id 8) in the
leading slot, after the volume slider. It is hidden for on-demand media, in an ad break and after the source is
cleared. The machine keeps one extra fact, `Media::at_live_edge`, which the driver feeds from `LiveEdgeChanged` and
the renderers read as `seek_bar.at_live_edge`.

| State | Label key | Visible text |
|-------|-----------|--------------|
| At the live edge | `control.live` | `LIVE` |
| Behind the live edge | `control.go_live` | `Go to live` |

- Activating the control, through a pointer, `Enter` on the focused control or `Activate{id}`, sends the `SeekToLive`
  intent. The machine emits `PlayerSeekToLive`, which the driver applies as `UiPlayer::SeekToLive()`, which calls
  `Player::SeekToLive()`. The control is a plain button, so Tab traversal and TV focus reach it, and an on-demand
  presentation drops the intent because the control is not enabled.
- The driver reads `Player::is_at_live_edge()` into `PlayerSample::at_live_edge` and re-samples on the player's
  `liveedgechange` event (`PlayerSignal::kLiveEdgeChange`), so the label follows the event.
- The scrubber spans the seekable window the player reports. With `live.dvr.enabled` off the pipeline reports a window
  that starts at the live position minus the allowance, so the scrubber offers no position behind it, and an empty
  window disables the seek bar.
- Next to the badge the time display shows the distance behind the edge as `time.behind_live{clock}` (`-0:42`) while
  behind, and nothing at the edge, where the badge says it. The desktop layout reserves the width of the widest
  distance so the control bar does not move as the distance changes.
- The announcements `announce.live_edge` and `announce.behind_live_edge` are queued when the state changes during
  playback, not while the source is loading.
- The desktop renderer draws the dot with the accent colour at the edge and the secondary text colour behind it; the
  web element sets `data-live-edge` on the button for the same purpose. Both draw the label text, so the colour is a
  second cue and not the only one.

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

The controls section, the focus section, `ui.controls.hidden` and `ui.controls.order` all refer to a control by its
name, so a name belongs to one control. The machine ignores a `RegisterControl` whose name is empty, is already
registered or is the name of a built-in control (`IsBuiltInControlName`), hidden or not. It also ignores one made
after `kMaxCustomControls` (64) controls are registered, which keeps custom identifiers in the range 64 to 127 and
the cost of deriving the controls bounded. Controls are never removed, so an identifier stays valid for the life of
the machine.

`UiConfig` holds the settings. `umbra::player_ui::UiConfigFromSettings` fills it from the schema keys when a UI is
created through the driver ([UI projection](ui-projection.md)); a change to a key reaches a running machine through
`UiMachine::SetConfig` ([live configuration](ui-projection.md#live-configuration)). A machine constructed directly uses the defaults:

| Field | Key | Default |
|-------|-------------|---------|
| `auto_hide_ms` | `ui.controls.auto_hide_ms` | 3000 |
| `seek_step_ms` | `ui.controls.seek_step_ms`, or `ui.tv.seek_step_ms` in the TV layout | 5000, or 10000 on TV |
| `volume_step` | `ui.controls.volume_step` | 0.05 |
| `spinner_delay_ms` | `ui.spinner.delay_ms` | 500 |
| `hidden_controls` | `ui.controls.hidden` | none |
| `control_order` | `ui.controls.order` | built-in order |
| `mirror_control_bar` | `ui.controls.rtl_layout` | `mirror` |
| `pip_auto_enter` | `ui.pip.auto_enter` | off |
| `pip_mirror_captions` | `ui.pip.mirror_captions` | on |
| `ads_keyboard_shortcuts` | `ads.ui.keyboard_shortcuts_during_ads` | `media_keys_only` |

In the TV layout `ui.tv.seek_step_ms` sets the step. A `ui.controls.seek_step_ms` set by the integrator or the user
applies there too, unless `ui.tv.seek_step_ms` is also set. An Android build reports the platform `android` on a
television as well as on a phone, so it ignores writes to `ui.tv.seek_step_ms`, which the schema limits to `google_tv`
and `tvos`. Use `ui.controls.seek_step_ms` there.

## Tests

`test/umbra/ui/` holds three suites for the machine and a benchmark. The suites for the driver, the menu and the
serialiser are listed in [UI projection](ui-projection.md#tests).

- **Behaviour tests** cover auto-hide, the spinner delay, the error panel, scrubbing and the seek preview, the
  playhead, frame coalescing, section versions, announcements, menus, ad mode, focus, custom controls, the keyboard
  map and presentation. `animation_test.cc` covers each animation slot's trigger and direction, the give-way
  conditions, hidden controls and a theme with no animations.
- **Golden tests** replay a scripted scenario of intents, engine events and clock advances for each of 40 states and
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
- The caption menu and its `c` shortcut (#140), the full ad region (#164), the settings panel (#160) and the
  fullscreen details of the presentation region (D-24). PiP is covered above.
- The seek bar's UI timeline, ad and cue markers (D-26).
- String catalogue, the sidecar field labels and the shared icon set.
- Playhead samples stamped with the monotonic time at which they were taken (#96, D-02).
