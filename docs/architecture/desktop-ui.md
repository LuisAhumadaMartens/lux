# Desktop UI renderer

[ADR-0030](../adr/0030-desktop-graphics-audio-and-ui-renderer.md) gives the desktop port its own UI renderer. This page
describes what #98 builds: a renderer that draws the [headless UI machine](ui.md)'s ViewModel as an overlay on the
video plane, on the same SDL_GPU device as video ([desktop video output](desktop-video.md)). Code comments are not used
in Lux, so these rules live here.

The code is in `antumbra/desktop_ui/` (target `lux::desktop_ui`, namespace `lux::desktop_ui`). It links
`umbra::ui`, `umbra::player_ui`, the design tokens and the desktop port, so Umbra stays free of platform headers. It is built when
`LUX_PORT` is `desktop` and `LUX_BUILD_UI` is on.

## Frame flow

```text
 SDL event ─► InputTranslator ─► UiDriver::Dispatch ─► player effects ─► PlayerUiAdapter ─► Player
                                        │ ├─ timers ─► player control runner ─► TimerFired
                                        │ └─ host effects ─► DesktopWindow (fullscreen)
                                        │
                                        ▼ TakeSnapshot() at frame start
 ViewModel ─► ComputeLayout ─► Compose ─► DrawList ─► UiOverlayBuilder ─► OverlayFrame ─► presenter overlay pass
   tokens ──────────┘             ▲
   playhead, hover, fade, time ───┘
```

- `DesktopUi::Frame(now_us)` takes the latest snapshot from the driver, computes the layout in logical pixels,
  composes the draw list and hands it to the overlay builder. It returns whether anything still animates, so a frame loop
  can sleep when the video is paused and nothing moves.
- `Compose` is a pure function of the ViewModel, the layout, the tokens, the frame time, the pointer's hover and
  press state and the chrome's fade value. It reads no clock and no GPU state, so its output is deterministic.
- The playhead is extrapolated per frame with `position + rate × (t − anchor)`, clamped to the seekable window,
  as ADR-0028 specifies. The seek bar therefore moves smoothly at 120 and 144 Hz without a snapshot per refresh.
- `UiOverlayBuilder` implements `penumbra::desktop::OverlaySource`. It turns the draw list into an `OverlayFrame`
  (vertices, batches and atlas updates) and includes no GPU header, so any presenter can draw it. `DesktopUi` passes
  it to `Presenter::SetOverlaySource`; the presenter calls `BuildOverlay` once per `Present` after it has acquired
  the target, validates the frame with `ValidateOverlayFrame` and draws the batches inside the same render pass after
  the video. The presenter owns the `ui` shaders, the pipeline, the vertex buffer and the two atlas textures, as
  [desktop presenters](desktop-presenters.md#the-overlay) describes. A frame that fails validation fails that
  `Present` and draws no overlay. A repository check (`tools/ui/check_literals.py`) rejects any `SDL_gpu` include or
  `SDL_GPU` type under `antumbra/desktop_ui/`. Caption commands precede the controls in the UI draw list. The
  developer overlay belongs after the UI.

## Draw list

The draw list is backend-neutral. Its primitives are rounded rectangles with an optional border, SDF icons, glyphs
and push and pop of a clip rectangle. Coordinates are logical pixels; the overlay builder multiplies by the window's pixel
density. `DrawList::Describe()` prints it as text, which the tests use for determinism.

Images are in ADR-0030's list of primitives but M1 draws none, so there is no image command yet.

## Text

- `TextShaper` loads the bundled font into HarfBuzz and shapes a string into glyph indices with advances in em units.
  It turns on `tnum`, so digits have equal widths and the clock does not jitter. A label is shaped as one run in the
  catalogue's direction, which is how the mirrored pseudo-locale works without a bidi library (ADR-0030).
- `FontFace` loads the same bytes into FreeType and rasterises one glyph at a pixel size, unhinted, so that glyph
  shapes and HarfBuzz advances agree.
- `GlyphAtlas` packs those bitmaps into a 1024 by 1024 `R8` atlas on the CPU with shelf packing and tracks the dirty
  rectangle. The overlay builder sends that rectangle to the presenter as an atlas update, or the whole atlas after the
  first frame and after a reset. A glyph is keyed by index and pixel size, where the pixel size is the
  logical size times the pixel density. When the atlas is full the builder resets it and rebuilds the frame once.
- Glyph origins are rounded to whole device pixels.

The font is Inter Regular 4.1 under the SIL Open Font License, embedded at build time by
`cmake/LuxEmbedBlob.cmake`. The token `typography.font_family.ui` is `system-ui`, which the desktop renderer maps to
the bundled font. All three weight tokens use the one regular file; a variable font is a follow-up.

## Icons

`IconSdfAtlas` loads the generated shared icon atlas into a 512 by 512 `R8` texture of 64 pixel cells. The fragment
shader anti-aliases the edge from the field's screen-space derivative. `IconFromToken` maps the ViewModel's
`icon_token` strings to atlas cells and falls back to a dot. The source paths, generated platform assets and
verification are described in [shared icons](shared-icons.md).

## Shaders

`penumbra/desktop/video/shaders/ui.vert.hlsl` and `ui.frag.hlsl` go through the same SDL_shadercross pipeline and drift
check as the video shaders ([Shaders](desktop-video.md#shaders)). One pipeline draws everything. Each vertex carries a
position, a texture coordinate, a colour, the shape (half size, radius, border width), a border colour, a local
position and a kind. The kind selects a rounded box (a signed-distance rectangle with a one pixel anti-aliased edge and
an inner border), a glyph (coverage from the glyph atlas) or an icon (coverage from the icon field). The output is
premultiplied alpha, and the blend is `ONE`, `ONE_MINUS_SRC_ALPHA`. Colours are the tokens' sRGB values, written
to the encoded `SDR` target like the video, with no conversion. Clip rectangles are scissor rectangles, so the draw
list is split into one draw call per clip change.

## Layout

`ComputeLayout` places the controls from the ViewModel and the tokens alone, in logical pixels:

- The control band sits at the bottom, with the seek bar in its top row and the controls below it. Every row is at
  least `target.minimum` high.
- During an ad break, the rectangle above the band is reserved for provider UI. The layout exposes that rectangle,
  pointer input there is not translated into player input, and its overlap check verifies that each visible control
  stays clear. The ad position and countdown occupy the otherwise unused top row of the band.
- Leading controls run left to right from `spacing.medium`; trailing controls are packed against the right edge. The
  control bar does not mirror in right-to-left, following ui.md.
- The volume slider is three targets wide. The clock reserves the width of its widest text. When the leading controls
  do not fit, the layout drops the volume slider first, then the clock.
- The error panel is centred in the area above the band. Its icon and text are aligned to the start edge, which is the
  right edge in the mirrored pseudo-locale. The title and message wrap at spaces so that every line, and therefore
  the trailing error code, stays inside the panel at narrow viewports. A single word wider than the panel breaks at a
  character boundary, and the panel grows taller to hold the wrapped lines.
- The spinner is eight dots on a circle at the centre of the window.

## States

| State | What is drawn |
|-------|---------------|
| Playing, paused, ended | The band, with buffered ranges, the played part and a thumb on hover, focus or scrub; play or pause, mute and fullscreen buttons, the volume slider and the clock |
| Buffering, loading | The spinner after `ui.spinner.delay_ms`, plus the controls |
| Error | The error panel with its icon, title and message from the catalogue, plus the controls |
| Controls hidden | Nothing, so the video is untouched |

The chrome fades with `motion.duration.medium` and `motion.easing.standard`, and the spinner turns once every
three `motion.duration.long`. In reduced motion mode those durations are zero, so the chrome appears and disappears
at once and the spinner stays still.

## Settings menu

The settings button appears when the UI machine has a menu tree with at least one entry, and it opens a panel above the
control band. `UiDriver` builds the tree from the player's tracks (`BuildPlayerMenu` in `umbra/ui/player_menu.h`, shared with every
renderer) and sends `SetMenu` whenever an audio or video track is added, removed or changed and when a source starts
loading:

- **Audio** lists `Player::audio_tracks()` and appears when there are at least two. The track label, or its language
  and then its id when the label is empty, is the text, and the enabled track is marked.
- **Quality** lists `Player::video_tracks()` and appears when there are at least two. It starts with **Auto**, then one
  choice per representation labelled by height (`720p`). Representations of equal height add their bitrate
  (`720p (2.5 Mbps)`). The driver remembers a manual choice, so **Auto** is marked until a representation is chosen and
  again after **Auto** is chosen.

Track names come from the stream and cannot be localised, so those rows use the `menu.literal` message with the name
as its `text` argument. The `menu.audio`, `menu.quality` and `menu.quality.auto` messages are localised.

A `MenuChoice` effect ends in the driver, which calls `PlayerUiAdapter`, which calls `Player::SelectAudioTrack`, `Player::SelectVideoTrack` (which disables ABR for the video
type) or `Player::ClearVideoTrackSelection` (which resumes it). The ids are `audio:<id>`, `quality:track:<id>` and
`quality:auto`, parsed by `ParsePlayerMenuChoice` in `umbra/ui/player_menu.h`.

`PlaceMenu` (`menu_layout.cc`) places the panel in logical pixels from the tokens alone:

- The panel's trailing edge lines up with the settings button and its bottom edge sits `spacing.small` above the band.
  Rows are `target.minimum` high. The width fits the widest row and is capped at the window width minus the margins.
- A submenu starts with a pinned row that carries a back marker and the submenu's name. The rows that follow scroll so
  that the highlighted row stays visible when the window is too short for all of them.
- A submenu row ends with a chevron and shows the selected choice as secondary text. A selected choice gets an accent
  dot at the start. The chevrons are `›` and `‹`, which HarfBuzz mirrors in right-to-left text, and every row mirrors
  its start and end in the mirrored locale.
- No panel is placed during an ad break, which closes the menu in the UI machine.

`PaintMenu` (`menu_paint.cc`) draws the elevated surface with the subtle border, the hover or keyboard highlight, the
selected dot, the labels and the chevrons, all scaled by the chrome fade. The hovered row takes the highlight from the
keyboard-highlighted row while the pointer is over the panel.

`InputTranslator` handles the pointer on the panel. Releasing the button on the row where it was pressed sends
`MenuPick` (or `MenuBack` for the back row). A press on the video outside the panel closes the menu with `OpenMenu` and
does not toggle playback, and a press on a control activates that control. The wheel over the panel moves the
highlight instead of changing the volume. Keyboard and D-pad input use the UI machine's menu navigation.

## Styling and the literal lint

`StyleOf` is the one place that reads `lux::design_tokens`. Everything the renderer draws takes its colours,
spacing, radii, type sizes, durations and easing from there. Hover, pressed, focus and disabled states use the
`player.button.*` token states, the focus ring uses `player.focus.ring` and the seek bar uses `player.seekbar.*`.
`DesktopUiOptions` takes a token context (theme, contrast, density, motion) and overrides, so changing a token value
and regenerating changes the screenshot with no renderer change. The tests prove this with an override of
`player.seekbar.played`.

`tools/ui/check_literals.py` fails when `layout.cc`, `compose.cc`, `style.cc`, `animation.cc`, `menu_layout.cc` or `menu_paint.cc` contain a hexadecimal
or colour literal, a colour built from numbers, or a number other than 0, 1, 2, 3, 0.5 and 2.0 (as ratios and
structure, not sizes). Counts that are not styles, such as the spinner's dot count and the atlas sizes, are in
`structure.h`. CTest runs the lint as `desktop_ui_literal_lint`, and `desktop_ui_literal_lint.unit` tests the lint.

## Input

`InputTranslator` normalises SDL events into ADR-0028 inputs. Coordinates are logical window coordinates, so HiDPI
needs no conversion.

| Event | Input |
|-------|-------|
| Mouse motion | `PointerActivity`, and `PointerEntered` or `PointerLeft` when the pointer crosses the band |
| Left button down on a button | Records the press; the release over the same button sends `Activate` |
| Left button on the seek bar | `ScrubBegin`, then `ScrubMove` on motion and `ScrubEnd` on release |
| Left button on the volume slider | `SetVolume` on press and on motion |
| Left click on the video | `TogglePlay` |
| Mouse wheel | `VolumeSteps`, or a menu move while the pointer is over the settings panel |
| Left button on a settings row, released over the same row | `MenuPick`, or `MenuBack` for the back row |
| Left button on the video or the scrim outside an open settings panel | `OpenMenu`, which closes it, and no `TogglePlay` |
| Key down | The shared keyboard map (`KeyToIntent`) from the SDL keycode; keys with Ctrl, Alt or Cmd are left to the app |

`DesktopUi` sends each input to `UiDriver::Dispatch` and reads snapshots with `UiDriver::TakeSnapshot`. It keeps no
timers and applies no effects.

## Window and driver

`DesktopWindow` owns a `PlayerUiAdapter` and a `UiDriver` as [UI projection](ui-projection.md) describes, created with
the window and kept when the presenter is released and attached again, so the UI state survives a sink being
recreated. `UiConfigFromSettings` fills the configuration with the desktop layout. The driver's clock is the default
tick clock and its `post_delayed_task` is the player's control runner, so a timer fires on the control sequence like
every other player task. Because the driver is attached to whatever state the player is in, the window shows the
right phase for a player that was already loading or playing when the window was created, and it reacts to `seeking`,
`seeked`, `error`, `ratechange` and a rejected `play()`.

- **Fullscreen events.** The window handles `SDL_EVENT_WINDOW_ENTER_FULLSCREEN` and `SDL_EVENT_WINDOW_LEAVE_FULLSCREEN`
  itself and calls `UiDriver::NotifyPresentation`, so the machine follows the window even while no presenter is
  attached.
- **Host effects.** After each input and each frame the window drains `PeekHostEffect` and `PopHostEffect`.
  `RequestPresentation` calls `SDL_SetWindowFullscreen`. Every other host effect, and a request for picture in picture,
  is logged once per kind at debug level until something handles it.
- **Live settings.** The window installs `WatchUiConfig` when it is created and passes each new `UiConfig` to
  `UiDriver::SetConfig`, so a change to a `ui.*` or `ads.ui.*` key or to `playback.seek.default_mode` reaches the
  running window ([live configuration](ui-projection.md#live-configuration)).
- **Tests.** The golden rig drives a `UiDriver` over a fake `UiPlayer` and a fake clock. The window tests use the
  player fixture's mock clock and control runner, so timers are delivered by the runner and a test advances time with
  the task environment.

## Accessibility

- A visible focus ring is drawn around the focused control with `player.focus.ring`, offset from it by a gap.
- Every control is operable from the keyboard through the shared map.
- High contrast and reduced motion are token contexts. SDL3 exposes only the system theme, so the port reads no
  contrast or motion preference yet: the app sets the context.
- There is no screen-reader tree on desktop; that is #375. The desktop compatibility matrix must keep saying so.

## Strings and pseudo-locales

`StringCatalogue` uses the generated table from the shared [UI string catalogue](../reference/ui-strings.md) (#335).
English and Russian messages use the ICU MessageFormat subset enforced by the generator; `value.time_of_total` uses
English and Russian plural selection, and the error message uses a select argument. The two screenshot pseudo-locales
remain accented and expanded (`en-XA`) and right-to-left (`ar-XB`). The clock is built from digits and always runs left
to right. Non-desktop outputs are catalogue data only; their runtime formatting remains pending as described in the
[catalogue reference](../reference/ui-strings.md).

## Tests

| Target | Covers |
|--------|--------|
| `desktop_ui_unit_test` | Shaping (kerning, tabular digits, right-to-left order), the glyph atlas, icons, strings, easing and fades, layout invariants (minimum targets, no overlap, the clock and volume dropping, no mirroring, token density), the settings menu (track and quality lists, panel placement, scrolling, mirroring, pointer picks, dismissal, hover and wheel), the draw list's determinism and the extrapolated playhead at 144 Hz. No GPU |
| `desktop_ui_golden_test` (label `golden`) | Golden screenshots through the real SDL_GPU path (Metal on macOS, lavapipe on Linux CI) for playing with controls, paused, buffering, error, controls hidden, the focus ring, high contrast, both pseudo-locales and the settings menu at its top level, scrolled in a submenu and mirrored; a token override; reduced motion; HiDPI; resource leak counters; and injected SDL keyboard and mouse events that drive play, pause, seek and volume |
| `desktop_ui_literal_lint`, `desktop_ui_literal_lint.unit` | The literal-value lint and its tests |

The goldens are binary PPM files in `test/antumbra/desktop_ui/golden/`, 480 by 300 pixels over a gradient video
frame. Comparison is calibrated for each path as ADR-0021 requires: a pixel counts as different when any channel
differs by more than 24, the image fails when more than 0.4 % of its pixels differ or the mean channel difference is
above 0.5. These numbers are #98's calibration for Metal and lavapipe, not a project-wide threshold. The references
are rendered on macOS with Metal. To update them after an intended change, run the test with
`LUX_UI_GOLDEN_UPDATE=1` and review the files; a failing run writes the actual image next to the build tree under
`test/antumbra/desktop_ui/actual/`. Like the video tests, the GPU tests skip when no device exists unless
`LUX_REQUIRE_GPU=1`.

## Captions and the controls

Caption layout runs in Umbra (`umbra::text::LayoutCaptions`) and the compositor only draws the boxes it returns.
Two integrator settings shape it, and `RefreshCaptionFrame` reads both on every refresh, so both apply live:

- `text.layout.safe_area_percent` (80 to 100, default 100) centres a safe rectangle inside the video area. Cue
  positions, lines and grid cells are fractions of that rectangle, so a lower value also keeps captions clear of
  television overscan. The default leaves existing placement unchanged.
- `text.layout.avoid_controls` (default on) keeps captions above the control band. The compositor passes the layout
  engine a `controls_top` limit equal to the video area's bottom edge minus the part of the band that overlaps it,
  scaled by the chrome's fade value. The limit therefore glides with the fade instead of jumping, and it is zero
  while the chrome is hidden. It moves only what the band would cover:
  - text cues (WebVTT, SRT, IMSC and the CEA captions) are placed above the limit before overlap avoidance runs, so
    stacked cues keep their order and spacing;
  - fixed-position cues (ASS and SSA `\pos`) move one by one, so a sign in the middle of the picture stays where its
    author put it.

  A cue that is already above the limit does not move. The position offset preference cannot push the group back
  into the band while the controls are visible. Moving a cue only changes its box, so the glyph atlas rasterises no
  new glyph when the controls appear or hide.

## Cue placement

Every text cue is shaped, wrapped and placed the same way, whatever its format. The compositor reads the WebVTT
cue-box fields of the cue model, and each format's adapter fills them:

- **Box size.** The box is as wide as its longest line plus padding. The compositor limits the requested `size`
  for snapped cues to the space available at the horizontal anchor in the safe rectangle. The WebVTT parser
  applies the corresponding limit to percentage-line cues before they reach the compositor.
  A line that exceeds its width breaks at a space, and a line break in the cue text starts a new line. The compositor
  gives an oversized word its own line and clips it to the box.
- **Vertical position.** A cue with `snap_to_lines` places its box on a line of one-line height. Line 0 is the top,
  and a negative line counts from the bottom to the first line of the cue. When a requested line would put the
  box outside the safe rectangle, the layout keeps the grid and uses the nearest row where the box fits, if
  there is one. If no row fits the whole box, the compositor omits the cue until there is room. A cue with
  `line_auto` starts at line −1.
  Otherwise `line` is a per cent of the frame height, and `line_alignment` says whether the box starts at,
  is centred on or ends at that point. See the [WebVTT cue settings algorithm](https://w3c.github.io/webvtt/#apply-webvtt-cue-settings).
- **Horizontal position.** `position` is a per cent of the frame width and `position_alignment` says whether the box
  starts at, is centred on or ends at it. WebVTT uses the first strong directional character in the parsed cue text
  to resolve an automatic `start` or `end` anchor. Ruby annotations and text inside bidirectional isolates do
  not contribute to that direction. With no explicit position, WebVTT uses 0 per cent for `left`, 100 per cent for
  `right`, and 50 per cent for `start`, `end` and `center`.
- **Glyph direction.** HarfBuzz uses the script of each styled segment to shape it. Segments without a script use
  the cue direction. The cue direction also resolves logical alignment for the whole line.
- **Overlap.** Boxes that overlap in the same region move by one line at a time, towards the top for cues on a
  bottom line and towards the bottom otherwise. A snapped box reverses direction if the next full step would
  take it outside the available space. After checking every available row in both directions, the compositor
  omits the snapped box if it finds no room. It tries again when it next lays out the cues.
- **CEA-608.** The decoder reports the first row that holds text and the smallest indent among its rows. The cue
  starts at that row of 15 and that column of 32, and each row keeps its indent relative to the smallest. Empty rows
  between text rows are not kept.
- **CEA-708.** A window anchor is converted to per cent of the frame (absolute anchors use a 210 by 75 grid, which
  assumes a 16:9 picture; relative anchors are already per cent). The anchor point decides which corner or edge of the
  box that coordinate refers to.

ASS and SSA cues keep their own placement and are laid out inside the fitted video rectangle. Vertical writing
modes are not drawn yet; those cues lay out horizontally.

## Stubs and follow-ups

- Caption composition accepts supplied text cues. Vertical writing, region scroll-up and font families stay open in
  #140. The settings panel for caption styles (#160), ad chrome (#164) and image primitives are not
  drawn. The settings menu lists audio tracks and video quality only; text tracks and playback rate are not in it.
- The Dear ImGui developer overlay is out of scope here; it needs a vcpkg review of its own and a place in the
  composition order after the UI.
- Reading the operating system's contrast and motion preferences, a variable font for the weight tokens, and a
  tooltip layer for the control labels.
- The frame loop that owns the window thread (#90).
