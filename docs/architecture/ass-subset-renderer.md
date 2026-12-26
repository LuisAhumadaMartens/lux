# ASS and SSA subset renderer

Umbra parses ASS and SSA into positioned `TextCue` values. It does not use libass and does not rasterise glyphs. The shared caption renderer shapes and paints the resulting runs.

## Supported subset

The initial subset accepts `[Script Info]` `PlayResX` and `PlayResY`, `[V4+ Styles]` style names, font family, font size, primary colour, bold, italic, underline, alignment and the three margins (`MarginL`, `MarginR`, `MarginV`), plus `[Events]` dialogue timing, style, margins and text. SSA `[V4 Styles]` uses the same supported style fields, except that its `Alignment` uses the legacy numbering (1 to 3 along the bottom, 5 to 7 along the top, 9 to 11 in the middle). The parser maps `\pos`, `\an`, `\a`, `\b`, `\i`, `\u`, `\c`, `\1c`, `\r`, `\fn`, `\fs`, `\fad`, `\N`, `\n` and `\h` to cue position, run style, fade timing or text.

Style names match without regard to case, and a leading `*` on an event's style name is ignored. An event whose style is missing, or names a style the script does not define, uses the style called `Default`, or the first style of the script when there is none called `Default`, and an unknown name raises a warning. `\b` with a weight of 600 or more is bold and a lower weight is regular. `\fn` and `\fs` without a value return to the style's font and size. Tags nested inside a parenthesised override such as `\t(...)` never change the style of the surrounding text.

Margins place a cue that has no `\pos`. A non-zero event margin replaces the style's margin of the same side. The horizontal margins narrow the cue box (`TextCue::size`) and move its anchor with the alignment: a left aligned cue starts at the left margin, a right aligned cue ends at the right margin and a centred cue is centred between them. Margins that leave no width are ignored. The vertical margin moves the line of a top or bottom aligned cue away from the edge and does not affect a cue aligned to the middle. Margins are script units, so they scale with the video like font sizes do. A style that gives no margin has margins of zero.

A bare `\r` restores the dialogue style for subsequent text. Line-wide overrides such as `\an`, `\a` and `\pos` continue to apply to the whole cue.

Matroska `S_TEXT/ASS` supplies the script header as codec private data and event fields in each block. `AssParser::ParseMatroskaEvent` combines those inputs and uses the block's sample interval as dialogue timing. The block starts with `ReadOrder` and `Layer`. Lux uses the read order to give each cue a stable ID within the track. The combined script names each event field once, even when the header's `Format` line repeats a name, and puts the one field whose value may hold commas, normally `Text`, last, so a block's text is never repeated or split across fields. Each styled run carries its requested font family. The Matroska demuxer delivers the segment's font attachments separately from the cues.

Karaoke tags, transforms, vector drawings, movement, secondary and outline styling, and effects outside the subset are not interpreted. The parser retains visible event text as styled text, strips override blocks, and returns a capability warning. These warnings let playback continue while exposing the fidelity loss. The source router reports the first such warning for each text track as a degraded `TextFeatureUnsupported` source error (code 6002). The player surfaces it as a `warning` event whose context names the track and the format, and later cues on the same track add no further events. Playback continues, and sibling sidecar, manifest and Matroska tracks all report this way. A track that an application adds with `AddTextTrackFromUrl` raises the same `warning` event from the player once its payload has loaded, and the player raises it at most once for that track.

A positive `\p` scale starts drawing mode and raises the capability warning. The parser skips path commands until `\p0` resumes styled text or the dialogue ends. Drawing-only events produce no caption cue.

Input is bounded by script, event-count and event-size limits. A malformed event is skipped with a warning. Invalid or missing play resolution uses the ASS default of 384 by 288. Cue positions and sizes are percentages of the script resolution; run font size remains in script layout units for the renderer to scale. Every cue records the script height (`PlayResY`, or 288 when the script gives none or an invalid one) in `TextCue::ass_script_height`.

Golden frame coverage is owned by the shared caption renderer tests (#141), where each subset case can be compared through the common layout and drawing path.

The desktop renderer uses the shared caption layout to place ASS cues by percentage position and alignment. It draws multiline text and applies each cue's fade opacity. Explicitly positioned cues may overlap. Alignment-only cues use collision avoidance. The presenter fits ASS cues to the rectangle of the frame it is about to draw, including letterboxed and pillarboxed video. It clips glyphs if a cue's content exceeds the available space. Before binding the first video frame, the presenter uses the whole window for captions. It also uses the whole window for other caption formats. The renderer paints all backgrounds before drawing any text so overlapping backgrounds leave earlier glyphs visible.

The desktop window refreshes active cues from showing caption and subtitle tracks, caption preferences and media time for each presented frame. Integrators enable the tracks they want to display.

`text.ass.enabled` is a live rendering switch. When it is `false`, the desktop window and the caption frame that the web and native bindings read leave out ASS and SSA cues. The tracks and their cues stay available through the track API, so turning the setting back on shows them again without another load.

The desktop renderer scales each ASS run's font size by the height of the rectangle it fits the cue to (the presented video, or the window before the first frame) divided by the cue's script height, so a script that targets 288 lines keeps the same proportions on a 1080-line video. The caption size preference multiplies the result. Run sizes of other caption formats are renderer pixels and are not scaled. The scaled size is used as the em size. Other ASS players treat the size as the height of the whole line cell, so glyph size differs slightly from theirs until the renderer matches that sizing.

## Desktop font selection

The player owns an immutable snapshot of the active segment's font attachments. Each load starts with an empty snapshot. Seeking within the segment keeps its fonts, and a new snapshot makes late attachments available on the next caption refresh. A paused window also redraws when a new snapshot changes only the font outlines.

For ASS and SSA, the desktop renderer matches the requested family against the names inside attached TrueType and OpenType faces, including faces in collections. It uses the matching face for both shaping and rasterisation and prefers a face with the requested weight and slant. If the family exists but the style is missing, the renderer uses the closest attached style. A missing family uses the bundled Inter font. Inter shapes consecutive missing text clusters together, preserving kerning and joining within the fallback text. The renderer logs these fallbacks without repeating a warning on every frame. An explicit caption font preference takes precedence over the author's family. Interface labels use Inter.

The desktop shaper uses the OpenType shaping rules for each run's script. For ASS and SSA it infers the run direction from the script unless the cue specifies right-to-left text. An attached face can shape a styled run of up to 4096 UTF-8 bytes. Longer runs use Inter for every line. The renderer checks the shaped output before copying glyphs into the draw list. A run may produce up to 16 glyphs per UTF-8 input byte plus 32 extra glyphs for short decompositions. The glyph count may exceed the input byte count by at most 1024. If an attached font exceeds either limit, the renderer shapes the run with Inter.

The first ASS family lookup opens the attachments. The renderer checks the version 1.0 or 2.0 collection header before opening a face. It skips collections with an incomplete header or more than 64 faces. If a face fails to open, the renderer tries the next entry. Across all attachments it tries up to 64 faces and charges the full file size for each attempt, including faces that share a collection. The total input budget is 64 MiB. FreeType shares a separate 64 MiB allocation budget across those faces. The budget includes the allocation headers and both live blocks during a resize. Only its TrueType and CFF drivers open the in-memory data. The renderer requests unhinted outlines and skips embedded bitmaps and SVG glyphs.

FreeType and HarfBuzz read the attachment in the desktop player process. The renderer keeps the snapshot alive until both libraries have released their handles. HarfBuzz uses its own allocator. Lux limits the text it passes to HarfBuzz and the glyphs it copies back into the draw list.

Before rasterisation, the renderer checks the requested size and outline bounds against the 1024-pixel atlas. An attached glyph may contain up to 4096 points and 512 contours. Empty outlines, such as spaces, need no bitmap. An unusable outline uses Inter's missing-glyph symbol and produces one warning per face. The atlas caches failures and empty glyphs within the same 16,384-entry limit as visible glyphs.

The desktop renderer underlines ASS and SSA runs using their resolved colour, edge style, and fade opacity.
The rule follows the shaped advance of each styled segment on its own line. Its offset and thickness scale
with the run's font size.

System font lookup, synthetic bold and italic, and complete ASS collision handling remain follow-up work.
