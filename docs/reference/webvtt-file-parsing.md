# WebVTT file-parsing conformance

`test/umbra/player/webvtt_wpt_expectations.toml` lists every case in the web-platform-tests
[`webvtt/parsing/file-parsing`](https://github.com/web-platform-tests/wpt/tree/master/webvtt/parsing/file-parsing)
directory as either passed or excluded. Passed cases run the complete upstream `.vtt` input, kept verbatim in
`test/umbra/player/webvtt_wpt_inputs.h`, through `WebVttParser` and check the assertions that `TextCue` can express.
Excluded cases carry a reason that points back to this page. The tracking issue is
[#424](https://github.com/LuisAhumadaMartens/lux/issues/424).
The copied inputs are test data from web-platform-tests, which is distributed under the 3-clause BSD licence.

## Parser behaviour

The parser follows the block collection algorithm of the WebVTT specification.

- A line containing `-->` is a timing line only as the first line of a block, or as the second line when the first line
  held no arrow. The first line then becomes the cue identifier. Any other arrow line ends the current block and starts
  the next one, so a malformed cue never absorbs its neighbours.
- A block whose timing line is malformed is discarded together with its identifier. The identifier is never attached to
  a later cue.
- `STYLE` and `REGION` blocks are recognised when the keyword line carries only trailing whitespace and no timing line
  appears in the block. A timing line on the second line makes the block a cue whose identifier is the keyword.
- Timestamps use the specification grammar: two-digit minutes and seconds, an optional hours field of any digit count, and
  exactly three fractional digits. Text after the end timestamp is read as cue settings.
- Cue timings and settings are separated by space, tab, and form feed.
- A cue whose end precedes its start is parsed and reported. `LoadTextTrackPayload` drops such cues, which can never
  become active, and keeps the rest of the track.
- A single leading byte-order mark is removed, including when it arrives split across `Feed` calls, and each NUL byte
  becomes U+FFFD before line splitting. A second byte-order mark makes the signature invalid.
- `position` and `size` accept only a percentage from `0%` to `100%`. A `position` setting with an invalid alignment is
  ignored as a whole. An invalid `vertical`, `align` or `size` value leaves the earlier value in place.

## Boundaries of the cue model

The cases below cannot be asserted exactly because `TextCue` is not the browser `TextTrackCue` object.

| Upstream assertion | Lux boundary |
|---|---|
| Cue `id` equals a string | `TextCue::id` is a 64-bit value derived from the identifier, the start time, and the cue ordinal. Tests check that an identified cue differs from the same cue without an identifier. |
| Cue `position` or `size` is `auto` | `TextCue` stores resolved numeric values. Tests check that rejected settings leave the defaults in place. |
| `vertical` is `lr` or `rl` | `TextCue::vertical` is a flag and does not record the direction. |
| Cue `region` is a `VTTRegion` object | `TextCue::region` is the identifier. `WebVttResult::regions` holds the parsed records and layout resolves them. A cue naming an undefined region keeps the identifier. |
| `line` is `auto`, or equals `Number.MIN_VALUE` | `TextCue::line` has no `auto` state, and the decimal parser does not preserve subnormal magnitudes. |
| `document.styleSheets` | Style blocks are retained for layout. There is no DOM style sheet list. |
