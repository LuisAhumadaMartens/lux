# Text styling and caption preferences

Caption preferences are resolved independently for each field. An explicitly set app preference takes precedence over
the platform preference, which takes precedence over the author's cue value. If neither the app nor the platform has
set a field, the author's value remains effective. The settings runtime records whether each user value was set,
including when that value equals its compiled default. When `text.style_source` is `settings`, platform values are
ignored; explicitly set app values still override the author.

The internal Umbra caption preference resolver returns optional override fields in Penumbra's types. An unset
optional means that no app or platform preference overrides that field, so the renderer integration must retain the
author's value rather than substitute a setting default. The resolver converts settings percentages and colours
to the units and RGB channels used by Penumbra.

## FCC display features

| 47 CFR 79.103(c) feature | Setting or platform field |
|---|---|
| Presentation | `text.enabled` / `CaptionPreferences::enabled` |
| Colour | `text.text_colour` and `text.background_colour` |
| Opacity | `text.text_opacity_percent`, `text.background_opacity_percent` and `text.window_opacity_percent` |
| Size | `text.font_size_percent` / `CaptionPreferences::font_size_scale` |
| Font | `text.font_family` / `CaptionPreferences::font_family` |
| Background | `text.background_colour` and `text.background_opacity_percent` |
| Edge | `text.edge` / `CaptionPreferences::edge_style` |
| Window | `text.window_colour` and `text.window_opacity_percent` |
| Vertical position | `text.position_offset_percent` / `CaptionPreferences::position_offset_percent` |

The text colour and opacity fields together represent the FCC foreground colour setting. The background and window
have separate colour and opacity fields. Colour values in the settings schema use `#RRGGBB`; platform values use
three 8-bit RGB channels. Opacity values in the schema use percent, while Penumbra values use fractions.
The settings runtime rejects colour strings that are not a hash followed by six ASCII hexadecimal digits.

## Platform adapters

`CaptionPreferenceProvider` exposes a synchronous snapshot query and a replaceable change observer. Each member of
`CaptionPreferences` is optional. A platform adapter leaves an unsupported or unset field empty, and sends a full
snapshot when any system preference changes.

On macOS, the adapter reads user-domain values from `MACaptionAppearance` and observes
`kMACaptionAppearanceSettingsChangedNotification`. It maps always-on display to enabled, and maps explicitly
overriding relative character size, foreground/background/window colours and opacities, and text edge style to
their matching fields. Automatic and forced-only display modes, font family, and position remain unset because
the current interface cannot express their system meanings. The notification publishes a new snapshot.

An Android adapter uses `CaptioningManager` and its captioning change listener. Apple mobile adapters use the
available `MACaptionAppearance` APIs and notification. They follow the same optional-field mapping and observer
lifetime rules. Platform adapters do not persist app preferences; the app owns persistence and writes the `text.*`
user settings.
The C++ player exposes these through `Settings::SetUser`; `Settings::Set` writes the integrator layer and does not
mark a caption field as an explicit user preference. `Settings::ResetUser` clears one user preference so platform
or author styling can apply again.

On the player control sequence, the desktop window polls the platform preference snapshot and the player's settings
snapshot before each frame, resolves them, and supplies active cues from showing caption and subtitle tracks to the
desktop compositor. It does not register a platform observer. If the platform query fails, it retains the last
successful snapshot, or uses an empty one until the first success. The window drives presentation on the same
sequence, including repeated frames while paused. The player and window must remain on that sequence, and the player
must outlive calls on the window.

The macOS desktop window regression test changes the value and override behaviour returned by the native
character-size getter and posts the caption appearance notification during playback. The port publishes the new
scale and the next frame restyles the active cue. An explicit app setting takes precedence, and clearing both
overrides restores the authored size.

The compositor applies enabled, size scale, foreground, background and window colour and opacity, and edge style.
Unset fields preserve the existing cue or renderer style. Size scales authored or default glyph sizes, padding and
caption box height. Invalid opacities and scales, and scales that would produce a box or glyph larger than one quarter
of the glyph atlas at the current pixel density, are logged and ignored; unsupported glyph sizes are logged and
skipped. The window is a rounded box one padding wider on every side than the caption background, painted behind it.
It is drawn only when the window opacity is set and above zero; without a window colour it is black. Each caption gets
its own window. The edge is drawn by repeating the glyphs at offsets before the glyphs themselves, with an offset of 6
per cent of the glyph size and at least one pixel. The uniform style repeats the glyphs in black at eight directions,
and the drop shadow once in black down and to the right by one and a half offsets. A raised edge puts a white copy
up and to the left and a black copy down and to the right, and a depressed edge swaps the two. The edge uses the
opacity of the text, and it applies to every text cue, including ASS cues. There is no edge colour preference, so the
edge colours are fixed. Font family preferences are not yet painted. The position offset translates the desktop
caption group by a percentage of the viewport height, clamping it to the viewport while preserving spacing between cues.
When the group is taller than the viewport, the offset is limited to avoid increasing overflow.
An unset or zero offset preserves existing placement. Bitmap captions and automatic track selection are not wired into
the desktop window.

The settings reference is generated from `settings/schema/text.toml`.

## Limits on text tracks

Two settings bound what a player keeps from a text track. Both are live.

`text.webvtt.max_cue_text_bytes` is the largest cue text the player accepts from a WebVTT file, a streamed segment or
a sample in a container. A larger cue is left out and the others still load. A change applies to text parsed after it.

`text.cue_memory_budget_kb` is the cue payload each text track keeps. A change applies to existing tracks at once:
lowering it drops cues that have already been shown and keeps the current and coming ones. If those cues still exceed
the budget, playback drops them as they finish until the track is within its budget. Until the key is set,
`PlayerOptions::text_cue_memory_budget_kb` applies.
