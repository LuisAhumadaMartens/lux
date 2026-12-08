# ASS and SSA subset renderer

Umbra parses ASS and SSA into positioned `TextCue` values. It does not use libass and does not rasterise glyphs. The shared caption renderer shapes and paints the resulting runs.

## Supported subset

The initial subset accepts `[Script Info]` `PlayResX` and `PlayResY`, `[V4+ Styles]` style names, font family, font size, primary colour, bold, italic, underline, alignment and the three margins (`MarginL`, `MarginR`, `MarginV`), plus `[Events]` dialogue timing, style, margins and text. SSA `[V4 Styles]` uses the same supported style fields, except that its `Alignment` uses the legacy numbering (1 to 3 along the bottom, 5 to 7 along the top, 9 to 11 in the middle). The parser maps `\pos`, `\an`, `\a`, `\b`, `\i`, `\u`, `\c`, `\1c`, `\r`, `\fn`, `\fs`, `\fad`, `\N`, `\n` and `\h` to cue position, run style, fade timing or text.

Style names match without regard to case, and a leading `*` on an event's style name is ignored. An event whose style is missing, or names a style the script does not define, uses the style called `Default`, or the first style of the script when there is none called `Default`, and an unknown name raises a warning. `\b` with a weight of 600 or more is bold and a lower weight is regular. `\fn` and `\fs` without a value return to the style's font and size. Tags nested inside a parenthesised override such as `\t(...)` never change the style of the surrounding text.

Margins place a cue that has no `\pos`. A non-zero event margin replaces the style's margin of the same side. The horizontal margins narrow the cue box (`TextCue::size`) and move its anchor with the alignment: a left aligned cue starts at the left margin, a right aligned cue ends at the right margin and a centred cue is centred between them. Margins that leave no width are ignored. The vertical margin moves the line of a top or bottom aligned cue away from the edge and does not affect a cue aligned to the middle. Margins are script units, so they scale with the video like font sizes do. A style that gives no margin has margins of zero.

Matroska `S_TEXT/ASS` supplies the script header as codec private data and event fields in each block. `AssParser::ParseMatroskaEvent` combines those inputs and uses the block's sample interval as dialogue timing. Embedded-font extraction and font registration are not part of this parser API; the caption renderer receives the requested font family and integrator-provided font resources through its own font provider.

Karaoke tags, transforms, vector drawings, movement, secondary and outline styling, and effects outside the subset are not interpreted. The parser retains visible event text as styled text, strips override blocks, and returns a capability warning. These warnings let playback continue while exposing the fidelity loss.

Input is bounded by script, event-count and event-size limits. A malformed event is skipped with a warning. Invalid or missing play resolution uses the ASS default of 384 by 288. Cue positions and sizes are percentages of the script resolution; run font size remains in script layout units for the renderer to scale. Every cue records the script height (`PlayResY`, or 288 when the script gives none or an invalid one) in `TextCue::ass_script_height`.

Golden frame coverage is owned by the shared caption renderer tests (#141), where each subset case can be compared through the common layout and drawing path.

The desktop renderer uses the shared caption layout to place ASS cues by percentage position and alignment. It draws multiline text and applies each cue's fade opacity. Explicitly positioned cues may overlap. Alignment-only cues use collision avoidance. The presenter fits ASS cues to the rectangle of the frame it is about to draw, including letterboxed and pillarboxed video. It clips glyphs if a cue's content exceeds the available space. Before binding the first video frame, the presenter uses the whole window for captions. It also uses the whole window for other caption formats. The renderer paints all backgrounds before drawing any text so overlapping backgrounds leave earlier glyphs visible.

The desktop window refreshes active cues from showing caption and subtitle tracks, caption preferences and media time for each presented frame. Integrators enable the tracks they want to display.

The desktop renderer scales each ASS run's font size by the height of the rectangle it fits the cue to (the presented video, or the window before the first frame) divided by the cue's script height, so a script that targets 288 lines keeps the same proportions on a 1080-line video. The caption size preference multiplies the result. Run sizes of other caption formats are renderer pixels and are not scaled. The scaled size is used as the em size. Other ASS players treat the size as the height of the whole line cell, so glyph size differs slightly from theirs until the renderer matches that sizing.

The desktop renderer draws with the bundled font. Embedded fonts, font-family selection, bold, italic, underline and complete ASS collision handling remain follow-up work.
