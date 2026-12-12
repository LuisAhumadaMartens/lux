# TTML parser

The parser accepts a bounded XML document and returns timed text cues for the player text-track model. Its input
limit defaults to 4 MiB, its XML nesting limit defaults to 64 elements, its
tree is limited to 100,000 nodes, and it emits at most 10,000 cues. Callers
can lower or raise those limits through `TtmlParserOptions`; `text.ttml.max_document_bytes` is the configured
document-size setting.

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
When both `end` and `dur` are present, the earlier bound applies, subject to the parent end. Frame-rate multipliers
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
segments, and MP4 text signalled with the exact codec `stpp`.
The subtitle loader resolves relative initialisation and segment URLs against the effective MPD URL.
Byte ranges, live text index refreshes, encrypted samples, and image subsamples remain outside this path.

Text paragraphs become `TextCue` values and inline spans become `StyledTextRun` values. The current player cue model
retains basic bold, italic, underline, language, direction, writing orientation, ruby text, region identity, and cue
origin. Text before, between and after inline elements retains its document order and inherited run styling.
Inline bold, italic and underline styles inherit through content ancestors; `normal`, `noUnderline` and `none`
can reset the corresponding inherited style. TTML `fontStyle="oblique"` maps to italic because the cue model
cannot distinguish the two slanted styles. For these run styles, `style` references resolve definitions that
are descendants of `styling`, including forward references and chains. Following
[TTML1 specified style set processing](https://www.w3.org/TR/2018/REC-ttml1-20181108/#semantics-style-resolution-processing-sss),
references are merged in listed order (later values win), then the element's inline values override them;
unspecified run styles inherit from the content parent. Duplicate nonempty IDs, unknown processed style references
and cycles in style definitions are rejected as corrupt input. Definitions are resolved once using an iterative graph
walk, bounded by the document and node limits. IDs and element names follow the parser's existing local-name
handling rather than full XML namespace resolution.
Paragraph direction also resolves inline and referenced `ltr` and `rtl` values with the same precedence and
inherits from content ancestors. Without a direction on the content, the paragraph uses its region's direction.
A region with `rltb` or `rl` writing mode defaults to right-to-left. Other nonempty direction values fall back to
`ltr`. Individual runs cannot represent direction changes within a paragraph.
The same style precedence applies to [`tts:display`](https://www.w3.org/TR/ttml1/#style-attribute-display).
With `display="none"`, bodies, divisions, paragraphs, spans and named regions contribute no text or line
breaks. An explicit `auto` can override a style reference on the same element. A hidden ancestor still
suppresses its descendants. The parser removes hidden spans before collapsing whitespace.
Language and region references inherit from content ancestors. The model does not yet represent the complete
IMSC style tree or decode embedded PNG images.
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
cue's inline and block axes respectively. Alignment is at the start and line snapping is off. The model's boolean
vertical flag cannot distinguish the two vertical block directions.
This mapping approximates a region by a cue position: region extent, display alignment, padding, and other
region styling are not resolved, and the cue model cannot express a complete region rectangle. The desktop
caption compositor does not yet apply these origin and writing-mode fields. Referenced styles do not yet apply
to ruby or other unsupported properties. Style animations remain unsupported.
Inherited `xml:space` controls paragraph whitespace: `default` collapses XML whitespace across inline spans and
removes it at paragraph and explicit line boundaries, while `preserve` retains it, including line feeds. A nested
`default` resets an inherited `preserve`. Literal XML line endings are normalised before text processing.

The parser has unit tests for offset timing, frame and tick rates, sample offsets, document and depth limits, and
external-entity and billion-laughs rejection. `ttml_parser_fuzzer` runs arbitrary byte inputs through the same
limits and is registered for corpus replay and libFuzzer builds.

## IMSC text reference tests

The native text tests compare the cue timeline with projected intermediate synchronic documents from
[imscJS 1.1.5](https://github.com/sandflow/imscJS/tree/1.1.5). Each snapshot records active paragraphs
grouped by region ID, with their order within each region, orientation, direction, nonzero region origins in
root-relative percentages, line breaks, text, bold, italic, and underline. Both projections merge adjacent text
runs with equal styling and record each change in the resulting structure.
The tests cover frame and duration timing, overlapping paragraphs, style
resets, explicit line breaks, horizontal and vertical writing modes supplied by region child styles,
pixel and percentage origins, timed region activation, and paragraph display suppression.

The inputs under `test/umbra/text/imsc` are verbatim
[W3C IMSC1 vectors](https://github.com/w3c/imsc-tests/tree/b7f88fee6a181126931a254408440f38d8985224/imsc1/ttml)
from the `br`, `direction`, `display`, `fontStyle`, `fontWeight`, `origin`, `region`, `styling`, `textDecoration`, `timing` and
`writingMode` directories. The adjacent W3C licence and original notices accompany the fixtures.
`idrefs-style-001.ttml` and `writing-mode-tbrl-001.ttml` also carry Apache 2.0 notices. The
[repository licence](../../LICENSE) includes the full Apache 2.0 text. CTest uses the checked-in snapshots offline.
To regenerate them from the repository root, install imscJS into a temporary directory and pass its
package path to the generator.

```sh
reference_dir=$(mktemp -d)
npm install --prefix "$reference_dir" --ignore-scripts imsc@1.1.5
node test/umbra/text/imsc/generate_isd.cjs "$reference_dir/node_modules/imsc"
```

Full IMSC structure, inline timing, region geometry beyond origins, and the image profile remain open.
