# Theme format

Regenerate this reference with `python3 tools/design/generate_theme_reference.py`.

A theme folder has a `theme.json` manifest and the assets it references. This page lists the
manifest rules and the contract vocabulary. The [theme folder decision](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md)
defines how Lux resolves a theme. The [sizing and filters decision](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md)
defines how fit, fill, and filter stacks affect rendering.

The generator reads the [theme schema](../../design/contract/theme.schema.json) and the
[theme contract](../../design/contract/contract.json).

## Manifest members

Locations use JSON Schema paths. `properties` names actual object members and `items`
describes array entries. Numbered locations under `allOf`, `anyOf`, `oneOf` and
`prefixItems` identify the corresponding schema branches or tuple entries. Limits apply
at the location where they appear.

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | The `theme.json` manifest at the root of a Lux theme folder follows format 1 and contract 1. ADR-0069 and ADR-0070 define the format. The `contract.json` file lists the vocabulary this schema repeats. | `$schema` `"https://json-schema.org/draft/2020-12/schema"`<br>`$id` `"https://lux.cat/schemas/theme/1/theme.schema.json"`<br>`title` `"Lux theme manifest"`<br>`type` `"object"`<br>`additionalProperties` `false`<br>`required` `["format", "id", "name", "version", "requires", "schemes", "tokens", "layouts", "layoutDefaults", "settings"]` |
| `#/properties/$schema` |  | `type` `"string"` |
| `#/properties/format` | Major version of the theme format. A player rejects a format it does not know. | Required<br>`const` `1` |
| `#/properties/id` | Reverse-DNS identifier, unique among the themes a player holds. It never changes for the life of a theme. | Required<br>`type` `"string"`<br>`pattern` `"^[a-z][a-z0-9]*(\\.[a-z][a-z0-9_]*){2,7}$"`<br>`maxLength` `128` |
| `#/properties/name` |  | Required<br>`type` `"string"`<br>`minLength` `1`<br>`maxLength` `64` |
| `#/properties/version` | Semantic Versioning 2.0.0 version of the theme, without build metadata. Each released version is signed separately. | Required<br>`type` `"string"`<br>`pattern` `"^(0\|[1-9][0-9]*)\\.(0\|[1-9][0-9]*)\\.(0\|[1-9][0-9]*)(-(0\|[1-9][0-9]*\|[0-9]*[a-zA-Z-][0-9a-zA-Z-]*)(\\.(0\|[1-9][0-9]*\|[0-9]*[a-zA-Z-][0-9a-zA-Z-]*))*)?$"`<br>`maxLength` `64` |
| `#/properties/description` |  | `type` `"string"`<br>`maxLength` `512` |
| `#/properties/authors` |  | `type` `"array"`<br>`maxItems` `16` |
| `#/properties/authors/items` |  | `type` `"string"`<br>`minLength` `1`<br>`maxLength` `128` |
| `#/properties/licence` | SPDX licence expression for the folder's contents. | `type` `"string"`<br>`maxLength` `128` |
| `#/properties/requires` |  | Required<br>`type` `"object"`<br>`additionalProperties` `false`<br>`required` `["contract"]` |
| `#/properties/requires/properties/contract` | Version of the theme contract (token names, icon names, control identifiers and themeable settings) the theme was written against. | Required<br>`type` `"integer"`<br>`minimum` `1`<br>`maximum` `1` |
| `#/properties/schemes` | Colour schemes the theme provides. The first is its default. | Required<br>`type` `"array"`<br>`minItems` `1`<br>`maxItems` `2`<br>`uniqueItems` `true` |
| `#/properties/schemes/items` |  | `enum` `["dark", "light"]` |
| `#/properties/fit` | How the picture sits in the player box. The theme layer's value of ui.video.fit. | `enum` `["contain", "cover", "stretch"]`<br>`default` `"contain"` |
| `#/properties/sizing` | Whether the preferred aspect ratio is configured or follows the picture. The theme layer's value of ui.size.mode. | `enum` `["fixed", "dynamic"]`<br>`default` `"fixed"` |
| `#/properties/aspectRatio` | The preferred ratio in fixed sizing and the placeholder in dynamic sizing. The theme layer's value of ui.size.aspect_ratio. | [`aspectRatio`](#definition-aspectratio)<br>`default` `"16:9"` |
| `#/properties/tokens` |  | Required<br>[`tokenSources`](#definition-tokensources) |
| `#/properties/options` | Options the theme reads. The app supplies values through ui.theme.options. | `type` `"object"`<br>`maxProperties` `16` |
| `#/properties/options/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/options/additionalProperties` |  | [`option`](#definition-option) |
| `#/properties/icons` | One SVG for each replaceable icon the theme draws. The embedded Lux artwork supplies omitted icons with a warning. The platform supplies airplay and cast. | `type` `"object"`<br>`maxProperties` `256` |
| `#/properties/icons/propertyNames` |  | [`iconName`](#definition-iconname) |
| `#/properties/icons/additionalProperties` |  | [`svgPath`](#definition-svgpath) |
| `#/properties/routeControls` | Optional token references for the platform route buttons. Omitted properties use platform defaults. | `type` `"object"` |
| `#/properties/routeControls/propertyNames` |  | [`routeId`](#definition-routeid) |
| `#/properties/routeControls/additionalProperties` |  | `type` `"object"`<br>`additionalProperties` `false` |
| `#/properties/routeControls/additionalProperties/properties/tint` |  | [`tokenReference`](#definition-tokenreference) |
| `#/properties/routeControls/additionalProperties/properties/activeTint` |  | [`tokenReference`](#definition-tokenreference) |
| `#/properties/routeControls/additionalProperties/properties/size` |  | [`tokenReference`](#definition-tokenreference) |
| `#/properties/decorations` |  | `type` `"object"`<br>`maxProperties` `32` |
| `#/properties/decorations/propertyNames` |  | [`themeAssetName`](#definition-themeassetname) |
| `#/properties/decorations/additionalProperties` |  | [`svgPath`](#definition-svgpath) |
| `#/properties/fonts` | Font families the theme bundles, with at most four faces in total. A `fontFamily` token can use a bundled family key or `inherit`, and must end with `system`. | `type` `"object"`<br>`maxProperties` `2` |
| `#/properties/fonts/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/fonts/propertyNames/not` |  | `enum` `["inherit", "system"]` |
| `#/properties/fonts/additionalProperties` |  | [`font`](#definition-font) |
| `#/properties/animations` | One animation for each slot the theme animates. An absent slot plays nothing. | `type` `"object"`<br>`additionalProperties` `false` |
| `#/properties/animations/properties/controls.show` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/controls.hide` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/loading` |  | [`loop`](#definition-loop) |
| `#/properties/animations/properties/buffering` |  | [`loop`](#definition-loop) |
| `#/properties/animations/properties/playPause` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/volume` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/captionsToggle` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/fullscreenToggle` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/seek` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/scrub` |  | [`transition`](#definition-transition) |
| `#/properties/animations/properties/error` |  | [`transition`](#definition-transition) |
| `#/properties/filters` | Named filter stacks. Surfaces and the ambient fill refer to them by name. | `type` `"object"`<br>`maxProperties` `16` |
| `#/properties/filters/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/filters/additionalProperties` |  | [`filterStack`](#definition-filterstack) |
| `#/properties/surfaces` |  | `type` `"object"`<br>`maxProperties` `16` |
| `#/properties/surfaces/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/surfaces/additionalProperties` |  | [`surface`](#definition-surface) |
| `#/properties/layoutDefaults` | One named default for each class served by layouts. The resolver checks coverage and membership. | Required<br>`type` `"object"`<br>`minProperties` `1` |
| `#/properties/layoutDefaults/propertyNames` |  | `enum` `["desktop", "mobile", "tv"]` |
| `#/properties/layoutDefaults/additionalProperties` |  | [`name`](#definition-name) |
| `#/properties/layouts` | Named layouts. The ui.layout.* settings choose one for each layout class. | Required<br>`type` `"object"`<br>`minProperties` `1`<br>`maxProperties` `12` |
| `#/properties/layouts/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/layouts/additionalProperties` |  | [`layout`](#definition-layout) |
| `#/properties/settings` | Values for the theme layer of the settings registry. Only themeable keys are accepted, and fit, sizing and aspectRatio set the other three themeable keys. | Required<br>`type` `"object"`<br>`maxProperties` `128`<br>`required` `["ui.progress.rest", "ui.progress.wake", "ui.progress.knob", "ui.progress.segments", "ui.progress.preview", "ui.time.mode", "ui.video.fill.mode", "ui.video.fill.color"]` |
| `#/properties/settings/propertyNames` |  | [`themeableSetting`](#definition-themeablesetting) |
| `#/properties/settings/allOf/0` |  | [`typedSettings`](#definition-typedsettings) |
| `#/properties/settings/additionalProperties` |  | [`settingValue`](#definition-settingvalue) |
| `#/properties/preview` |  | [`svgPath`](#definition-svgpath) |

## Reusable schema definitions

### Definition `name`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"string"`<br>`pattern` `"^[a-z][a-z0-9_]{0,31}$"` |

### Definition `aspectRatio`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"string"`<br>`pattern` `"^([1-9][0-9]{0,3}\|10000):([1-9][0-9]{0,3}\|10000)(?![\\s\\S])"` |

### Definition `routeId`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["airplay", "cast"]` |

### Definition `iconName`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["captions", "dot", "error", "fullscreen_enter", "fullscreen_exit", "open_external", "pause", "pip", "play", "seek", "seek_back", "seek_forward", "settings", "skip_ad", "spinner", "volume_low", "volume_off", "volume_on"]` |

### Definition `memberSetting`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["ui.video.fit", "ui.size.mode", "ui.size.aspect_ratio"]` |

### Definition `themeableSetting`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["ui.controls.auto_hide_ms", "ui.controls.idle", "ui.layout.desktop", "ui.layout.mobile", "ui.layout.tv", "ui.progress.knob", "ui.progress.preview", "ui.progress.proximity_px", "ui.progress.rest", "ui.progress.segments", "ui.progress.wake", "ui.size.dynamic.follow_ads", "ui.size.dynamic.max_aspect_ratio", "ui.size.dynamic.min_aspect_ratio", "ui.surface.glass.enabled", "ui.time.mode", "ui.time.toggle", "ui.video.fill.color", "ui.video.fill.filter", "ui.video.fill.mode"]` |

### Definition `themeAssetName`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | [`name`](#definition-name) |
| `#/not` |  | [`routeId`](#definition-routeid) |

### Definition `relativePath`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | A path inside the theme folder: forward slashes, no empty, dot or dot-dot segments, no leading slash. | `type` `"string"`<br>`pattern` `"^[a-z0-9_-]+(/[a-z0-9_-]+)*\\.[a-z0-9.]+$"`<br>`maxLength` `128` |

### Definition `svgPath`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/allOf/0` |  | [`relativePath`](#definition-relativepath) |
| `#/allOf/1` |  | `pattern` `"\\.svg$"` |

### Definition `fontPath`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/allOf/0` |  | [`relativePath`](#definition-relativepath) |
| `#/allOf/1` |  | `pattern` `"\\.(woff2\|otf\|ttf)$"` |

### Definition `textPath`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/allOf/0` |  | [`relativePath`](#definition-relativepath) |
| `#/allOf/1` |  | `pattern` `"\\.(txt\|md)$"` |

### Definition `font`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | A bundled family. Every face passes the OpenType Sanitizer and the limits of ADR-0069 before a text stack sees it. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["family", "licence", "licenceFile", "faces"]` |
| `#/properties/family` |  | Required<br>`type` `"string"`<br>`minLength` `1`<br>`maxLength` `64` |
| `#/properties/licence` | SPDX licence expression of the font, for example OFL-1.1. | Required<br>`type` `"string"`<br>`minLength` `1`<br>`maxLength` `128` |
| `#/properties/licenceFile` |  | Required<br>[`textPath`](#definition-textpath) |
| `#/properties/unicodeRanges` | Ranges the packer subsets each face to. The default is Basic Latin, Latin-1 Supplement and General Punctuation. | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `32`<br>`uniqueItems` `true` |
| `#/properties/unicodeRanges/items` |  | `type` `"string"`<br>`pattern` `"^U\\+[0-9A-F]{4,6}(-[0-9A-F]{4,6})?$"` |
| `#/properties/features` | OpenType layout features the packer keeps. tnum is always kept. | `type` `"array"`<br>`maxItems` `16`<br>`uniqueItems` `true` |
| `#/properties/features/items` |  | `type` `"string"`<br>`pattern` `"^[a-z0-9]{4}$"` |
| `#/properties/faces` |  | Required<br>`type` `"array"`<br>`minItems` `1`<br>`maxItems` `4` |
| `#/properties/faces/items` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["file"]` |
| `#/properties/faces/items/properties/file` |  | Required<br>[`fontPath`](#definition-fontpath) |
| `#/properties/faces/items/properties/weight` | One weight, or the lowest and highest weight of a variable face. |  |
| `#/properties/faces/items/properties/weight/oneOf/0` |  | [`fontWeight`](#definition-fontweight) |
| `#/properties/faces/items/properties/weight/oneOf/1` |  | `type` `"array"`<br>`minItems` `2`<br>`maxItems` `2` |
| `#/properties/faces/items/properties/weight/oneOf/1/items` |  | [`fontWeight`](#definition-fontweight) |
| `#/properties/faces/items/properties/style` |  | `enum` `["normal", "italic"]` |

### Definition `fontWeight`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"integer"`<br>`minimum` `1`<br>`maximum` `1000` |

### Definition `transition`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | An animation that plays once between two states. Its delay and duration total at most 2000 ms, which the validator checks. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["duration_ms", "tracks"]` |
| `#/properties/duration_ms` |  | Required<br>`type` `"integer"`<br>`minimum` `1`<br>`maximum` `2000` |
| `#/properties/delay_ms` |  | `type` `"integer"`<br>`minimum` `0`<br>`maximum` `1000` |
| `#/properties/tracks` |  | Required<br>[`trackList`](#definition-tracklist) |
| `#/properties/reduced` |  | [`reducedTransition`](#definition-reducedtransition) |

### Definition `loop`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | An animation that repeats while a state holds. duration_ms is one pass. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["duration_ms", "tracks"]` |
| `#/properties/duration_ms` |  | Required<br>`type` `"integer"`<br>`minimum` `250`<br>`maximum` `10000` |
| `#/properties/direction` |  | `enum` `["normal", "alternate"]` |
| `#/properties/tracks` |  | Required<br>[`trackList`](#definition-tracklist) |
| `#/properties/reduced` |  | [`reducedLoop`](#definition-reducedloop) |

### Definition `reducedTransition`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | What the slot plays under reduced motion: colour and opacity only, for at most 200 ms. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["duration_ms", "tracks"]` |
| `#/properties/duration_ms` |  | Required<br>`type` `"integer"`<br>`minimum` `1`<br>`maximum` `200` |
| `#/properties/tracks` |  | Required<br>[`reducedTrackList`](#definition-reducedtracklist) |

### Definition `reducedLoop`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | What the slot plays under reduced motion: colour and opacity only, with a period of at least 1000 ms. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["duration_ms", "tracks"]` |
| `#/properties/duration_ms` |  | Required<br>`type` `"integer"`<br>`minimum` `1000`<br>`maximum` `10000` |
| `#/properties/direction` |  | `enum` `["normal", "alternate"]` |
| `#/properties/tracks` |  | Required<br>[`reducedTrackList`](#definition-reducedtracklist) |

### Definition `trackList`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `16` |
| `#/items` |  | [`track`](#definition-track) |

### Definition `reducedTrackList`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `16` |
| `#/items` |  | [`track`](#definition-track) |
| `#/items/properties/property` |  | `enum` `["opacity", "fill", "stroke", "stop_color"]` |

### Definition `target`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | A target the slot can animate, such as `icon`, `icon.<part>`, `decoration.<name>`, `region.<name>`, `items`, `knob`, `track`, or `preview`. | `type` `"string"`<br>`pattern` `"^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*){0,2}$"`<br>`maxLength` `96` |

### Definition `easing`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | `const` `"linear"` |
| `#/oneOf/1` |  | [`tokenReference`](#definition-tokenreference) |
| `#/oneOf/2` | A cubic Bézier curve: x1, y1, x2, y2. | `type` `"array"`<br>`minItems` `4`<br>`maxItems` `4` |
| `#/oneOf/2/prefixItems/0` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/2/prefixItems/1` |  | `type` `"number"`<br>`minimum` `-1`<br>`maximum` `2` |
| `#/oneOf/2/prefixItems/2` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/2/prefixItems/3` |  | `type` `"number"`<br>`minimum` `-1`<br>`maximum` `2` |
| `#/oneOf/3` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["spring"]` |
| `#/oneOf/3/properties/spring` |  | Required<br>`type` `"object"`<br>`additionalProperties` `false`<br>`required` `["stiffness", "damping"]` |
| `#/oneOf/3/properties/spring/properties/stiffness` |  | Required<br>`type` `"number"`<br>`minimum` `1`<br>`maximum` `1000` |
| `#/oneOf/3/properties/spring/properties/damping` |  | Required<br>`type` `"number"`<br>`minimum` `1`<br>`maximum` `100` |
| `#/oneOf/3/properties/spring/properties/mass` |  | `type` `"number"`<br>`minimum` `0.1`<br>`maximum` `10` |

### Definition `pair`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"array"`<br>`minItems` `2`<br>`maxItems` `2` |
| `#/items` |  | `type` `"number"` |

### Definition `track`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | One property of one target through 2 to 16 keyframes. Offsets rise from 0 to 1, which the validator checks. In path and clip keyframes the names from and to stand for the outgoing and incoming icon. | `type` `"object"`<br>`required` `["target", "property", "keyframes"]`<br>`unevaluatedProperties` `false` |
| `#/properties/target` |  | Required<br>[`target`](#definition-target) |
| `#/properties/property` |  | Required<br>`enum` `["opacity", "translate", "scale", "rotate", "path", "trim", "dash_offset", "clip", "fill", "stroke", "stop_color", "stop_offset"]` |
| `#/properties/origin` | Centre of scale and rotate, as fractions of the target's box. The default is the centre. | [`pair`](#definition-pair) |
| `#/properties/origin/items` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/properties/stop` | Index of the gradient stop, for `stop_color` and `stop_offset`. | `type` `"integer"`<br>`minimum` `0`<br>`maximum` `7` |
| `#/properties/stagger_ms` | Target n starts n times this later, up to 400 ms. | `type` `"integer"`<br>`minimum` `0`<br>`maximum` `200` |
| `#/properties/keyframes` |  | Required<br>`type` `"array"`<br>`minItems` `2`<br>`maxItems` `16` |
| `#/properties/keyframes/items` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["at", "value"]` |
| `#/properties/keyframes/items/properties/at` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/properties/keyframes/items/properties/value` |  | Required |
| `#/properties/keyframes/items/properties/easing` |  | [`easing`](#definition-easing) |
| `#/oneOf/0` |  |  |
| `#/oneOf/0/properties/property` |  | `const` `"opacity"` |
| `#/oneOf/0/properties/keyframes` |  |  |
| `#/oneOf/0/properties/keyframes/items` |  |  |
| `#/oneOf/0/properties/keyframes/items/properties/value` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/1` |  |  |
| `#/oneOf/1/properties/property` |  | `const` `"translate"` |
| `#/oneOf/1/properties/keyframes` |  |  |
| `#/oneOf/1/properties/keyframes/items` |  |  |
| `#/oneOf/1/properties/keyframes/items/properties/value` |  | [`pair`](#definition-pair) |
| `#/oneOf/1/properties/keyframes/items/properties/value/items` |  | `type` `"number"`<br>`minimum` `-2`<br>`maximum` `2` |
| `#/oneOf/2` |  |  |
| `#/oneOf/2/properties/property` |  | `const` `"scale"` |
| `#/oneOf/2/properties/keyframes` |  |  |
| `#/oneOf/2/properties/keyframes/items` |  |  |
| `#/oneOf/2/properties/keyframes/items/properties/value` |  | [`pair`](#definition-pair) |
| `#/oneOf/2/properties/keyframes/items/properties/value/items` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `4` |
| `#/oneOf/3` |  |  |
| `#/oneOf/3/properties/property` |  | `const` `"rotate"` |
| `#/oneOf/3/properties/keyframes` |  |  |
| `#/oneOf/3/properties/keyframes/items` |  |  |
| `#/oneOf/3/properties/keyframes/items/properties/value` |  | `type` `"number"`<br>`minimum` `-1080`<br>`maximum` `1080` |
| `#/oneOf/4` |  |  |
| `#/oneOf/4/properties/property` |  | `enum` `["path", "clip"]` |
| `#/oneOf/4/properties/keyframes` |  |  |
| `#/oneOf/4/properties/keyframes/items` |  |  |
| `#/oneOf/4/properties/keyframes/items/properties/value` |  | [`themeAssetName`](#definition-themeassetname) |
| `#/oneOf/5` |  |  |
| `#/oneOf/5/properties/property` |  | `const` `"trim"` |
| `#/oneOf/5/properties/keyframes` |  |  |
| `#/oneOf/5/properties/keyframes/items` |  |  |
| `#/oneOf/5/properties/keyframes/items/properties/value` |  | [`pair`](#definition-pair) |
| `#/oneOf/5/properties/keyframes/items/properties/value/items` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/6` |  |  |
| `#/oneOf/6/properties/property` |  | `const` `"dash_offset"` |
| `#/oneOf/6/properties/keyframes` |  |  |
| `#/oneOf/6/properties/keyframes/items` |  |  |
| `#/oneOf/6/properties/keyframes/items/properties/value` |  | `type` `"number"`<br>`minimum` `-1000`<br>`maximum` `1000` |
| `#/oneOf/7` |  |  |
| `#/oneOf/7/properties/property` |  | `enum` `["fill", "stroke"]` |
| `#/oneOf/7/properties/keyframes` |  |  |
| `#/oneOf/7/properties/keyframes/items` |  |  |
| `#/oneOf/7/properties/keyframes/items/properties/value` |  | [`tokenReference`](#definition-tokenreference) |
| `#/oneOf/8` |  | `required` `["stop"]` |
| `#/oneOf/8/properties/property` |  | `const` `"stop_color"` |
| `#/oneOf/8/properties/keyframes` |  |  |
| `#/oneOf/8/properties/keyframes/items` |  |  |
| `#/oneOf/8/properties/keyframes/items/properties/value` |  | [`tokenReference`](#definition-tokenreference) |
| `#/oneOf/9` |  | `required` `["stop"]` |
| `#/oneOf/9/properties/property` |  | `const` `"stop_offset"` |
| `#/oneOf/9/properties/keyframes` |  |  |
| `#/oneOf/9/properties/keyframes/items` |  |  |
| `#/oneOf/9/properties/keyframes/items/properties/value` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |

### Definition `tokenPath`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/allOf/0` |  | [`relativePath`](#definition-relativepath) |
| `#/allOf/1` |  | `pattern` `"\\.tokens\\.json$"` |

### Definition `tokenPathList`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `8` |
| `#/items` |  | [`tokenPath`](#definition-tokenpath) |

### Definition `tokenSources`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | DTCG 2025.10 token files. Colours are authored in OKLCH unless a token names another colour space. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["base"]` |
| `#/properties/base` |  | Required<br>[`tokenPathList`](#definition-tokenpathlist) |
| `#/properties/contexts` |  | `type` `"object"`<br>`additionalProperties` `false` |
| `#/properties/contexts/properties/scheme` |  | [`contextSources`](#definition-contextsources) |
| `#/properties/contexts/properties/scheme/propertyNames` |  | `enum` `["dark", "light"]` |
| `#/properties/contexts/properties/contrast` |  | [`contextSources`](#definition-contextsources) |
| `#/properties/contexts/properties/contrast/propertyNames` |  | `enum` `["high"]` |
| `#/properties/contexts/properties/density` |  | [`contextSources`](#definition-contextsources) |
| `#/properties/contexts/properties/density/propertyNames` |  | `enum` `["phone", "tablet", "desktop", "tv"]` |
| `#/properties/contexts/properties/motion` |  | [`contextSources`](#definition-contextsources) |
| `#/properties/contexts/properties/motion/propertyNames` |  | `enum` `["reduced"]` |
| `#/properties/contexts/properties/dynamic-range` |  | [`contextSources`](#definition-contextsources) |
| `#/properties/contexts/properties/dynamic-range/propertyNames` |  | `enum` `["hdr"]` |

### Definition `contextSources`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"object"` |
| `#/additionalProperties` |  | [`tokenPathList`](#definition-tokenpathlist) |

### Definition `option`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["values", "default"]` |
| `#/properties/description` |  | `type` `"string"`<br>`maxLength` `256` |
| `#/properties/values` |  | Required<br>`type` `"array"`<br>`minItems` `2`<br>`maxItems` `16`<br>`uniqueItems` `true` |
| `#/properties/values/items` |  | [`name`](#definition-name) |
| `#/properties/default` |  | Required<br>[`name`](#definition-name) |
| `#/properties/tokens` | Token files applied over the base while the option has the given value. | `type` `"object"` |
| `#/properties/tokens/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/tokens/additionalProperties` |  | [`tokenPathList`](#definition-tokenpathlist) |
| `#/properties/settings` | Theme-layer settings applied while the option has the given value. | `type` `"object"` |
| `#/properties/settings/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/settings/additionalProperties` |  | `type` `"object"` |
| `#/properties/settings/additionalProperties/propertyNames` |  |  |
| `#/properties/settings/additionalProperties/propertyNames/anyOf/0` |  | [`themeableSetting`](#definition-themeablesetting) |
| `#/properties/settings/additionalProperties/propertyNames/anyOf/1` |  | [`memberSetting`](#definition-membersetting) |
| `#/properties/settings/additionalProperties/allOf/0` |  | [`typedSettings`](#definition-typedsettings) |
| `#/properties/settings/additionalProperties/additionalProperties` |  | [`settingValue`](#definition-settingvalue) |

### Definition `typedSettings`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/properties/ui.size.mode` |  | `$ref` `"#/properties/sizing"` |
| `#/properties/ui.size.aspect_ratio` |  | [`aspectRatio`](#definition-aspectratio) |
| `#/properties/ui.size.dynamic.follow_ads` |  | `type` `"boolean"` |
| `#/properties/ui.size.dynamic.max_aspect_ratio` |  |  |
| `#/properties/ui.size.dynamic.max_aspect_ratio/anyOf/0` |  | `const` `""` |
| `#/properties/ui.size.dynamic.max_aspect_ratio/anyOf/1` |  | [`aspectRatio`](#definition-aspectratio) |
| `#/properties/ui.size.dynamic.min_aspect_ratio` |  |  |
| `#/properties/ui.size.dynamic.min_aspect_ratio/anyOf/0` |  | `const` `""` |
| `#/properties/ui.size.dynamic.min_aspect_ratio/anyOf/1` |  | [`aspectRatio`](#definition-aspectratio) |
| `#/properties/ui.video.fit` |  | `$ref` `"#/properties/fit"` |
| `#/properties/ui.video.fill.mode` |  | `enum` `["solid", "ambient"]` |
| `#/properties/ui.video.fill.color` |  | `type` `"string"` |
| `#/properties/ui.video.fill.filter` |  | `type` `"string"` |

### Definition `settingValue`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | `type` `"boolean"` |
| `#/oneOf/1` |  | `type` `"number"` |
| `#/oneOf/2` |  | `type` `"string"`<br>`maxLength` `256` |
| `#/oneOf/3` |  | `type` `"array"`<br>`maxItems` `64` |
| `#/oneOf/3/items` |  | `type` `"string"`<br>`maxLength` `64` |

### Definition `tokenReference`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | A DTCG alias to a semantic or component token. | `type` `"string"`<br>`pattern` `"^\\{[a-z][a-z0-9_]*(\\.[a-z0-9_]+)+\\}$"` |

### Definition `colour`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | [`tokenReference`](#definition-tokenreference) |
| `#/oneOf/1` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["colorSpace", "components"]` |
| `#/oneOf/1/properties/colorSpace` |  | Required<br>`enum` `["oklch", "srgb", "display-p3"]` |
| `#/oneOf/1/properties/components` |  | Required<br>`type` `"array"`<br>`minItems` `3`<br>`maxItems` `3` |
| `#/oneOf/1/properties/components/items` |  | `type` `"number"` |
| `#/oneOf/1/properties/alpha` |  | `type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |

### Definition `filterStack`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | [`builtInOperationList`](#definition-builtinoperationlist) |
| `#/oneOf/1` |  | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `1` |
| `#/oneOf/1/items` |  | [`registeredEffect`](#definition-registeredeffect) |

### Definition `ambientFilterStack`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | Apply to the named stack after resolving ui.video.fill.filter. A blur on this target uses a percentage of the shorter box side. | [`filterStack`](#definition-filterstack)<br>`type` `"array"` |
| `#/items` |  | `type` `"object"` |
| `#/items/not` |  | `required` `["radius_px"]` |
| `#/items/properties/fallback` |  | `type` `"array"` |
| `#/items/properties/fallback/items` |  | `type` `"object"` |
| `#/items/properties/fallback/items/not` |  | `required` `["radius_px"]` |

### Definition `builtInOperationList`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | Up to eight operations with blur allowed only in the first position. | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `8` |
| `#/prefixItems/0` |  | [`builtInOperation`](#definition-builtinoperation) |
| `#/items` |  | [`builtInOperation`](#definition-builtinoperation) |
| `#/items/properties/op` |  |  |
| `#/items/properties/op/not` |  | `const` `"blur"` |

### Definition `builtInOperation`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "radius_px"]` |
| `#/oneOf/0/properties/op` |  | Required<br>`const` `"blur"` |
| `#/oneOf/0/properties/radius_px` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `64` |
| `#/oneOf/1` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "radius_percent"]` |
| `#/oneOf/1/properties/op` |  | Required<br>`const` `"blur"` |
| `#/oneOf/1/properties/radius_percent` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `25` |
| `#/oneOf/2` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "amount"]` |
| `#/oneOf/2/properties/op` |  | Required<br>`enum` `["brightness", "contrast"]` |
| `#/oneOf/2/properties/amount` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `2` |
| `#/oneOf/3` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "amount"]` |
| `#/oneOf/3/properties/op` |  | Required<br>`const` `"saturate"` |
| `#/oneOf/3/properties/amount` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `3` |
| `#/oneOf/4` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "color", "amount"]` |
| `#/oneOf/4/properties/op` |  | Required<br>`const` `"tint"` |
| `#/oneOf/4/properties/color` |  | Required<br>[`colour`](#definition-colour) |
| `#/oneOf/4/properties/amount` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/5` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "amount"]` |
| `#/oneOf/5/properties/op` |  | Required<br>`enum` `["vignette", "opacity"]` |
| `#/oneOf/5/properties/amount` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `1` |
| `#/oneOf/6` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "amount"]` |
| `#/oneOf/6/properties/op` |  | Required<br>`const` `"noise"` |
| `#/oneOf/6/properties/amount` |  | Required<br>`type` `"number"`<br>`minimum` `0`<br>`maximum` `0.2` |

### Definition `registeredEffect`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` | An effect the app registered with its renderer. The folder never carries shader code, so the fallback is what plays wherever the effect is not registered. | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["op", "name", "fallback"]` |
| `#/properties/op` |  | Required<br>`const` `"effect"` |
| `#/properties/name` |  | Required<br>`type` `"string"`<br>`pattern` `"^[a-z][a-z0-9]*(\\.[a-z][a-z0-9_]*){2,7}$"`<br>`maxLength` `128` |
| `#/properties/parameters` |  | `type` `"object"`<br>`maxProperties` `16` |
| `#/properties/parameters/propertyNames` |  | [`name`](#definition-name) |
| `#/properties/parameters/additionalProperties` |  | `type` `"number"` |
| `#/properties/fallback` |  | Required<br>[`builtInOperationList`](#definition-builtinoperationlist) |

### Definition `surface`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["kind"]` |
| `#/oneOf/0/properties/kind` |  | Required<br>`const` `"none"` |
| `#/oneOf/1` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["kind", "color"]` |
| `#/oneOf/1/properties/kind` |  | Required<br>`enum` `["solid", "scrim"]` |
| `#/oneOf/1/properties/color` |  | Required<br>[`colour`](#definition-colour) |
| `#/oneOf/1/properties/decoration` |  | [`name`](#definition-name) |
| `#/oneOf/2` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["kind", "filter", "tint", "fallback"]` |
| `#/oneOf/2/properties/kind` |  | Required<br>`const` `"glass"` |
| `#/oneOf/2/properties/filter` |  | Required<br>[`name`](#definition-name) |
| `#/oneOf/2/properties/tint` |  | Required<br>[`colour`](#definition-colour) |
| `#/oneOf/2/properties/fallback` |  | Required<br>[`colour`](#definition-colour) |
| `#/oneOf/2/properties/decoration` |  | [`name`](#definition-name) |

### Definition `layout`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["classes", "slots", "rest", "regions"]` |
| `#/properties/description` |  | `type` `"string"`<br>`maxLength` `256` |
| `#/properties/classes` | Layout classes of ADR-0028 this layout may serve. | Required<br>`type` `"array"`<br>`minItems` `1`<br>`uniqueItems` `true` |
| `#/properties/classes/items` |  | `enum` `["desktop", "mobile", "tv"]` |
| `#/properties/slots` | Built-in controls in each slot, in order. ui.controls.order and ui.controls.hidden still apply. | Required<br>`type` `"object"`<br>`additionalProperties` `false` |
| `#/properties/slots/properties/leading` |  | [`controlList`](#definition-controllist) |
| `#/properties/slots/properties/centre` |  | [`controlList`](#definition-controllist) |
| `#/properties/slots/properties/trailing` |  | [`controlList`](#definition-controllist) |
| `#/properties/slots/properties/top_leading` |  | [`controlList`](#definition-controllist) |
| `#/properties/slots/properties/top_trailing` |  | [`controlList`](#definition-controllist) |
| `#/properties/rest` | Slot that receives custom controls and built-in controls the layout does not list. | Required<br>[`slotName`](#definition-slotname) |
| `#/properties/regions` |  | Required<br>`type` `"object"`<br>`additionalProperties` `false`<br>`minProperties` `1` |
| `#/properties/regions/properties/top` |  | [`region`](#definition-region) |
| `#/properties/regions/properties/centre` |  | [`region`](#definition-region) |
| `#/properties/regions/properties/bottom` |  | [`region`](#definition-region) |
| `#/properties/regions/properties/edge` |  | [`region`](#definition-region) |

### Definition `slotName`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["leading", "centre", "trailing", "top_leading", "top_trailing"]` |

### Definition `controlList`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"array"`<br>`maxItems` `32`<br>`uniqueItems` `true` |
| `#/items` |  | [`controlName`](#definition-controlname) |

### Definition `controlName`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `enum` `["play_pause", "mute", "volume", "settings", "fullscreen", "live"]` |

### Definition `region`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["rows"]` |
| `#/properties/surface` |  | [`name`](#definition-name) |
| `#/properties/rows` |  | Required<br>`type` `"array"`<br>`minItems` `1`<br>`maxItems` `3` |
| `#/properties/rows/items` |  | `type` `"array"`<br>`minItems` `1`<br>`maxItems` `8` |
| `#/properties/rows/items/items` |  | [`item`](#definition-item) |

### Definition `item`

| Location | Description | Constraints |
| --- | --- | --- |
| `#` |  |  |
| `#/oneOf/0` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["item"]` |
| `#/oneOf/0/properties/item` |  | Required<br>`enum` `["progress", "spacer"]` |
| `#/oneOf/0/properties/grow` |  | `type` `"boolean"` |
| `#/oneOf/1` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["item"]` |
| `#/oneOf/1/properties/item` |  | Required<br>`enum` `["time_primary", "time_secondary", "title"]` |
| `#/oneOf/2` |  | `type` `"object"`<br>`additionalProperties` `false`<br>`required` `["item", "slot"]` |
| `#/oneOf/2/properties/item` |  | Required<br>`const` `"slot"` |
| `#/oneOf/2/properties/slot` |  | Required<br>[`slotName`](#definition-slotname) |

## Contract vocabulary

Each group lists the identifiers, values and limits declared in `contract.json`.

### Contract entry `contract`

| Entry | Value |
| --- | --- |
| `/contract` | `1` |

### Contract entry `format`

| Entry | Value |
| --- | --- |
| `/format` | `1` |

### Contract entry `schemes`

| Entry | Value |
| --- | --- |
| `/schemes` | `"dark"`, `"light"` |

### Contract entry `tokenContexts`

| Entry | Value |
| --- | --- |
| `/tokenContexts/scheme` | `"dark"`, `"light"` |
| `/tokenContexts/contrast` | `"high"` |
| `/tokenContexts/density` | `"phone"`, `"tablet"`, `"desktop"`, `"tv"` |
| `/tokenContexts/motion` | `"reduced"` |
| `/tokenContexts/dynamic-range` | `"hdr"` |

### Contract entry `tokens`

| Entry | Value |
| --- | --- |
| `/tokens/semantic/color.accent.played` | `"color"` |
| `/tokens/semantic/color.border.subtle` | `"color"` |
| `/tokens/semantic/color.control.background` | `"color"` |
| `/tokens/semantic/color.control.disabled` | `"color"` |
| `/tokens/semantic/color.control.foreground` | `"color"` |
| `/tokens/semantic/color.control.hover` | `"color"` |
| `/tokens/semantic/color.control.pressed` | `"color"` |
| `/tokens/semantic/color.focus.ring` | `"color"` |
| `/tokens/semantic/color.surface.backdrop` | `"color"` |
| `/tokens/semantic/color.surface.base` | `"color"` |
| `/tokens/semantic/color.surface.elevated` | `"color"` |
| `/tokens/semantic/color.surface.overlay` | `"color"` |
| `/tokens/semantic/color.surface.scrim` | `"color"` |
| `/tokens/semantic/color.text.disabled` | `"color"` |
| `/tokens/semantic/color.text.primary` | `"color"` |
| `/tokens/semantic/color.text.secondary` | `"color"` |
| `/tokens/semantic/elevation.modal` | `"shadow"` |
| `/tokens/semantic/elevation.panel` | `"shadow"` |
| `/tokens/semantic/elevation.raised` | `"shadow"` |
| `/tokens/semantic/layer.ad_chrome` | `"number"` |
| `/tokens/semantic/layer.ad_sdk_container` | `"number"` |
| `/tokens/semantic/layer.captions` | `"number"` |
| `/tokens/semantic/layer.controls` | `"number"` |
| `/tokens/semantic/layer.video_surface` | `"number"` |
| `/tokens/semantic/luminance.hdr_highlight_ceiling` | `"number"` |
| `/tokens/semantic/luminance.reference_white` | `"number"` |
| `/tokens/semantic/motion.duration.instant` | `"duration"` |
| `/tokens/semantic/motion.duration.long` | `"duration"` |
| `/tokens/semantic/motion.duration.medium` | `"duration"` |
| `/tokens/semantic/motion.duration.short` | `"duration"` |
| `/tokens/semantic/motion.easing.emphasized` | `"cubicBezier"` |
| `/tokens/semantic/motion.easing.standard` | `"cubicBezier"` |
| `/tokens/semantic/opacity.disabled` | `"number"` |
| `/tokens/semantic/radius.large` | `"dimension"` |
| `/tokens/semantic/radius.medium` | `"dimension"` |
| `/tokens/semantic/radius.pill` | `"dimension"` |
| `/tokens/semantic/radius.small` | `"dimension"` |
| `/tokens/semantic/spacing.extra_large` | `"dimension"` |
| `/tokens/semantic/spacing.large` | `"dimension"` |
| `/tokens/semantic/spacing.medium` | `"dimension"` |
| `/tokens/semantic/spacing.none` | `"dimension"` |
| `/tokens/semantic/spacing.small` | `"dimension"` |
| `/tokens/semantic/spacing.tight` | `"dimension"` |
| `/tokens/semantic/target.minimum` | `"dimension"` |
| `/tokens/semantic/typography.font_family.ui` | `"fontFamily"` |
| `/tokens/semantic/typography.font_size.body` | `"dimension"` |
| `/tokens/semantic/typography.font_size.caption` | `"dimension"` |
| `/tokens/semantic/typography.font_size.display` | `"dimension"` |
| `/tokens/semantic/typography.font_size.title` | `"dimension"` |
| `/tokens/semantic/typography.font_weight.bold` | `"fontWeight"` |
| `/tokens/semantic/typography.font_weight.medium` | `"fontWeight"` |
| `/tokens/semantic/typography.font_weight.regular` | `"fontWeight"` |
| `/tokens/semantic/typography.line_height.body` | `"number"` |
| `/tokens/semantic/typography.line_height.compact` | `"number"` |
| `/tokens/component/player.ad.band.background` | `"color"` |
| `/tokens/component/player.ad_band.background` | `"color"` |
| `/tokens/component/player.ad_chrome.badge.background` | `"color"` |
| `/tokens/component/player.button.background` | `"color"` |
| `/tokens/component/player.button.background.disabled` | `"color"` |
| `/tokens/component/player.button.background.focus` | `"color"` |
| `/tokens/component/player.button.background.hover` | `"color"` |
| `/tokens/component/player.button.background.pressed` | `"color"` |
| `/tokens/component/player.button.foreground` | `"color"` |
| `/tokens/component/player.button.foreground.disabled` | `"color"` |
| `/tokens/component/player.button.foreground.focus` | `"color"` |
| `/tokens/component/player.button.foreground.hover` | `"color"` |
| `/tokens/component/player.button.foreground.pressed` | `"color"` |
| `/tokens/component/player.button.radius` | `"dimension"` |
| `/tokens/component/player.captions.font_size` | `"dimension"` |
| `/tokens/component/player.captions.text` | `"color"` |
| `/tokens/component/player.captions.window` | `"color"` |
| `/tokens/component/player.focus.ring` | `"color"` |
| `/tokens/component/player.seekbar.played` | `"color"` |
| `/tokens/component/player.seekbar.track` | `"color"` |
| `/tokens/component/player.video.backdrop` | `"color"` |

### Contract entry `tokenMetadata`

| Entry | Value |
| --- | --- |
| `/tokenMetadata/color.accent.played/description` | `"Accent color for the played seekbar track."` |
| `/tokenMetadata/color.accent.played/stability` | `"stable"` |
| `/tokenMetadata/color.border.subtle/description` | `"Subtle border for controls and panels."` |
| `/tokenMetadata/color.border.subtle/stability` | `"stable"` |
| `/tokenMetadata/color.control.background/description` | `"Default interactive control surface."` |
| `/tokenMetadata/color.control.background/stability` | `"stable"` |
| `/tokenMetadata/color.control.disabled/description` | `"Disabled control surface."` |
| `/tokenMetadata/color.control.disabled/stability` | `"stable"` |
| `/tokenMetadata/color.control.foreground/description` | `"Control label and icon color on control.background."` |
| `/tokenMetadata/color.control.foreground/stability` | `"stable"` |
| `/tokenMetadata/color.control.hover/description` | `"Hovered or D-pad highlighted control surface."` |
| `/tokenMetadata/color.control.hover/stability` | `"stable"` |
| `/tokenMetadata/color.control.pressed/description` | `"Pressed control surface."` |
| `/tokenMetadata/color.control.pressed/stability` | `"stable"` |
| `/tokenMetadata/color.focus.ring/description` | `"Visible keyboard and D-pad focus indicator on base and elevated surfaces."` |
| `/tokenMetadata/color.focus.ring/stability` | `"stable"` |
| `/tokenMetadata/color.surface.backdrop/description` | `"Opaque backdrop behind the picture where the picture does not cover the player box."` |
| `/tokenMetadata/color.surface.backdrop/stability` | `"stable"` |
| `/tokenMetadata/color.surface.base/description` | `"Primary player surface."` |
| `/tokenMetadata/color.surface.base/stability` | `"stable"` |
| `/tokenMetadata/color.surface.elevated/description` | `"Raised control and panel surface."` |
| `/tokenMetadata/color.surface.elevated/stability` | `"stable"` |
| `/tokenMetadata/color.surface.overlay/description` | `"Top-level player overlay surface."` |
| `/tokenMetadata/color.surface.overlay/stability` | `"stable"` |
| `/tokenMetadata/color.surface.scrim/description` | `"Translucent scrim composited over the current video frame."` |
| `/tokenMetadata/color.surface.scrim/stability` | `"stable"` |
| `/tokenMetadata/color.text.disabled/description` | `"Disabled text; excluded from the declared WCAG text pairs because disabled controls are exempt."` |
| `/tokenMetadata/color.text.disabled/stability` | `"stable"` |
| `/tokenMetadata/color.text.primary/description` | `"Primary text on base and elevated surfaces."` |
| `/tokenMetadata/color.text.primary/stability` | `"stable"` |
| `/tokenMetadata/color.text.secondary/description` | `"Secondary text on base and elevated surfaces."` |
| `/tokenMetadata/color.text.secondary/stability` | `"stable"` |
| `/tokenMetadata/elevation.modal/description` | `"Modal overlay elevation."` |
| `/tokenMetadata/elevation.modal/stability` | `"stable"` |
| `/tokenMetadata/elevation.panel/description` | `"Panel elevation."` |
| `/tokenMetadata/elevation.panel/stability` | `"stable"` |
| `/tokenMetadata/elevation.raised/description` | `"Raised control elevation."` |
| `/tokenMetadata/elevation.raised/stability` | `"stable"` |
| `/tokenMetadata/layer.ad_chrome/description` | `"Player-owned ad chrome above controls and below the ad SDK container."` |
| `/tokenMetadata/layer.ad_chrome/stability` | `"stable"` |
| `/tokenMetadata/layer.ad_sdk_container/description` | `"Ad SDK container owns input during ad playback."` |
| `/tokenMetadata/layer.ad_sdk_container/stability` | `"stable"` |
| `/tokenMetadata/layer.captions/description` | `"Text tracks above video and below player controls."` |
| `/tokenMetadata/layer.captions/stability` | `"stable"` |
| `/tokenMetadata/layer.controls/description` | `"Player controls above text tracks."` |
| `/tokenMetadata/layer.controls/stability` | `"stable"` |
| `/tokenMetadata/layer.video_surface/description` | `"Bottom video or ad surface in the overlay stack."` |
| `/tokenMetadata/layer.video_surface/stability` | `"stable"` |
| `/tokenMetadata/luminance.hdr_highlight_ceiling/description` | `"HDR highlight headroom in cd/m2; renderer mapping is staged."` |
| `/tokenMetadata/luminance.hdr_highlight_ceiling/stability` | `"stable"` |
| `/tokenMetadata/luminance.reference_white/description` | `"HDR UI reference white in cd/m2."` |
| `/tokenMetadata/luminance.reference_white/stability` | `"stable"` |
| `/tokenMetadata/motion.duration.instant/description` | `"No animation."` |
| `/tokenMetadata/motion.duration.instant/stability` | `"stable"` |
| `/tokenMetadata/motion.duration.long/description` | `"Long emphasis transition."` |
| `/tokenMetadata/motion.duration.long/stability` | `"stable"` |
| `/tokenMetadata/motion.duration.medium/description` | `"Standard state transition."` |
| `/tokenMetadata/motion.duration.medium/stability` | `"stable"` |
| `/tokenMetadata/motion.duration.short/description` | `"Short state transition."` |
| `/tokenMetadata/motion.duration.short/stability` | `"stable"` |
| `/tokenMetadata/motion.easing.emphasized/description` | `"Emphasized easing curve."` |
| `/tokenMetadata/motion.easing.emphasized/stability` | `"stable"` |
| `/tokenMetadata/motion.easing.standard/description` | `"Standard easing curve."` |
| `/tokenMetadata/motion.easing.standard/stability` | `"stable"` |
| `/tokenMetadata/opacity.disabled/description` | `"Opacity for disabled controls."` |
| `/tokenMetadata/opacity.disabled/stability` | `"stable"` |
| `/tokenMetadata/player.ad.band.background/description` | `"Distinct reserved ad band path used to prove injective output-name mapping."` |
| `/tokenMetadata/player.ad.band.background/stability` | `"experimental"` |
| `/tokenMetadata/player.ad.band.background/defaultAlias` | `"color.surface.elevated"` |
| `/tokenMetadata/player.ad_band.background/description` | `"Reserved ad-band surface; path mapping example preserving underscores."` |
| `/tokenMetadata/player.ad_band.background/stability` | `"experimental"` |
| `/tokenMetadata/player.ad_band.background/defaultAlias` | `"color.surface.overlay"` |
| `/tokenMetadata/player.ad_chrome.badge.background/description` | `"Reserved surface for player-owned ad chrome in M5."` |
| `/tokenMetadata/player.ad_chrome.badge.background/stability` | `"experimental"` |
| `/tokenMetadata/player.ad_chrome.badge.background/defaultAlias` | `"color.control.background"` |
| `/tokenMetadata/player.button.background/description` | `"Default player button surface."` |
| `/tokenMetadata/player.button.background/stability` | `"stable"` |
| `/tokenMetadata/player.button.background/defaultAlias` | `"color.control.background"` |
| `/tokenMetadata/player.button.background.disabled/description` | `"Disabled button surface."` |
| `/tokenMetadata/player.button.background.disabled/stability` | `"stable"` |
| `/tokenMetadata/player.button.background.disabled/defaultAlias` | `"color.control.disabled"` |
| `/tokenMetadata/player.button.background.focus/description` | `"Focused button fill; the separate player.focus.ring token supplies the focus indicator."` |
| `/tokenMetadata/player.button.background.focus/stability` | `"stable"` |
| `/tokenMetadata/player.button.background.focus/defaultAlias` | `"color.control.background"` |
| `/tokenMetadata/player.button.background.hover/description` | `"Hovered or D-pad highlighted button surface."` |
| `/tokenMetadata/player.button.background.hover/stability` | `"stable"` |
| `/tokenMetadata/player.button.background.hover/defaultAlias` | `"color.control.hover"` |
| `/tokenMetadata/player.button.background.pressed/description` | `"Pressed button surface."` |
| `/tokenMetadata/player.button.background.pressed/stability` | `"stable"` |
| `/tokenMetadata/player.button.background.pressed/defaultAlias` | `"color.control.pressed"` |
| `/tokenMetadata/player.button.foreground/description` | `"Default player button label and icon on the default surface."` |
| `/tokenMetadata/player.button.foreground/stability` | `"stable"` |
| `/tokenMetadata/player.button.foreground/defaultAlias` | `"color.control.foreground"` |
| `/tokenMetadata/player.button.foreground.disabled/description` | `"Disabled player button label and icon; disabled controls are exempt from the enabled-state contrast threshold."` |
| `/tokenMetadata/player.button.foreground.disabled/stability` | `"stable"` |
| `/tokenMetadata/player.button.foreground.disabled/defaultAlias` | `"color.text.disabled"` |
| `/tokenMetadata/player.button.foreground.focus/description` | `"Focused player button label and icon on the focused button fill."` |
| `/tokenMetadata/player.button.foreground.focus/stability` | `"stable"` |
| `/tokenMetadata/player.button.foreground.focus/defaultAlias` | `"color.control.foreground"` |
| `/tokenMetadata/player.button.foreground.hover/description` | `"Hovered or D-pad highlighted player button label and icon."` |
| `/tokenMetadata/player.button.foreground.hover/stability` | `"stable"` |
| `/tokenMetadata/player.button.foreground.hover/defaultAlias` | `"color.control.foreground"` |
| `/tokenMetadata/player.button.foreground.pressed/description` | `"Pressed player button label and icon."` |
| `/tokenMetadata/player.button.foreground.pressed/stability` | `"stable"` |
| `/tokenMetadata/player.button.foreground.pressed/defaultAlias` | `"color.control.foreground"` |
| `/tokenMetadata/player.button.radius/description` | `"Player button corner radius."` |
| `/tokenMetadata/player.button.radius/stability` | `"stable"` |
| `/tokenMetadata/player.button.radius/defaultAlias` | `"radius.medium"` |
| `/tokenMetadata/player.captions.font_size/description` | `"Caption text size; reserved for M3 user-adjustable styles."` |
| `/tokenMetadata/player.captions.font_size/stability` | `"experimental"` |
| `/tokenMetadata/player.captions.font_size/defaultAlias` | `"typography.font_size.caption"` |
| `/tokenMetadata/player.captions.text/description` | `"Caption text foreground; reserved for the M3 caption-style milestone."` |
| `/tokenMetadata/player.captions.text/stability` | `"experimental"` |
| `/tokenMetadata/player.captions.text/defaultAlias` | `"color.text.primary"` |
| `/tokenMetadata/player.captions.window/description` | `"Caption background window; reserved for the M3 caption-style milestone."` |
| `/tokenMetadata/player.captions.window/stability` | `"experimental"` |
| `/tokenMetadata/player.captions.window/defaultAlias` | `"color.surface.scrim"` |
| `/tokenMetadata/player.focus.ring/description` | `"Visible keyboard and D-pad focus ring."` |
| `/tokenMetadata/player.focus.ring/stability` | `"stable"` |
| `/tokenMetadata/player.focus.ring/defaultAlias` | `"color.focus.ring"` |
| `/tokenMetadata/player.seekbar.played/description` | `"Played seekbar track color."` |
| `/tokenMetadata/player.seekbar.played/stability` | `"experimental"` |
| `/tokenMetadata/player.seekbar.played/defaultAlias` | `"color.accent.played"` |
| `/tokenMetadata/player.seekbar.track/description` | `"Unplayed seekbar track."` |
| `/tokenMetadata/player.seekbar.track/stability` | `"stable"` |
| `/tokenMetadata/player.seekbar.track/defaultAlias` | `"color.border.subtle"` |
| `/tokenMetadata/player.video.backdrop/description` | `"Colour of the solid video fill, and the fallback of the ambient fill, behind the letterboxed picture."` |
| `/tokenMetadata/player.video.backdrop/stability` | `"experimental"` |
| `/tokenMetadata/player.video.backdrop/defaultAlias` | `"color.surface.backdrop"` |
| `/tokenMetadata/radius.large/description` | `"Large panel corner radius."` |
| `/tokenMetadata/radius.large/stability` | `"stable"` |
| `/tokenMetadata/radius.medium/description` | `"Standard corner radius."` |
| `/tokenMetadata/radius.medium/stability` | `"stable"` |
| `/tokenMetadata/radius.pill/description` | `"Fully rounded control radius."` |
| `/tokenMetadata/radius.pill/stability` | `"stable"` |
| `/tokenMetadata/radius.small/description` | `"Small corner radius."` |
| `/tokenMetadata/radius.small/stability` | `"stable"` |
| `/tokenMetadata/spacing.extra_large/description` | `"Extra large separation."` |
| `/tokenMetadata/spacing.extra_large/stability` | `"stable"` |
| `/tokenMetadata/spacing.large/description` | `"Large separation."` |
| `/tokenMetadata/spacing.large/stability` | `"stable"` |
| `/tokenMetadata/spacing.medium/description` | `"Standard separation."` |
| `/tokenMetadata/spacing.medium/stability` | `"stable"` |
| `/tokenMetadata/spacing.none/description` | `"No separation."` |
| `/tokenMetadata/spacing.none/stability` | `"stable"` |
| `/tokenMetadata/spacing.small/description` | `"Small separation."` |
| `/tokenMetadata/spacing.small/stability` | `"stable"` |
| `/tokenMetadata/spacing.tight/description` | `"Tight separation."` |
| `/tokenMetadata/spacing.tight/stability` | `"stable"` |
| `/tokenMetadata/target.minimum/description` | `"Minimum interactive target width and height for the active density context."` |
| `/tokenMetadata/target.minimum/stability` | `"stable"` |
| `/tokenMetadata/typography.font_family.ui/description` | `"Platform-neutral system UI font family."` |
| `/tokenMetadata/typography.font_family.ui/stability` | `"stable"` |
| `/tokenMetadata/typography.font_size.body/description` | `"Default readable body size."` |
| `/tokenMetadata/typography.font_size.body/stability` | `"stable"` |
| `/tokenMetadata/typography.font_size.caption/description` | `"Caption and metadata size."` |
| `/tokenMetadata/typography.font_size.caption/stability` | `"stable"` |
| `/tokenMetadata/typography.font_size.display/description` | `"Prominent display size."` |
| `/tokenMetadata/typography.font_size.display/stability` | `"stable"` |
| `/tokenMetadata/typography.font_size.title/description` | `"Player title size."` |
| `/tokenMetadata/typography.font_size.title/stability` | `"stable"` |
| `/tokenMetadata/typography.font_weight.bold/description` | `"Strong text weight."` |
| `/tokenMetadata/typography.font_weight.bold/stability` | `"stable"` |
| `/tokenMetadata/typography.font_weight.medium/description` | `"Emphasized text weight."` |
| `/tokenMetadata/typography.font_weight.medium/stability` | `"stable"` |
| `/tokenMetadata/typography.font_weight.regular/description` | `"Default text weight."` |
| `/tokenMetadata/typography.font_weight.regular/stability` | `"stable"` |
| `/tokenMetadata/typography.line_height.body/description` | `"Body line-height ratio."` |
| `/tokenMetadata/typography.line_height.body/stability` | `"stable"` |
| `/tokenMetadata/typography.line_height.compact/description` | `"Compact line-height ratio."` |
| `/tokenMetadata/typography.line_height.compact/stability` | `"stable"` |

### Contract entry `dimensionRanges`

| Entry | Value |
| --- | --- |
| `/dimensionRanges/default/phone/minimum` | `0` |
| `/dimensionRanges/default/tablet/minimum` | `0` |
| `/dimensionRanges/default/desktop/minimum` | `0` |
| `/dimensionRanges/default/tv/minimum` | `0` |
| `/dimensionRanges/target.minimum/phone/minimum` | `48` |
| `/dimensionRanges/target.minimum/tablet/minimum` | `48` |
| `/dimensionRanges/target.minimum/desktop/minimum` | `44` |
| `/dimensionRanges/target.minimum/tv/minimum` | `72` |

### Contract entry `contrastPairs`

| Entry | Value |
| --- | --- |
| `/contrastPairs` | `{"background": "color.surface.base", "foreground": "color.text.primary", "role": "text"}`, `{"background": "color.surface.elevated", "foreground": "color.text.primary", "role": "text"}`, `{"background": "color.surface.base", "foreground": "color.text.secondary", "role": "text"}`, `{"background": "color.surface.elevated", "foreground": "color.text.secondary", "role": "text"}`, `{"background": "color.control.background", "foreground": "color.control.foreground", "role": "text"}`, `{"background": "color.surface.base", "foreground": "color.focus.ring", "role": "graphic"}`, `{"background": "color.surface.elevated", "foreground": "color.focus.ring", "role": "graphic"}`, `{"background": "color.surface.base", "foreground": "player.focus.ring", "role": "graphic"}`, `{"background": "color.surface.elevated", "foreground": "player.focus.ring", "role": "graphic"}`, `{"background": "player.button.background", "foreground": "player.button.foreground", "role": "text"}`, `{"background": "player.button.background.hover", "foreground": "player.button.foreground.hover", "role": "text"}`, `{"background": "player.button.background.focus", "foreground": "player.button.foreground.focus", "role": "text"}`, `{"background": "player.button.background.pressed", "foreground": "player.button.foreground.pressed", "role": "text"}`, `{"background": "player.button.background.disabled", "foreground": "player.button.foreground.disabled", "role": "exempt"}`, `{"background": "color.surface.scrim", "foreground": "color.text.primary", "role": "media_text"}`, `{"background": "color.surface.scrim", "foreground": "color.text.secondary", "role": "media_text"}`, `{"background": "player.captions.window", "foreground": "player.captions.text", "role": "media_text"}` |

### Contract entry `icons`

| Entry | Value |
| --- | --- |
| `/icons/grid` | `24` |
| `/icons/replaceable` | `"captions"`, `"dot"`, `"error"`, `"fullscreen_enter"`, `"fullscreen_exit"`, `"open_external"`, `"pause"`, `"pip"`, `"play"`, `"seek"`, `"seek_back"`, `"seek_forward"`, `"settings"`, `"skip_ad"`, `"spinner"`, `"volume_low"`, `"volume_off"`, `"volume_on"` |
| `/icons/route` | `"airplay"`, `"cast"` |

### Contract entry `controls`

| Entry | Value |
| --- | --- |
| `/controls/placeable` | `"play_pause"`, `"mute"`, `"volume"`, `"settings"`, `"fullscreen"`, `"live"` |
| `/controls/unplaceable` | `"seek_bar"`, `"skip_ad"`, `"ad_learn_more"` |

### Contract entry `routeControls`

| Entry | Value |
| --- | --- |
| `/routeControls/ids` | `"airplay"`, `"cast"` |
| `/routeControls/properties` | `"tint"`, `"activeTint"`, `"size"` |

### Contract entry `layout`

| Entry | Value |
| --- | --- |
| `/layout/classes` | `"desktop"`, `"mobile"`, `"tv"` |
| `/layout/slots` | `"leading"`, `"centre"`, `"trailing"`, `"top_leading"`, `"top_trailing"` |
| `/layout/regions` | `"top"`, `"centre"`, `"bottom"`, `"edge"` |
| `/layout/items` | `"progress"`, `"spacer"`, `"time_primary"`, `"time_secondary"`, `"title"`, `"slot"` |
| `/layout/growingItems` | `"progress"`, `"spacer"` |
| `/layout/limits/layouts` | `12` |
| `/layout/limits/rows` | `3` |
| `/layout/limits/itemsPerRow` | `8` |
| `/layout/limits/controlsPerSlot` | `32` |

### Contract entry `animations`

| Entry | Value |
| --- | --- |
| `/animations/limits/transitionMs` | `2000` |
| `/animations/limits/delayMs` | `1000` |
| `/animations/limits/loopMinMs` | `250` |
| `/animations/limits/loopMaxMs` | `10000` |
| `/animations/limits/reducedTransitionMs` | `200` |
| `/animations/limits/reducedLoopMinMs` | `1000` |
| `/animations/limits/keyframes` | `16` |
| `/animations/limits/tracks` | `16` |
| `/animations/limits/staggerMs` | `200` |
| `/animations/properties` | `"opacity"`, `"translate"`, `"scale"`, `"rotate"`, `"path"`, `"trim"`, `"dash_offset"`, `"clip"`, `"fill"`, `"stroke"`, `"stop_color"`, `"stop_offset"` |
| `/animations/reducedProperties` | `"opacity"`, `"fill"`, `"stroke"`, `"stop_color"` |
| `/animations/targets` | `"icon"`, `"icon.part"`, `"decoration"`, `"region"`, `"items"`, `"knob"`, `"track"`, `"preview"` |
| `/animations/slots/controls.show/kind` | `"transition"` |
| `/animations/slots/controls.show/direction` | `"forwards"` |
| `/animations/slots/controls.show/icons` | `[]` |
| `/animations/slots/controls.show/targets` | `"region"`, `"items"` |
| `/animations/slots/controls.hide/kind` | `"transition"` |
| `/animations/slots/controls.hide/direction` | `"forwards"` |
| `/animations/slots/controls.hide/icons` | `[]` |
| `/animations/slots/controls.hide/targets` | `"region"`, `"items"` |
| `/animations/slots/loading/kind` | `"loop"` |
| `/animations/slots/loading/direction` | `"loop"` |
| `/animations/slots/loading/icons` | `"spinner"` |
| `/animations/slots/loading/targets` | `"icon"`, `"icon.part"`, `"decoration"` |
| `/animations/slots/buffering/kind` | `"loop"` |
| `/animations/slots/buffering/direction` | `"loop"` |
| `/animations/slots/buffering/icons` | `"spinner"` |
| `/animations/slots/buffering/targets` | `"icon"`, `"icon.part"`, `"decoration"` |
| `/animations/slots/playPause/kind` | `"transition"` |
| `/animations/slots/playPause/direction` | `"reversible"` |
| `/animations/slots/playPause/icons` | `"play"`, `"pause"` |
| `/animations/slots/playPause/targets` | `"icon"`, `"icon.part"` |
| `/animations/slots/volume/kind` | `"transition"` |
| `/animations/slots/volume/direction` | `"forwards"` |
| `/animations/slots/volume/icons` | `"volume_on"`, `"volume_low"`, `"volume_off"` |
| `/animations/slots/volume/targets` | `"icon"`, `"icon.part"` |
| `/animations/slots/captionsToggle/kind` | `"transition"` |
| `/animations/slots/captionsToggle/direction` | `"reversible"` |
| `/animations/slots/captionsToggle/icons` | `"captions"` |
| `/animations/slots/captionsToggle/targets` | `"icon"`, `"icon.part"` |
| `/animations/slots/fullscreenToggle/kind` | `"transition"` |
| `/animations/slots/fullscreenToggle/direction` | `"reversible"` |
| `/animations/slots/fullscreenToggle/icons` | `"fullscreen_enter"`, `"fullscreen_exit"` |
| `/animations/slots/fullscreenToggle/targets` | `"icon"`, `"icon.part"` |
| `/animations/slots/seek/kind` | `"transition"` |
| `/animations/slots/seek/direction` | `"mirrored"` |
| `/animations/slots/seek/icons` | `"seek_back"`, `"seek_forward"` |
| `/animations/slots/seek/targets` | `"icon"`, `"icon.part"`, `"decoration"` |
| `/animations/slots/scrub/kind` | `"transition"` |
| `/animations/slots/scrub/direction` | `"reversible"` |
| `/animations/slots/scrub/icons` | `[]` |
| `/animations/slots/scrub/targets` | `"knob"`, `"track"`, `"preview"` |
| `/animations/slots/error/kind` | `"transition"` |
| `/animations/slots/error/direction` | `"forwards"` |
| `/animations/slots/error/icons` | `"error"` |
| `/animations/slots/error/targets` | `"icon"`, `"icon.part"`, `"region"` |

### Contract entry `filters`

| Entry | Value |
| --- | --- |
| `/filters/limits/operations` | `8` |
| `/filters/limits/effectFallbackOperations` | `8` |
| `/filters/operations/blur/position` | `"first"` |
| `/filters/operations/blur/parameters/radius_px/minimum` | `0` |
| `/filters/operations/blur/parameters/radius_px/maximum` | `64` |
| `/filters/operations/blur/parameters/radius_percent/minimum` | `0` |
| `/filters/operations/blur/parameters/radius_percent/maximum` | `25` |
| `/filters/operations/brightness/position` | `"any"` |
| `/filters/operations/brightness/parameters/amount/minimum` | `0` |
| `/filters/operations/brightness/parameters/amount/maximum` | `2` |
| `/filters/operations/contrast/position` | `"any"` |
| `/filters/operations/contrast/parameters/amount/minimum` | `0` |
| `/filters/operations/contrast/parameters/amount/maximum` | `2` |
| `/filters/operations/saturate/position` | `"any"` |
| `/filters/operations/saturate/parameters/amount/minimum` | `0` |
| `/filters/operations/saturate/parameters/amount/maximum` | `3` |
| `/filters/operations/tint/position` | `"any"` |
| `/filters/operations/tint/parameters/color/type` | `"colour"` |
| `/filters/operations/tint/parameters/amount/minimum` | `0` |
| `/filters/operations/tint/parameters/amount/maximum` | `1` |
| `/filters/operations/vignette/position` | `"any"` |
| `/filters/operations/vignette/parameters/amount/minimum` | `0` |
| `/filters/operations/vignette/parameters/amount/maximum` | `1` |
| `/filters/operations/opacity/position` | `"any"` |
| `/filters/operations/opacity/parameters/amount/minimum` | `0` |
| `/filters/operations/opacity/parameters/amount/maximum` | `1` |
| `/filters/operations/noise/position` | `"any"` |
| `/filters/operations/noise/parameters/amount/minimum` | `0` |
| `/filters/operations/noise/parameters/amount/maximum` | `0.2` |
| `/filters/effect/wholeStack` | `true` |
| `/filters/effect/fallback` | `"required"` |

### Contract entry `settings`

| Entry | Value |
| --- | --- |
| `/settings/themeable/ui.controls.auto_hide_ms` | `"optional"` |
| `/settings/themeable/ui.controls.idle` | `"optional"` |
| `/settings/themeable/ui.layout.desktop` | `"optional"` |
| `/settings/themeable/ui.layout.mobile` | `"optional"` |
| `/settings/themeable/ui.layout.tv` | `"optional"` |
| `/settings/themeable/ui.progress.knob` | `"required"` |
| `/settings/themeable/ui.progress.preview` | `"required"` |
| `/settings/themeable/ui.progress.proximity_px` | `"optional"` |
| `/settings/themeable/ui.progress.rest` | `"required"` |
| `/settings/themeable/ui.progress.segments` | `"required"` |
| `/settings/themeable/ui.progress.wake` | `"required"` |
| `/settings/themeable/ui.size.dynamic.follow_ads` | `"optional"` |
| `/settings/themeable/ui.size.dynamic.max_aspect_ratio` | `"optional"` |
| `/settings/themeable/ui.size.dynamic.min_aspect_ratio` | `"optional"` |
| `/settings/themeable/ui.surface.glass.enabled` | `"optional"` |
| `/settings/themeable/ui.time.mode` | `"required"` |
| `/settings/themeable/ui.time.toggle` | `"optional"` |
| `/settings/themeable/ui.video.fill.color` | `"required"` |
| `/settings/themeable/ui.video.fill.filter` | `"optional"` |
| `/settings/themeable/ui.video.fill.mode` | `"required"` |
| `/settings/members/fit` | `"ui.video.fit"` |
| `/settings/members/sizing` | `"ui.size.mode"` |
| `/settings/members/aspectRatio` | `"ui.size.aspect_ratio"` |
| `/settings/neverThemeable` | `"ui.theme.signature"`, `"ui.theme.publishers"`, `"ui.theme.trust.max_age_days"`, `"ui.theme.trust.update_url"` |

## Validation and diagnostics

The schema reports structural errors at the failing member. The contract also checks relationships
across members and assets. The list below describes the rules. See the
[resolver and validation stages](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md#one-resolver)
for when each rule applies.

| Area | Rule |
|---|---|
| Format and identity | An unknown format, an unsupported contract version or an invalid identity rejects the theme. A replacement must meet the publisher and version rules. |
| Tokens and settings | Supply every semantic token and required setting. Token references must resolve to values of the required type and range. Settings must be themeable. Option defaults and overlays must use declared values. |
| Layouts | Place each declared slot and the rest slot exactly once. Place progress at most once, use at most one growing item per row and leave reserved controls to the player. |
| Layout defaults | Give each served class a default. Each default must name an existing layout that serves its class. A class with no layout cannot have a default. |
| Filters and surfaces | References must name existing stacks. The ambient stack selected by settings or an option overlay, including an effect fallback, must follow the ambient grammar. Blur must come first and use one unit. A registered effect occupies the whole stack and needs a built-in fallback. |
| Icons and decorations | Use the allowed SVG subset and valid geometry references. A `data-token` paint must name a colour token of the contract. Platform route glyphs cannot be replaced or used as decoration or geometry. Route tint and size tokens must resolve to suitable values. |
| Missing icons | An omitted replaceable icon uses the embedded glyph and reports a warning. Official themes must supply every replaceable icon. |
| Contrast | Check the resolved pairs in every output palette. A ratio below AA rejects the selection. A ratio between AA and AAA produces a warning where the role defines an AAA threshold. The diagnostic names the token pair, backdrop, ratios, palette, options, and contexts. |
| Animation | Targets must belong to their slots. Morphs require matching topology, keyframes must rise from zero to one, transitions must finish at rest where required, and timing, flashing, contrast and reduced-motion rules apply. |
| Fonts | Bundled faces must meet the count, asset, and sanitiser limits. Font family tokens must end with `system`. |

The design checker checks the schema, layout defaults, and ambient filter settings. The runtime
contract requires diagnostics to name the applicable member, asset, or token pair. Strict
validation treats warnings as errors except for contrast warnings.
