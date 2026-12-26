# Theme contract and schema

The theme contract is everything a theme may refer to, with one integer version. This directory holds its
machine-readable form and the JSON Schema for the manifest that every theme folder carries.
[ADR-0069](../../docs/adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md) defines the
folder, the contract and the rules, and
[ADR-0070](../../docs/adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md)
defines sizing, fit and filter stacks. Format 1 and contract 1 are the first versions. Nothing at run time reads
the schema yet. The validator in `umbra::theme` embeds `contract.json` when CMake configures, and the generators read the
files as later issues of #1692 land.

| File | Contents |
|------|----------|
| [`contract.json`](contract.json) | The contract: token names and types, icon identifiers, control identifiers, layout vocabulary, animation slots with their targets, animation properties and limits, filter operations and limits, themeable settings |
| [`theme.schema.json`](theme.schema.json) | JSON Schema, draft 2020-12, for `theme.json`, the manifest at the root of a theme folder. It repeats the vocabulary of the contract |
| [`fixtures/slate.theme.json`](../../tools/design/fixtures/slate.theme.json) | Two rows, a visible track with a buffer bar, elapsed and total time on the left; animations for showing and hiding the controls, a play and pause morph and a spinner, each with a reduced-motion variant where it moves |
| [`fixtures/thread.theme.json`](../../tools/design/fixtures/thread.theme.json) | One inline row, a track that rests invisible and wakes on proximity, split time, dynamic sizing; no animation and no font, which is the smallest valid theme |
| [`fixtures/harbour.theme.json`](../../tools/design/fixtures/harbour.theme.json) | An edge-flush scrubber under a glass dock, chapter segments, remaining time on the right, an ambient fill, a hybrid mobile layout and two options; `cover` fit at 21:9, a bundled font, and animations that use a spring, a stagger, a morph between `from` and `to`, a dash offset, a clip morph, a token colour and gradient stops |

In a real theme each manifest is named `theme.json` and sits beside the `tokens`, `icons`, `decorations` and
`fonts` folders it refers to. Those files are not part of the fixtures, and the three names, like the font name
Example Sans, are placeholders.

## Versions

- `format` is the major version of the folder layout and is `1`. A player rejects a format it does not know.
- The contract version is `contract` in `contract.json` and is `1`. A manifest states the contract it was written
  for in `requires.contract`; the schema accepts 1 only, and the validator in Umbra rejects a number higher than
  the player's.
- The contract only grows within a major Lux release. A new token, control, icon, slot or operation raises the
  version and the schema and contract change together in one pull request.

## Token contract

`tokens` lists the public semantic and component names and their DTCG types. Each entry in `tokenMetadata`
holds a description and stability. Component entries also carry the default semantic alias. The staged
[classic sources](../../themes/classic/tokens/) repeat these fields as standalone DTCG documents. The design
check compares their base metadata and default aliases with the contract. A theme owns its private primitives.

`dimensionRanges` gives inclusive bounds in logical pixels for each density. The `default` entry applies
to every public dimension without an explicit range. An omitted upper or lower bound leaves that end open.
`target.minimum` has its own lower bound for each density.

Each entry in `contrastPairs` names its foreground, background, optional backdrop and one role. Text requires
4.5 to 1, graphics require 3 to 1 and disabled controls are exempt. A `large_text` pair names the `fontSize`
and `fontWeight` tokens that determine whether it qualifies for 3 to 1 under ADR-0069.

A `media_text` pair is text on a translucent surface over the video. It takes no backdrop: the background is
composited over a black picture and over a white one, and the text needs 4.5 to 1 on both. Renderers draw
everything over the video with the dark scheme's colours, whichever scheme the viewer uses, so these pairs are
checked in the dark scheme only. A theme without a dark scheme is checked in each scheme it has.

## Checks

`python3 tools/design/check_theme_contract.py` runs in the design-token job whenever `design/`, `tools/design/`
or `themes/` changes. It fails when:

- the schema and the contract disagree about the format and contract versions, schemes, icons, route
  identifiers, placeable controls, layout classes, slots, regions and items, animation slots, properties and
  limits, filter operations, parameter ranges and limits, or themeable settings;
- a staged token disagrees with its contract name, type, description, stability or default alias;
- a contrast pair omits its role, repeats another pair or refers to tokens of the wrong type;
- a dimension range omits a density or gives its bounds in the wrong order;
- an authored token value or a theme asset appears under `design/`;
- the contract's icon list differs from `design/icons/icons.json`;
- an example manifest fails the schema or the cross-reference rules below;
- a case in [`tools/design/theme_contract_cases.json`](../../tools/design/theme_contract_cases.json) gives a
  different result from the one it records.

The cases each apply one change to an example manifest and record whether the result must be valid or invalid.
They cover versions, identity, fit, sizing and aspect ratio, route controls, settings, icons, animations, fonts,
filter stacks and layouts. The checker validates with the standard-library validator in
`tools/design/json_schema.py`, which supports the keywords this schema uses and refuses any other.

Two rules need more than the schema, because they compare one member with another. The checker applies them to
every manifest and case, and the validator in `umbra::theme` repeats them:

- **Layout defaults.** `layoutDefaults` names one layout for every class that some layout serves. A missing
  class, a class no layout serves, an unknown layout, or a layout whose `classes` omit the class is rejected.
- **Ambient filter.** When `ui.video.fill.filter` names a stack, in `settings` or in an option overlay, the stack
  must exist and must pass `#/$defs/ambientFilterStack`.

## Colour vectors

[`tools/design/fixtures/colour-vectors.json`](../../tools/design/fixtures/colour-vectors.json) is the one list of
colour inputs and expected outputs that every implementation of the colour rules in ADR-0069 must reproduce. It
holds three sections:

- `colours`: DTCG colours (OKLCH, Display P3 and sRGB) with the sRGB, Display P3 and Rec. 2020 channels the
  rules produce, including the lightness endpoints and both sides of the 0.000075 gamut boundary tolerance;
- `rounding`: encoded channels that sit exactly on a tie at the fifth decimal place, with the ties-to-even result;
- `contrast`: foreground and background pairs with the ratio in each palette and the tolerance to compare it
  with, including the ADR-0069 override (4.556, 4.554 and 4.451), plus the sRGB channels a preview reads.

Three tests read the file. `umbra_theme_unittests` (`colour_test.cc`) checks the resolver, `test_colour_vectors.py`
checks the Python generator, and `playground-theme.test.mjs` checks the contrast arithmetic of the playground
preview, which only ever works in sRGB. A change to the rounding mode, a transfer function or the gamut search
fails at least one of them.

`tools/design/colour_vectors.py` writes the file from the generator's gamut mapping and `--check` confirms it is
current. It applies the power-of-2.4 transfer for Rec. 2020 that ADR-0069 requires for the palettes. The
generator's token outputs keep the ITU-R BT.2020 curve for authored Rec. 2020 colours, as ADR-0068 decides, so
the module swaps the transfer only while it builds the vectors.

## Themeable settings

A theme's `settings` section may set only the keys in the `themeable` table of the contract, and must set every
key marked `required`. The `fit`, `sizing` and `aspectRatio` members set `ui.video.fit`, `ui.size.mode` and
`ui.size.aspect_ratio`, which `settings` may not repeat and an option overlay may set. The keys about trust,
`ui.theme.signature`, `ui.theme.publishers`, `ui.theme.trust.update_url` and `ui.theme.trust.max_age_days`, are
never themeable. The settings validator and generator check every registered key against the contract. A key
outside the two allow lists defaults to `no`. A named manifest member maps to an `optional` setting because
the manifest may omit it. Feature issues register their own keys, and the check applies when each key lands.
The three dynamic sizing settings are optional. The ratio bounds accept an empty string for an unbounded
ratio, and `ui.size.dynamic.follow_ads` accepts a boolean.

The schema checks the shape of each default and filter stack. A stack is either one to eight built-ins, with
blur allowed only at the head, or one registered effect whose fallback follows the built-in grammar.
The remaining rules that need the contract are in ADR-0069 and belong to the validator
in `umbra::theme`: that every semantic token is present, that each layout places each of
its declared slots and its rest slot exactly once, that every name a section refers to exists, and that the resolved contrast pairs meet the threshold of
their role in each output gamut. The same holds for the newer sections: that an animation's targets belong to its
slot, that morph sources have matching topology, that keyframe offsets rise from 0 to 1, that a transition's
delay and duration total at most 2000 ms, that a target drawn at the end of a transition ends at rest, that no
animation flashes more than three times in a second, that a loop's colour keyframes keep their contrast, that a
theme has at most four font faces in total, that every font passes the sanitiser and its limits, and that a
`fontFamily` token ends with `system`. A missing replaceable icon uses embedded artwork with a warning. The strict
check requires official themes to supply it. An option overlay may set
`ui.video.fit`, `ui.size.mode` and `ui.size.aspect_ratio`; only the manifest's own `settings` may not repeat
them. Harbour deliberately serves mobile with both `edge` and `hybrid`. Reversing those two keys or packing
the folder must still select `hybrid` for an empty mobile override.

| Filter example | Expected result |
|----------------|-----------------|
| Blur followed by seven pointwise operations | Accept at the eight-operation limit |
| One effect with that list as its fallback | Accept with or without a registration |
| Harbour's `ambient` stack used directly or as an effect fallback | Accept for ambient fill and glass |
| Harbour's `frost` or `frost_refracted` selected as the ambient filter | Reject both selections. Their 24 logical pixel blur is valid only for glass |
| Tint then blur, two blurs, or either sequence inside a fallback | Reject because a blur can occur only at the head |
| An effect beside any other operation, including a second effect | Reject because substitution replaces a whole stack |
| An empty fallback, a ninth built-in or an effect inside a fallback | Reject |

[Theming, video sizing and filters](../../docs/research/theming-sizing-and-filters.md) maps each variant of the maintainer's
prototype to the manifest that expresses it.

The schema accepts all three manifests. The table gives examples of changes to a manifest and their expected results.

| Case | Expected result |
|------|-----------------|
| Either route ID as an icon, decoration or path or clip source | Reject |
| A route style with tint and size token references, as in Slate | Accept. The resolver checks colour and dimension types |
| A route style with artwork, an animation or an unknown route ID | Reject |
| Either component of `aspectRatio` greater than 10000 | Reject |
| No `icons` section, or an empty one | Accept; the contract's default icon set fills in, with warnings |
| No `fit`, `sizing` or `aspectRatio`, no `fonts`, or no `animations` | Accept; the defaults apply and nothing animates |
| `fit`, `sizing` or `aspectRatio` outside its values, or its settings key repeated in `settings` | Reject |
| A pre-release version such as `1.0.0-rc.1` | Accept |
| A version with build metadata or a leading zero | Reject |
| A slot outside the contract, or a preset name where an animation belongs | Reject: there are no presets |
| A transition over 2000 ms, a loop under 250 ms, or a direction on a transition | Reject |
| One keyframe, seventeen keyframes or seventeen tracks | Reject |
| A value outside its property's bound, a path string in place of an icon name, or a colour that is not a token | Reject |
| A raster property such as a blur or a channel offset, an expression, or an unknown track member | Reject |
| An easing by CSS name, a Bézier abscissa outside 0 to 1, or a spring without damping | Reject |
| A Bézier curve that overshoots, or a morph between `from` and `to` | Accept |
| A reduced variant that moves, lasts over 200 ms, or loops faster than 1000 ms | Reject |
| A font without a licence or a licence file, with another file type, an address or a path that leaves the folder | Reject |
| Five faces in a family, three families, a family keyed `inherit` or `system`, or a weight over 1000 | Reject |
