# 0051 — Drive the headless UI from one shared driver and project it to renderers as versioned sections over the C ABI

- **Status:** Accepted
- **Date:** 2026-12-07
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #155

## Context

[ADR-0007](0007-ui-architecture.md) and [ADR-0028](0028-headless-ui-state-machine.md) put the player's UI behaviour
in one headless machine, `umbra::ui`, and make every renderer a thin projection of it. ADR-0028 left two parts to
other decisions: "a thin driver applies" the machine's effects to the player and the embedder's runner, and "D-18
projects the ViewModel into the TypeScript, Kotlin and Swift bindings".
[ADR-0038](0038-sdk-bindings-through-a-public-c-abi.md) (D-18) defined the C ABI for the player and said nothing about the UI. Neither part was built, and the gap now
blocks work in three places.

1. **The driver is private to the desktop window.** `DesktopWindow` subscribes to player events, turns them into
   engine events, applies effects and builds the audio and quality menu. It omits `seeking`, `seeked`, `error`,
   `ratechange` and a rejected `play()`, so the desktop UI never shows an error panel and its seek bar can stay at a
   requested time. No other renderer can reuse it.
2. **The web renderer does not run the machine.** `<lux-player>` (#154) holds its own auto-hide timers, shortcut
   table, menu state, spatial navigation and announcements in 1,361 lines of JavaScript, and "projects player state
   directly" because the machine is reachable only from C++. It has no quality or audio menu, no ad mode and no
   presentation region, and it cannot pass the machine's golden scenarios.
3. **Fullscreen and picture-in-picture on the web (#155) cannot start.**
   [ADR-0040](0040-fullscreen-and-picture-in-picture.md) defines both as a region of the machine: the machine requests a mode, the platform confirms it, a request made
   during an ad break is held, and leaving picture-in-picture restores the previous mode. All of that is implemented
   and tested in the reducer, and none of it is reachable from the browser. Building it again in JavaScript would
   fork the behaviour ADR-0028 exists to keep single.

The Compose (#192) and SwiftUI (#210) renderers will meet the same wall in M6 and M7.

Settled elsewhere and not reopened here:

- **The machine** ([ADR-0028](0028-headless-ui-state-machine.md)): regions, reducers, effects as values, timers as
  events, snapshots with a version counter per section, at most one frame request per display frame, an extrapolated
  playhead, and a ViewModel that never contains display text.
- **The boundary** ([ADR-0038](0038-sdk-bindings-through-a-public-c-abi.md)): `lux_` names, `struct_size`,
  generation-checked handles, one owner thread, a payload-free notify hook and pull calls.
- **Presentation** ([ADR-0040](0040-fullscreen-and-picture-in-picture.md) and its
  [erratum](../architecture/adr-0040-erratum.md)): the machine requests, the platform performs and confirms.

## Decision drivers

- A player people can see working: the web demo needs the quality, audio and fullscreen controls that desktop
  already has, without a second implementation of their behaviour.
- One behaviour, one set of tests. A rule proved by a golden scenario in C++ must hold in every renderer.
- A boundary that three bindings can keep in step while the ViewModel still grows.
- Browser rules: `requestFullscreen()` and `requestPictureInPicture()` only work inside the user's gesture.
- Smooth input at high refresh rates: a pointer move during a scrub must not allocate or parse.
- State machines that can be tested without a real player, a browser or sleeps.

## Considered options

### Where the code between the player and the machine lives

1. **A — In each renderer**, as today.
2. **B — In one shared driver in Umbra**, written against a narrow interface to the player.
3. **C — Inside `Player`**, which would own a machine.

### How a snapshot crosses the ABI

1. **A — One getter per field**, as the text track functions do.
2. **B — One fixed struct per section** with `struct_size`, plus string getters.
3. **C — One serialised document per section**, read only when its version changed.
4. **D — A compact binary encoding** with a generated decoder per language.

### How input crosses the ABI

1. **A — A serialised document per intent.**
2. **B — One fixed struct**: a kind and two scalar operands.
3. **C — One function per intent.**

### Who applies effects

1. **A — The renderer applies every effect** through its SDK.
2. **B — The driver applies player effects and timers; the host polls only the effects that need the platform.**

### How a renderer learns that a frame is due

1. **A — A second callback** in the UI configuration.
2. **B — The player's existing notify hook.**

## Decision

Chosen options: **B, C, B, B and B.** The full model, with every state, invariant, table and schema, is in
[UI projection](../architecture/ui-projection.md). The rules that other documents depend on are these.

### One driver, behind a player interface

- `umbra::ui::UiDriver` owns a `UiMachine` and is the only code that dispatches into it. It is created over a
  `umbra::ui::UiPlayer`, an abstract interface with the eleven operations the UI needs: play, pause, seek, volume,
  mute, the three track selections, a sample of the player's state, the track catalogue and one observer.
- `UiPlayer` reports **signals**, not engine events. A signal says that something changed (`kTimeUpdate`,
  `kDurationChange`, `kError`); the driver reads the sample and builds the engine event. The translation therefore
  lives in the driver, where a fake player tests it, and an adapter stays a list of forwards.
- `umbra::player_ui::PlayerUiAdapter` adapts `umbra::player::Player`. `umbra::ui` keeps its rule of depending on
  `umbra::base` and `penumbra::interface` only; the dependency on the player is in the new `umbra::player_ui`.
- **Run to completion.** An input that arrives while another is being reduced is queued and reduced after the
  current step and its effects. A player that raises `playing` inside `Play()` cannot re-enter the reducer.
- **Attach at any time.** Constructing a driver over a player that is already loaded, playing, ended or failed
  produces the state that the player's event history would have produced.
- **Timers** are delayed tasks on the embedder's runner, read against the machine's clock. A timer posted before the
  driver is destroyed does nothing when it fires.
- **The menu** for audio and quality is built in the driver from the track catalogue, with the item identifiers the
  desktop menu already uses. The driver applies a choice it recognises and passes any other choice to the host.

### Effects split by who can perform them

| Effect | Applied by |
| --- | --- |
| `PlayerPlay`, `PlayerPause`, `PlayerSeek`, `PlayerSetVolume`, `PlayerSetMuted` | The driver, on the player, before `Dispatch` returns |
| `StartTimer` | The driver, on the embedder's runner |
| `MenuChoice` for an audio or quality item | The driver, on the player |
| `RequestPresentation`, `BackToApp`, `CustomAction`, `SkipAdRequested`, `SetCaptionMirroring`, any other `MenuChoice` | The host, which polls them |

- Host effects are queued in order with the machine's sequence numbers and are **available when the dispatch that
  produced them returns**. A binding drains them inside the same event handler, so `requestFullscreen()` runs inside
  the user's gesture.
- The queue holds 64 effects. Beyond that the oldest is dropped and counted. Every host effect is a request the
  platform confirms or the user repeats, so a dropped one cannot leave the machine in a wrong state.
- The machine changes its presentation region only on `lux_ui_notify_presentation`. A refused request needs no
  message: nothing changed.

### The C ABI

- `lux_ui_create(player, config, &ui)` attaches a UI to a player. A player has at most one UI. The UI belongs to
  the player's owner thread, and `lux_player_destroy` releases it; a handle used afterwards returns
  `LUX_STATUS_INVALID_HANDLE`.
- **Input** is `lux_ui_dispatch` with a `lux_ui_intent`: a kind, one `int32_t` argument and one `double` value. It
  covers all 41 intents. `lux_ui_dispatch_key` takes a key name from the shared keyboard map and reports whether the
  map handled it. `lux_ui_notify_presentation` reports the mode the platform is in.
- **Output** is pulled. `lux_ui_take_frame` takes the latest snapshot, pins it and returns the six section versions
  with a bit mask of the sections that changed since the previous take. `lux_ui_read_section` returns one section of
  the pinned snapshot as UTF-8 JSON, with the size-then-fill protocol the ABI already uses. Sections read after one
  take belong to one snapshot, whatever is dispatched in between.
- **Effects** are pulled with `lux_ui_poll_effect`, one `lux_ui_effect` at a time, with a text payload for a custom
  action or a menu item.
- **Frame requests** use the player's notify hook. It already means "drain on your own thread", and a second hook
  would need a second function-table entry in every binding. A binding that has a UI takes a frame at the start of
  its next display frame after a notify; a take that reports no changed section costs one call.
- `lux_ui_take_frame` and every other call on a UI handle first pump the player's tasks and dispatch its events, so
  a host that only renders still sees the UI advance.
- The three input calls (`lux_ui_dispatch`, `lux_ui_dispatch_key` and `lux_ui_notify_presentation`) pump again
  after the input is reduced, as `lux_player_play` does. Work that a player command posts with no delay therefore
  runs before the call returns, which is inside the user's gesture when the call was made from an event handler.
- Where `umbra::ui` is not built, the functions exist and return `LUX_STATUS_UNSUPPORTED`, so the header and the
  exported symbols are the same in every build. The functions are additions, so `LUX_C_API_VERSION` stays 1.
- The constants are generated from `tools/settings/abi/schema.toml` with the other ABI enumerations, so the
  TypeScript, Kotlin and Swift outputs carry them.

### JSON sections

- A section document is exactly what the machine's golden files already hold. The serialiser moves from the test
  tree into `umbra::ui`, and the golden test now calls the production serialiser, so the 35 recorded scenarios are
  fixtures for every renderer: load the six sections of a golden file, render, and compare.
- Enumerations are lower-case names, not numbers. Controls carry a numeric `control_id` for intents and a `name`
  for everything else.
- Strings from a stream, such as a track label, are escaped, and bytes that are not UTF-8 become U+FFFD. Numbers
  that are not finite become `null`.
- The section list and the fields are versioned with the lockstep release, as ADR-0028 decided for the ViewModel. A
  new field is an addition; a renderer ignores fields it does not know.

## Consequences

**Positive**
- The web renderer gains the quality and audio menus, the presentation region, ad mode, the shared keyboard map,
  focus and announcements by rendering sections, and #155 becomes platform calls behind two effects.
- One driver replaces the desktop window's private one and adds the events it missed.
- The ABI surface for the UI is nine functions and four structs, and it does not grow when the ViewModel does.
- The golden scenarios test the bytes a renderer receives.
- The Compose and SwiftUI renderers need a JSON decoder and nine calls.

**Negative / costs**
- A changed section is serialised and parsed. Sections change on input and on state changes, not per frame; the
  playhead is extrapolated by the renderer from three numbers. The cost during a scrub is one seek bar document of
  about 300 bytes per frame.
- JSON is typed only by its documentation, the generated TypeScript declarations that #926 adds, and the golden
  files. A field renamed in C++ breaks renderers at run time, and the golden diff is the review signal.
- The web build must compile `umbra::ui` and `umbra::player_ui`, which adds to the WASM size budget of
  [web build](../architecture/web-build.md).
- `<lux-player>` is largely rewritten.
- A `play()` that the driver calls runs inside the dispatch, and the second pump runs the tasks it posts. An MSE
  port reaches `HTMLMediaElement.play()` inside the user's gesture only when every step from `Player::Play` to the
  element is a task with no delay. A step that waits (a timer, a network answer) falls back on the browser's
  transient activation window. Keeping that chain free of delays belongs to the web port (#147).

**Follow-ups**
- #926 builds the web binding (`LuxUi`), turns `LUX_BUILD_UI` on for the WASM presets and replays the golden
  sections in Node.
- #927 makes `<lux-player>` a projection of the sections and removes its own state.
- #155 implements the presentation and caption-mirroring effects in the browser.
- #928 moves the desktop window onto the driver and deletes its private one and the desktop copy of the menu.
- #929 adds captions and speed to the shared menu.
- #930 applies live `ui.*` setting changes to a running machine.
- #931 projects custom controls (`RegisterControl`, `UpdateControl`) through the ABI.
- #932 projects laid-out caption cues to the web renderer with the same section pattern.
- #164 (M5) feeds ad events from the `AdManager` into the driver inside Umbra; the ABI does not change.

## Pros and cons of the options

### Driver A — In each renderer
- Good, because nothing new is built.
- Bad, because the translation table and the effect rules exist once per platform and already differ.

### Driver B — One shared driver behind a player interface
- Good, because a fake player tests every translation, ordering and timer rule without media.
- Good, because desktop, the C ABI and tests use the same code.
- Bad, because the interface is one more type to keep beside `Player`.

### Driver C — Inside `Player`
- Good, because there is no adapter.
- Bad, because a headless player would carry a UI, `umbra::player` would depend on `umbra::ui`, and ADR-0023's
  element-shaped API would gain members no media element has.

### Snapshot A — One getter per field
- Good, because it matches the text track functions.
- Bad, because the ViewModel has about 60 fields and nested lists, each binding would wrap every one, and every new
  field changes the ABI baseline.

### Snapshot B — One struct per section
- Good, because it is typed and follows `struct_size`.
- Bad, because controls, menu items, announcements and value text carry strings, optional values and typed
  arguments, so each needs count, element and string calls: about 20 functions and a loop of calls per change.

### Snapshot C — One document per section
- Good, because the ABI does not change when a field is added, and the schema is already recorded in 35 golden
  files.
- Good, because every target language parses JSON in its platform library, and in a browser `JSON.parse` builds
  the object tree faster than a series of calls across the WASM boundary.
- Bad, because the schema is not checked by a compiler.

### Snapshot D — Compact binary
- Good, because it is the smallest and fastest to decode.
- Bad, because three decoders and a generator must be written and kept in step for a document that changes a few
  times a second at most.

### Input A — A document per intent
- Bad, because a scrub would format and parse a document per pointer move.

### Input B — One fixed struct
- Good, because every intent carries at most one integer or one number, and a dispatch allocates nothing.
- Bad, because the meaning of the argument depends on the kind, which a table documents.

### Input C — One function per intent
- Bad, because it is 41 exports and 41 wrappers per binding for the same information.

### Effects A — The renderer applies everything
- Bad, because every renderer repeats the player calls, the timer handling and the menu parsing, and a `play()`
  would cross the ABI twice.

### Effects B — The driver applies what it can
- Good, because the host handles six kinds of effect, all of them requests to the platform or the application.
- Bad, because an application cannot veto a player effect. It can still pause or seek through the player API.

### Frame A — A second callback
- Good, because a notify would say what it is for.
- Bad, because ADR-0038 keeps one payload-free hook so that no payload callback runs on an arbitrary thread, and a
  second table entry is needed per binding.

### Frame B — The notify hook
- Good, because bindings already coalesce notifies into one drain.
- Bad, because a notify for a player event also schedules a frame, which then finds nothing changed.

## References

- [ADR-0028](0028-headless-ui-state-machine.md) · [ADR-0038](0038-sdk-bindings-through-a-public-c-abi.md) ·
  [ADR-0040](0040-fullscreen-and-picture-in-picture.md)
- [UI projection](../architecture/ui-projection.md) · [headless UI state machine](../architecture/ui.md) ·
  [the `<lux-player>` element](../architecture/web-player-element.md)
- [HTML: transient activation](https://html.spec.whatwg.org/multipage/interaction.html#transient-activation)
- [WHATWG Fullscreen API](https://fullscreen.spec.whatwg.org/) ·
  [W3C Picture-in-Picture](https://w3c.github.io/picture-in-picture/)
