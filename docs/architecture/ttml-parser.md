# TTML parser

The parser accepts a bounded XML document and returns timed text cues for the player text-track model. Its input
limit defaults to 4 MiB, its XML nesting limit defaults to 64 elements, its
tree is limited to 100,000 nodes, and it emits at most 10,000 cues. Callers
can lower or raise those limits through `TtmlParserOptions`; `text.ttml.max_document_bytes` is the configured
document-size setting. The player applies it from the next load to sidecar files, streamed text segments and
TTML samples in a container. A document over the limit adds no cues.

DTD declarations and entity declarations are rejected during XML parsing. XML's five predefined entities and
decimal and hexadecimal numeric character references are decoded in text and attributes. Numeric references must
name an XML 1.0 character and are encoded as UTF-8; they are not recursively expanded. External resources are
never opened, and general entity expansion is unavailable. Invalid markup, unsupported entities, invalid timing
expressions and limit violations return an `absl::Status` carrying the structured media-corrupt error detail.

The parser resolves inherited begin times and end bounds, explicit `end` and `dur` values, clock and offset times,
frame-rate multipliers, tick rates and `timeBase="media"`. A sample caller supplies its media-time offset through
`sample_time_offset`, so every sample's cue times are mapped onto the containing media timeline.
Offset times require a non-negative decimal number and a TTML metric; bare numbers, signs and exponents are rejected.
Clock times require the TTML field widths and digit syntax. Minutes and seconds are range checked, and frame and
sub-frame numbers are bounded by their nominal rates. Sub-frames are converted using the effective frame rate.
The value 60 for seconds is accepted, but leap-second semantics are not interpreted.
When both `end` and `dur` are present, the earlier bound applies, subject to the parent end.
Time containers follow the TTML and SMIL rules. A child of a `par` container, the default, begins at its parent's
begin plus its own offset. A child of a `seq` container begins at the previous sibling's end plus its offset, and an
`end` offset is measured from that same starting point. A container without `end` or `dur` ends at its last
child in a `seq` container and at its latest child in a `par` container. A span or line break that has no children
ends at its begin inside a `seq` container, so it never shows unless it has an explicit `end` or `dur`. Text directly
inside a `seq` paragraph or span never shows. An element is active only while its ancestors are active. Frame-rate multipliers
contain two positive integers separated by XML whitespace.
When no tick rate is specified, the default is one tick per second without an explicit frame rate; otherwise it is
the effective frame rate multiplied by the sub-frame rate.

Text-track routing assigns `stpp` cue identifiers uniquely within the track across documents. In a dedicated DASH
text track, TTML cue times follow the track composition timeline described in
[ISO/IEC 14496-30, clause 5.3](https://cdn.standards.iteh.ai/samples/82615/e5c86c4bbf2b4232aa3a5675430c8d91/ISO-IEC-14496-30-2018-Amd-1-2022.pdf#page=3).
The loader intersects cues with the sample's composition interval and the DASH period. It uses the end of that
interval for a paragraph with no resolved end. The sample's MP4 edit-list shift, the period start, and the DASH
presentation time offset then map the result onto the presentation timeline. The loader rounds sample timestamps
to microseconds.

The in-band MP4 path still adds the sample PTS to TTML cue times. It receives timestamps after edit-list
adjustments or adaptive rebasing, so aligning that path with the track composition timeline requires preserving
the original timing through demux and routing.

This path is limited to resolved text indexes, the first representation and first initialisation section, up to 4096
segments, and MP4 text signalled with the codec `stpp` or a value that starts with `stpp.`, such as
`stpp.ttml.im1t`.
The subtitle loader resolves relative initialisation and segment URLs against the effective MPD URL.
Byte ranges, live text index refreshes and encrypted samples remain outside this path.

Text paragraphs become `TextCue` values and inline spans become `StyledTextRun` values. The current player cue model
retains basic bold, italic, underline, foreground colour, language, direction, writing orientation, ruby text, region
identity, cue origin, and inline region size. Text before, between, and after inline elements retains its
document order and inherited run styling.
Inline bold, italic and underline styles inherit through content ancestors; `normal`, `noUnderline` and `none`
can reset the corresponding inherited style. TTML `fontStyle="oblique"` maps to italic because the cue model
cannot distinguish the two slanted styles. For these run styles, `style` references resolve definitions that
are descendants of `styling`, including forward references and chains. Following
[TTML1 specified style set processing](https://www.w3.org/TR/2018/REC-ttml1-20181108/#semantics-style-resolution-processing-sss),
references are merged in listed order (later values win), then the element's inline values override them;
unspecified run styles inherit from the content parent and fall back to the active region. An explicit
`normal`, `noUnderline` or `none` takes precedence over that region's style.
See [TTML1 region style inheritance](https://www.w3.org/TR/ttml1/#semantics-style-inheritance-region).
Duplicate nonempty IDs, unknown processed style references and cycles in style definitions are rejected as
corrupt input. Definitions are resolved once using an iterative graph
walk, bounded by the document and node limits. IDs and element names follow the parser's existing local-name
handling rather than full XML namespace resolution.
The same style precedence applies to [`tts:color`](https://www.w3.org/TR/ttml1/#style-attribute-color).
Foreground colour inherits from the content ancestors and falls back to the paragraph's region.
The parser accepts TTML named colours, six- and eight-digit hexadecimal colours, and integer `rgb()` and `rgba()`
components, including alpha. Malformed values leave the previously resolved colour in effect.
Runs without an authored colour use the player's caption default. Viewer preferences can override authored colour.
[`tts:fontFamily`](https://www.w3.org/TR/ttml1/#style-attribute-fontFamily) follows the same precedence and becomes the
run's `font_family`, written as a CSS `font-family` list that the web caption layer applies unchanged. The parser splits
the value at commas outside quotes and double-quotes every family name, escaping `"` and `\`. It maps the TTML generic
families as imscJS does: `monospaceSerif` and `default` to Courier New, Liberation Mono, Courier and `monospace`;
`proportionalSansSerif` to Arial, Helvetica, Liberation Sans and `sans-serif`; `monospaceSansSerif` to Consolas and
`monospace`; `monospace`, `sansSerif` and `serif` to the CSS keyword of the same meaning; and `proportionalSerif` to
`serif`. A quoted name is always a literal family, and repeated families are dropped. The parser keeps at most 16
listed names (a generic expands to up to four), drops entries that are empty, longer than 512 bytes or contain
control characters, and ignores a value whose list is empty or longer than 512 bytes, so the inherited family stays in
effect. A run with no authored family leaves `font_family` empty, so the player's caption font applies. Viewer
preferences override the authored family. The desktop caption renderer does not yet apply run families.
[`tts:backgroundColor`](https://www.w3.org/TR/ttml1/#style-attribute-backgroundColor) is not inherited, so each content element
paints its own background, and the parser flattens the chain into one colour per run. A run's `background_argb` is the
background of its span, composited source-over on the backgrounds of its enclosing spans, paragraph, division and body, using
the same colour syntax as `tts:color` and the same style precedence. `has_background_color` is set when any element in that
chain specified a background, including an explicit `transparent`; a run with no authored background stays unset so the
player keeps its legibility scrim. Block backgrounds on a body, division or paragraph are painted behind the text of each run
rather than as one box across the region. A region's own background is a separate region background, below.
The web caption layer sets the run's `background-color` from the `background` field and the desktop renderer fills each
run's line box. In both, an authored background replaces the default scrim, and the viewer's background colour or opacity
preference takes precedence over it. The desktop renderer keeps the scrim when only some runs of a cue carry a background.
[`tts:fontSize`](https://www.w3.org/TR/ttml1/#style-attribute-fontSize) follows the same precedence, inherits from the
content ancestors and falls back to the paragraph's region. The parser resolves it as imscJS does, to a percentage of the root
container height, and stores that in the run's `font_size`. It accepts one length in `c`, `%`, `em` or `px`. A cell is
one row of `ttp:cellResolution` on the root (15 rows when absent or malformed), so `1c` is 100/15 percent of the height. `%`
and `em` scale the inherited size, which starts at `1c`, and chain down the body, division, paragraph and spans. `px`
needs the root's pixel extent and uses its height, and a value without one is ignored. A zero, negative, malformed or
two-value size is ignored so the inherited size stays in effect, and a resolved size is capped at the full frame height.
imscJS keeps zero and negative sizes, which no renderer could draw, so the corpus avoids them and the unit tests cover them.
A cue with any authored size sets `TextCue::font_size_basis_height` to 100 and the frame projection carries it, so a renderer
multiplies each run size by the height of the video rectangle divided by that value. Runs without an authored size keep
`font_size` at 0 and take the player's caption size, whatever the document's default `1c` would give. The desktop renderer
scales by the video rectangle, or the window before a frame exists. The web caption layer keeps the frame height in the
`--lux-caption-frame-height` custom property, updated on every layout, so sizes follow resizes without repainting.
Viewer size preferences still multiply the authored size.
Paragraph direction also resolves inline and referenced `ltr` and `rtl` values with the same precedence and
inherits from content ancestors. Without a direction on the content, the paragraph uses its region's direction.
A region with `rltb` or `rl` writing mode defaults to right-to-left. Other nonempty direction values fall back to
`ltr`. Individual runs cannot represent direction changes within a paragraph.
Paragraph alignment follows the same precedence. It inherits from the content ancestors, falls back to the region
and defaults to `start`. The parser maps
`left` to `start` and `right` to `end` as imscJS does. Paragraph alignment applies within the cue box
independently of its position anchor. See [TTML1 text alignment](https://www.w3.org/TR/ttml1/#style-attribute-textAlign).
[`tts:visibility`](https://www.w3.org/TR/ttml1/#style-attribute-visibility) follows the same precedence. It inherits from
the content ancestors and falls back to the region, and `visible` on a descendant overrides `hidden` above it. Hidden text
is dropped from the cue after whitespace collapsing, so it neither shows nor leaves a gap that a viewer could see, but
explicit line breaks stay. The cue model has no way to reserve the hidden text's layout space. A paragraph whose text is
all hidden produces no cue.
[`tts:opacity`](https://www.w3.org/TR/ttml1/#style-attribute-opacity) applies to regions only, as in imscJS, and is
not inherited. A value outside 0 to 1 is clamped, and one that is not a number is ignored. The parser folds the opacity
of a paragraph's region into the alpha of every run in it: the foreground, with the document default white when no
colour was authored, and the authored background. Line breaks are left alone and a region with no opacity changes nothing.
Opacity on a body, division, paragraph or span has no effect. A region that animates its opacity with a `set` element
keeps its text unfaded, because `set` animation is unsupported and a static zero would hide the text for ever. The region's
own background fades with the same opacity, as the region background section below describes.
The same style precedence applies to static [`tts:display`](https://www.w3.org/TR/ttml1/#style-attribute-display).
`display="none"` suppresses text and line breaks in bodies, divisions, paragraphs and spans. It also suppresses
paragraphs and spans assigned to a hidden region. An explicit `auto` can override a style reference on the same element.
A hidden ancestor still suppresses its descendants. The parser removes hidden spans before collapsing whitespace
and continues to validate timing and style references.
Language and paragraph region references inherit from content ancestors. Laying out spans in separate visible regions
and representing the complete IMSC style tree remain open.
A paragraph is one cue unless its spans or line breaks have their own timing. Each time a span starts or stops
inside the paragraph, the parser starts a new cue with the text that is active over that interval, so a paragraph of
timed words becomes one cue for each step. These cues share the paragraph's region and placement, keep its alignment and
have their own IDs. Whitespace between spans collapses as it does in a paragraph without timing. The parser bounds the work:
the number of intervals multiplied by the number of text fragments in one paragraph is at most 400,000, and all cues
together hold at most four runs for each node the limits allow.
A paragraph whose end is indefinite takes the latest end of its visible text when every visible fragment has one, so
a paragraph whose spans carry the `end` values needs none of its own. Otherwise it uses the sample's implicit end when
the caller supplies one, and without either the parser rejects the document because a cue needs an end time.
A named region's media interval intersects each paragraph assigned to it. A finite region end can bound
a paragraph with no content or sample end. Empty intersections produce no cue.
The parser applies the sample time offset after clipping.
For `origin` and `writingMode`, named regions under `layout` apply style references first. Direct `style`
children apply in document order, followed by the region's inline properties. Paragraphs use their inherited
region reference. Unknown regions supply an ID only. A paragraph's own inline or referenced origin overrides
its region origin. Writing mode on content inherits from ancestors and overrides the region's mode. Supported
origins are pairs of percentage or pixel lengths separated by XML whitespace. The parser converts pixel lengths
to percentages using the width and height in the root element's explicit pixel extent. Both root dimensions
must be positive. The parser clamps each normalised coordinate to 0–100 and uses the cue's default position
for unsupported or malformed origins. Supported vertical writing modes are `tb`, `tbrl`, `tblr`, `tb-rl`
and `tb-lr`; other values fall back to horizontal. The percentage origin maps to `position` and `line` in the
cue's inline and block axes respectively. Alignment is at the start and line snapping is off. `tblr` and `tb-lr`
also set the cue's `vertical_growing_right` member, so the lines progress from left to right. `tb`, `tbrl` and
`tb-rl` leave it unset and the lines progress from right to left.
For [region extent](https://www.w3.org/TR/ttml1/#style-attribute-extent), the same style order applies. Percentage
dimensions are relative to the root container, and pixel dimensions use the root's positive pixel extent.
An explicit `auto` restores the full size. Malformed values leave earlier styles in effect. Pixel dimensions
without a root pixel extent use the default cue size.
The cue model retains the inline dimension, width for horizontal text and height for vertical text, as a
percentage clamped to 0–100. The web caption frame uses that dimension along the cue's inline axis.
TTML cues set `size_is_region_extent`. Desktop renders vertical cues with that flag horizontally using the default cue
width, while WebVTT vertical cues keep their authored size as the wrap width. The block extent of vertical cues remains open. Referenced styles do not yet apply to ruby or other unsupported properties.
[`tts:displayAlign`](https://www.w3.org/TR/ttml1/#style-attribute-displayAlign) places a horizontal cue against the
region's block edges. It is a region property, resolved through the region's style references and child styles, and a
value on a paragraph or other content element is ignored. For `after` the parser anchors the cue's block end to the
bottom of the region (the region's origin plus its block extent, at most 100%), and for `center` it anchors the block
centre to the region's middle, using `line_alignment` `end` or `center` with line snapping off. The inline position is the
region's origin, or `0` when there is none, so a region with only a `displayAlign` is anchored to the frame. The
default `before` keeps the start anchor at the origin. The paragraph's own `tts:origin` replaces the region origin but
the region's extent still applies. The parser applies `displayAlign` only to horizontal cues. Both caption renderers
honour the resulting block anchor.
[`tts:padding`](https://www.w3.org/TR/ttml1/#style-attribute-padding) insets the cue's content box inside the region. It is a
region property, resolved like the origin and extent, and takes one to four lengths in the order before, end, after, start
(one value pads every edge, two set before and after, then end and start, and three reuse the end value for the start). The
parser accepts `px` (against the root's pixel extent), `c` (against `ttp:cellResolution`, 32 by 15 by default), `%` (of the
region's own extent along that axis) and `em` (of the region's font size, with horizontal edges scaled by the root's pixel aspect
ratio). It maps start and end to the physical edges through the region's `lrtb` or `rltb` writing mode, so `rltb` pads its
right edge by the start value. The cue's `position` moves to the origin plus the left padding, its inline `size` shrinks by the
horizontal padding (never below `0`), and `line` starts below the top padding, with `displayAlign` `after` and `center`
measured against the content box instead of the whole region. A region with padding and no origin starts at the frame's top
left. Lengths the parser cannot resolve (a pixel or `em` length without a root pixel extent, a negative or malformed value, more
than four values) leave the region unpadded, and vertical writing modes ignore padding because their block axis is horizontal.
A paragraph's own `tts:origin` replaces the region origin before the padding applies, and padding on a content element is ignored.
Style animations remain unsupported.
[`tts:lineHeight`](https://www.w3.org/TR/ttml1/#style-attribute-lineHeight) is `normal` or one length in `c`, `%`, `em` or `px`. It
applies to paragraphs, as in imscJS, and inherits from the body, division and region, so a value on a span has no effect and an
explicit `normal` resets an inherited length. The parser resolves a length to a percentage of the frame height and stores it in
`TextCue::line_height`, in the units of `font_size_basis_height`, which it sets to 100. `c` uses `ttp:cellResolution`, `px` the
root's pixel height, and `%` and `em` the paragraph's own font size, or one cell when the paragraph sets none. A declaration that is zero,
negative or malformed is ignored, so an inherited length stays in force; only an explicit `normal` resets it. `line_height` stays 0, the
renderer's normal pitch, when no length is in force or when a `px` length has no root pixel extent. The
web caption layer sets the line's `line-height` from the frame height, and the desktop renderer uses the pitch as the height of each
line box, both scaled by the viewer's size preference.

## Region background

A cue assigned to a region that the document declares carries the region's rectangle in `has_region_box` and the four
`region_*_percent` members: the origin, `0 0` when absent, and the extent, the whole frame when absent, resolved as above and
clipped to the frame. The paragraph's own `tts:origin` does not move it, and neither does padding, which only insets the text.
`tts:backgroundColor` on the region, from its style references and its child `style` elements, becomes the cue's
`has_region_background` and `region_background_argb`. The parser applies the region's `tts:opacity` to its alpha, skips a region
with `tts:visibility="hidden"` and sets nothing for a fully transparent colour. Region backgrounds do not inherit into the
paragraph or its runs, so `StyledTextRun::background_argb` keeps meaning the background of the content element.

The player projects each region background once per track and region, so that cues of one region do not stack translucent
fills (see [UI projection](ui-projection.md)). Both renderers paint it beneath the cue text and run backgrounds. Because
the controls, collision avoidance and the viewer's position offset can move a cue, a renderer shifts the background by the same
displacement as the first cue of its region, and the viewer's window colour and opacity replace the authored colour as they do for
run backgrounds.

`tts:showBackground` is not parsed, and a region background shows only while one of its cues does, which is the `whenActive`
behaviour. The default `always` would also show it when the region has no content, but a cue model made of timed text cues has no
way to hold a timed background without text. This is recorded as a decision and `ShowBackground001` stays out of the corpus.
Inherited `xml:space` controls paragraph whitespace: `default` collapses XML whitespace across inline spans and
removes it at paragraph and explicit line boundaries, while `preserve` retains it, including line feeds. A nested
`default` resets an inherited `preserve`. Literal XML line endings are normalised before text processing.

## Image profile

A `div` with `smpte:backgroundImage` becomes a `BitmapCue`. The reference is either `#id`, which names a `smpte:image`
(or TTML2 `image`) element under `metadata` whose text is Base64 and whose `imageType` is `PNG`, or any other string,
which the caller resolves through `TtmlParserOptions::images`. Sidecar loading and `stpp` samples supply embedded
images. A reference that cannot be resolved, an image of another type or encoding, and a PNG that fails to decode
produce no cue, and the document's text cues are kept. The interval follows the same rules as a paragraph: the `div`
timing intersected with its region's timing, shifted by the sample offset, and an empty interval produces no cue.

An `stpp` sample may also carry its images as subsamples (ISO/IEC 14496-30): the XML document comes first and the PNG
datastreams follow it. A document names them by their position among the images, starting at 1, as
`urn:mpeg:14496-30:subs:1` or `urn:mpeg:14496-30:1`. Both forms are in use and both are accepted. The numbering follows
what packagers write; it has not been checked against the text of the standard. `SplitTtmlSample` separates them in
every `stpp` sample, progressive, fragmented or DASH. It ends the document at the first PNG signature, which well-formed
XML cannot contain, and finds the length of each image from its own chunks. It does not read the `subs` box, so the
sample needs no extra data from the demuxer or the port. An incomplete PNG ends the list: the document and the images
before it are kept. The byte limit `TtmlParserOptions::max_document_bytes` applies to the XML document alone, and
`TtmlParserOptions::max_cues` also limits the number of images taken from a sample.

The cue records its region as `region_x_percent`, `region_y_percent`, `region_width_percent` and
`region_height_percent`, in percentages of the root container. The origin comes from the `div` or its region and is
`0 0` when neither supplies one. The extent comes from the region and defaults to the whole container, and the
parser clips both to the container. The desktop renderer draws the bitmap into that rectangle
([captions and the controls](desktop-ui.md#captions-and-the-controls)); the caption frame projection does not carry the new
fields.
Each document keeps its decoded bitmaps within `max_bitmap_bytes` (64 MiB by default) and counts them against
`max_cues`.

`umbra/text/png_decoder.cc` is the decoder, and `TtmlParserOptions::png_decoder` can replace it. The Wasm builds link a
stub in its place, so documents with images keep their text cues and produce no bitmap cues there: the decoder costs
about 5,000 Brotli bytes, which the Wasm budget cannot absorb, and a browser has its own PNG decoder for the web layer
to use. The decoder is internal, has no dependencies and implements what the
IMSC image profile needs: all PNG colour types and bit depths, `PLTE` and `tRNS`, Adam7 interlacing, and its own
inflate, with CRC and Adler-32 checks. It rejects unknown critical chunks, dimensions above its limits (8192 by
8192 and 8,388,608 pixels by default), streams that do not fill the image exactly and streams that exceed it, and
it never reads or writes outside its buffers. Colour spaces, gamma and 16-bit depth are not applied: samples
scale to eight bits and the result is straight-alpha RGBA. `png_decoder_fuzzer` covers it, and the unit tests decode
the fixtures under `test/umbra/text/png` and compare each with the pixels that `generate_fixtures.py` wrote beside it,
including one [W3C IMSC1 image](https://github.com/w3c/imsc-tests/tree/b7f88fee6a181126931a254408440f38d8985224/imsc1/ttml/altText)
whose reference pixels come from Python's `zlib`. The W3C licence sits in that directory. Truncation at every length and thousands of seeded mutations must be rejected or decoded without a fault.

The parser has unit tests for offset timing, frame and tick rates, sample offsets, document and depth limits, and
external-entity and billion-laughs rejection. `ttml_parser_fuzzer` runs arbitrary byte inputs through the same
limits and is registered for corpus replay and libFuzzer builds.

## IMSC text reference tests

The native text tests compare the cue timeline with projected intermediate synchronic documents from
[imscJS 1.1.5](https://github.com/sandflow/imscJS/tree/1.1.5). Each snapshot records active paragraphs
grouped by region ID, with their order within each region, orientation, direction, alignment, nonzero region
origins and inline extents in root-relative percentages, line breaks, text, bold, italic, underline,
block anchor for a non-default `displayAlign`, region padding folded into those origins and inline extents, foreground colour, composited background colour (both scaled by the region opacity), a font size other than the document's default `1c` (as a percentage of the root height), and a font family other than the default.
Both projections merge adjacent text runs with equal styling and record each change in the resulting structure.
The projection removes spaces at the end of a line and prints times to six decimal places.
The tests cover frame and duration timing, `par` and `seq` containment, timed spans, overlapping paragraphs, style
resets, explicit line breaks, horizontal and vertical writing modes supplied by region child styles,
pixel and percentage origins and extents, timed region activation, paragraph display suppression, foreground
colour syntax and inheritance, background colours on spans, paragraphs, divisions and the body, font sizes in cells, percentages, `em` and pixels (including chains through the body and division and non-default cell resolutions), font family lists and generic families, paragraph alignment, text visibility, and resets of inherited region font styles.

The upstream inputs under `test/umbra/text/imsc` are
[W3C IMSC1 vectors](https://github.com/w3c/imsc-tests/tree/b7f88fee6a181126931a254408440f38d8985224/imsc1/ttml)
from the `backgroundColor`, `br`, `color`, `direction`, `display`, `displayAlign`, `div`, `document`, `extent`, `fontFamily`, `fontSize`, `fontStyle`, `fontWeight`, `misc`,
`opacity`, `origin`, `p`, `padding`, `region`, `space`, `span`, `structure`, `styling`, `textAlign`, `textDecoration`, `timing`, `tt`,
`visibility` and `writingMode` directories. The adjacent W3C licence and original notices accompany the fixtures. The vectors whose
headers carry Apache 2.0 notices keep them. The
[repository licence](../../LICENSE) includes the full Apache 2.0 text. Lux's `font-size-body.ttml` and `font-size-cells.ttml` cover chained sizes and cell resolution, `region-run-style.ttml` covers
region style references and explicit content resets, and `region-visibility.ttml` covers visibility inherited from regions.
The snapshots list the region background (`region-background`, with the colour after the region's opacity and the clipped
rectangle) and the line height (`line-height`, in percent of the frame height) of each paragraph. `ShowBackground002` and the five
`LineHeight` vectors join the corpus. CTest uses the checked-in snapshots offline.
To regenerate them from the repository root, install imscJS into a temporary directory and pass its
package path to the generator.

```sh
reference_dir=$(mktemp -d)
npm install --prefix "$reference_dir" --ignore-scripts imsc@1.1.5
node test/umbra/text/imsc/generate_isd.cjs "$reference_dir/node_modules/imsc"
```

Six vectors, `BasicTiming011`, `BasicTiming012`, `BeginEnd002`, `FixedBeginEnd002`, `Paragraph002` and
`unicode-non-bmp-character`, have paragraphs that never end. The reference keeps them on screen for ever. The tests
parse them with an implicit end of 3600 seconds and compare the timeline up to that end, and check that the parser
rejects them without one. `ShowBackground001` is excluded because its region background has to stay visible while the region has no
text. Vectors that rely on `set` animation (`DocumentExample825`, `MediaParTiming002` and
`MediaSeqTiming007`) and on regions assigned to spans (`nested-region-001`) are not part of the corpus because the
parser supports neither.

The `padding` vectors that use `em` (`Padding006`) are not part of the corpus: imscJS converts an `em` length with its height-relative font size on both axes, which gives the wrong width. `TtmlParserTest.ScalesEmPaddingByTheRegionFontSizeAndAspectRatio` covers `em` with hand-computed values.

Full IMSC structure, `set` animation, the block direction of vertical `tts:displayAlign`, the `always` form of
`tts:showBackground` and the oblique font style remain open.

## IMSC image reference tests

The image snapshots from the same generator record the active image references and their root-relative rectangles.
The test identifies each Lux bitmap by its decoded RGBA bytes. The W3C `altText1` vector checks an
externally supplied PNG and confirms that its alternative text stays out of the cue timeline. Lux's
`image-overlap` vector checks an embedded PNG and an external PNG in overlapping regions, including the interval
when both are visible and the boundaries set by the shorter region timing.
[W3C IMSC1 altText vector](https://github.com/w3c/imsc-tests/tree/b7f88fee6a181126931a254408440f38d8985224/imsc1/ttml/altText)
