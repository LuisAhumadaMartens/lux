# Design your own theme

**Status:** you can write a theme, check it, pack it and build it into your own copy of Lux today. The desktop player
draws your colours, sizes, icons and layouts, but not yet [your fonts or a wider gamut than
sRGB](https://github.com/LuisAhumadaMartens/Lux/issues/1758). Drawing your whole theme is still to come on the
[web](https://github.com/LuisAhumadaMartens/Lux/issues/1756),
[iOS](https://github.com/LuisAhumadaMartens/Lux/issues/1759),
[tvOS](https://github.com/LuisAhumadaMartens/Lux/issues/1761),
[Android](https://github.com/LuisAhumadaMartens/Lux/issues/1762) and
[Google TV](https://github.com/LuisAhumadaMartens/Lux/issues/1763). A build with the runtime loader can
[register a bundle while it runs](#register-a-bundle-while-the-player-runs) through the C, web, Swift and Kotlin APIs
or the [desktop window API](../architecture/desktop-ui.md#switching-and-registering-themes).

A Lux theme is a folder of data: a manifest, design tokens and SVG icons. It holds no code, style sheets or markup, so
one theme describes the look on every platform. This guide turns a copy of the classic theme into a theme called Dusk,
with a teal accent, a one-row control bar and a rounder play icon.

You need `lux-theme`, the `lux-theme` target of a desktop build of Lux (see [CONTRIBUTING](../../CONTRIBUTING.md)).
The commands below assume it is on your `PATH` and that you run them from the root of the repository.

## Start from a copy

```sh
cp -R themes/classic dusk
```

A theme folder holds these files. `theme.json` is the only one that is required, and anything not listed here is
rejected.

| Path | Holds |
|------|-------|
| `theme.json` | The manifest: identity, tokens, icons, layouts, options and settings |
| `LICENCE`, `preview.svg` | The licence of the folder and a picture of the theme |
| `tokens/<name>.tokens.json` | Design tokens in the DTCG format |
| `icons/<name>.svg`, `decorations/<name>.svg` | Your icons and other vector artwork |
| `fonts/<name>.woff2`, `.otf`, `.ttf`, `.txt` | Bundled font faces and their licence text |

Paths are lower case, apart from `LICENCE`, and use `/`. The [theme folder reference](../architecture/theme-bundle.md)
lists every restriction, and the [theme format reference](../reference/theme-format.md) lists every member of the
manifest.

Each JSON snippet in this guide that changes the manifest holds members of `theme.json`. Merge it in this way: where
both sides hold an object, merge them member by member; anything else, including a list, replaces what was there.

Give your copy its own identity first. The `id` is a reverse domain name that you control, and it never changes for
the life of the theme.

```json title="test/fixtures/theme_design/identity.json"
{
  "id": "com.example.theme.dusk",
  "name": "Dusk",
  "version": "0.1.0",
  "description": "Classic with a teal accent, a one-row control bar and a rounder play icon."
}
```

Then check it, and check again after each change.

```sh
lux-theme check --strict dusk
```

The copy is accepted. It keeps a few contrast warnings from the classic theme, for its pressed buttons.

## Change the accent colour

Tokens name every colour, size and duration that a renderer reads. The classic theme keeps them in three tiers:

- **primitives** are the palette, such as `color.blue.500`;
- **semantic** tokens give a primitive a role, such as `color.accent.played`;
- **component** tokens apply a role to one part of the player, such as `player.seekbar.played`.

A value can be an alias to another token, written `{color.accent.played}`, so changing a semantic token changes every
component that refers to it. Write colours in OKLCH as `[lightness, chroma, hue]`: lightness from 0 to 1, chroma from
0 (grey) upwards, and hue in degrees. Equal steps in lightness look equal, which makes a palette easier to tune than
in hexadecimal. `srgb` and `display-p3` are also accepted. Lux converts each colour to the sRGB, Display P3 or
Rec. 2020 palette that the screen reports.

Later files override earlier ones, so put your changes in a file of your own. Save this one as
`dusk/tokens/accent.tokens.json`:

```json title="test/fixtures/theme_design/accent.tokens.json"
{
  "$schema": "https://www.designtokens.org/schemas/2025.10/format.json",
  "color": {
    "accent": {
      "$type": "color",
      "played": {
        "$value": {
          "colorSpace": "oklch",
          "components": [0.78, 0.13, 185]
        }
      }
    }
  }
}
```

Then add it to the end of the base files in the manifest:

```json title="test/fixtures/theme_design/accent.json"
{
  "tokens": {
    "base": [
      "tokens/primitives.tokens.json",
      "tokens/semantic.tokens.json",
      "tokens/components.tokens.json",
      "tokens/accent.tokens.json"
    ]
  }
}
```

No contrast pair covers `color.accent.played`, so `lux-theme` does not tell you whether the played part of the scrubber
stands out from the rest. Look at it yourself, in each scheme.

### Schemes and contexts

`schemes` lists `dark`, `light` or both, and the first one is the default. The other files under `tokens.contexts`
apply only when the viewer's situation calls for them:

| Modifier | Contexts with their own files |
|----------|-------------------------------|
| `scheme` | `dark`, `light` |
| `contrast` | `high` |
| `density` | `phone`, `tablet`, `tv` |
| `motion` | `reduced` |
| `dynamic-range` | `hdr` |

Lux applies the base files first, then the option overlays, then the scheme, contrast, density, motion and dynamic
range files in that order. A context file therefore wins over a base file and over an option.

## Change the layout

A layout puts items into rows, and rows into regions. A theme can hold several layouts, and `layoutDefaults` picks one
for each class of player.

| Part | Values |
|------|--------|
| Classes | `desktop`, `mobile`, `tv` |
| Regions | `top`, `centre`, `bottom`, `edge` |
| Items | `progress`, `spacer`, `time_primary`, `time_secondary`, `title`, `slot` |
| Slots | `leading`, `centre`, `trailing`, `top_leading`, `top_trailing` |
| Controls a slot can list | `play_pause`, `mute`, `volume`, `settings`, `pip`, `fullscreen`, `live` |

The rules that `lux-theme check` enforces:

- each slot that a layout declares is placed by exactly one `slot` item, and so is its `rest` slot;
- `rest` names the slot that receives the controls you did not list, including the app's own;
- `progress` appears at most once, and at most one item in a row can `grow`;
- the seek bar and the ad controls cannot be listed: `progress` places the seek bar, and the player places the ad
  controls in every layout;
- a layout has at most 3 rows per region and 8 items per row, and a theme has at most 12 layouts.

Keyboard and D-pad focus follow the rows you write, as [theme layouts](../architecture/ui.md#theme-layouts) describes,
so there is no focus order to maintain.

This adds a desktop layout with everything in one row. Phones and televisions keep the classic layouts.

```json title="test/fixtures/theme_design/layout.json"
{
  "layoutDefaults": {
    "desktop": "one_row"
  },
  "layouts": {
    "one_row": {
      "description": "Every control in one row beside the scrubber.",
      "classes": ["desktop"],
      "slots": {
        "leading": ["play_pause", "mute", "volume", "live"],
        "trailing": ["settings", "pip", "fullscreen"]
      },
      "rest": "trailing",
      "regions": {
        "bottom": {
          "surface": "band",
          "rows": [
            [
              { "item": "slot", "slot": "leading" },
              { "item": "progress", "grow": true },
              { "item": "time_primary" },
              { "item": "slot", "slot": "trailing" }
            ]
          ]
        }
      }
    }
  }
}
```

A `surface` is what a region is drawn on. `band` is the scrim that the classic theme defines under `surfaces`.

## Change an icon

Icons are SVG files on a 24 by 24 grid. You can replace these:

`play`, `pause`, `volume_low`, `volume_off`, `volume_on`, `settings`, `captions`, `pip`, `fullscreen_enter`,
`fullscreen_exit`, `seek`, `seek_back`, `seek_forward`, `skip_ad`, `spinner`, `error`, `dot`, `open_external`.

The AirPlay and Cast buttons are drawn by the platform. An icon you leave out comes from the Lux set, with a warning.

The reader accepts shapes, groups, gradients and clip paths. Paint is `currentColor`, `none` or a gradient in the same
file, and a `data-token` attribute can name a colour token instead. Literal colours, text, images, styles, scripts and
external references are rejected.

Save this as `dusk/icons/play.svg`, over the classic icon:

```xml title="test/fixtures/theme_design/play.svg"
<svg viewBox="0 0 24 24"><path d="M 8 5.5 C 8 4.3 9.3 3.6 10.3 4.2 L 19.5 10.3 C 20.7 11.1 20.7 12.9 19.5 13.7 L 10.3 19.8 C 9.3 20.4 8 19.7 8 18.5 Z"/></svg>
```

To animate icons and controls, see [Animating a theme](animating-a-theme.md).

## Offer options

An option lets an app choose between variants of your theme through `ui.theme.options`. Each value can bring token
files and settings of its own. This one offers the accent in a second colour. Save the colour as
`dusk/tokens/accent-amber.tokens.json`:

```json title="test/fixtures/theme_design/accent-amber.tokens.json"
{
  "$schema": "https://www.designtokens.org/schemas/2025.10/format.json",
  "color": {
    "accent": {
      "$type": "color",
      "played": {
        "$value": {
          "colorSpace": "oklch",
          "components": [0.8, 0.14, 75]
        }
      }
    }
  }
}
```

Then declare the option:

```json title="test/fixtures/theme_design/option.json"
{
  "options": {
    "accent": {
      "description": "The colour of the played part of the scrubber.",
      "values": ["teal", "amber"],
      "default": "teal",
      "tokens": {
        "amber": ["tokens/accent-amber.tokens.json"]
      }
    }
  }
}
```

`lux-theme check` tests contrast with the default value of every option only. `lux-theme compile`, which a build runs
on your theme, tests every combination of values, so compile before you ship:

```sh
lux-theme compile -o dusk.luxc dusk
```

It writes the compiled theme that a player embeds, or rejects the theme and writes nothing. The
[compiled theme reference](../architecture/compiled-and-runtime-themes.md#compiling) lists the limits that only
compiling applies, such as at most 64 combinations of option values.

## Fit, sizing and fill

A theme can say how the picture sits in the player box. These are defaults: a setting from the app or the viewer wins.
No player applies the sizing or fill members of a theme yet
([sizing](https://github.com/LuisAhumadaMartens/Lux/issues/1741),
[fill](https://github.com/LuisAhumadaMartens/Lux/issues/1743)).

| Member or setting | Values |
|-------------------|--------|
| `fit` | `contain` (the default), `cover`, `stretch` |
| `sizing` | `fixed` (the default) or `dynamic`, which follows the picture |
| `aspectRatio` | The box in fixed sizing and the placeholder in dynamic sizing, `16:9` by default |
| `ui.size.dynamic.min_aspect_ratio`, `ui.size.dynamic.max_aspect_ratio` | Limits for dynamic sizing |
| `ui.video.fill.mode` | `solid` or `ambient`, an enlarged, filtered copy of the video behind the picture |
| `ui.video.fill.color` | The colour of a solid fill, usually an alias to a token |
| `ui.video.fill.filter` | The name of the filter stack of an ambient fill |

The first three are members of the manifest. The rest go in `settings`.

### Filters

A filter stack is a named list of at most 8 operations, applied in order.

| Operation | Parameters |
|-----------|------------|
| `blur` | `radius_px` 0 to 64, or `radius_percent` 0 to 25 |
| `brightness`, `contrast` | `amount` 0 to 2 |
| `saturate` | `amount` 0 to 3 |
| `tint` | `color`, and `amount` 0 to 1 |
| `vignette`, `opacity` | `amount` 0 to 1 |
| `noise` | `amount` 0 to 0.2 |

`blur` can only be the first operation. The stack of an ambient fill gives its blur as `radius_percent`, a percentage of
the shorter side of the box.

```json title="test/fixtures/theme_design/fill.json"
{
  "sizing": "dynamic",
  "filters": {
    "soft": [
      { "op": "blur", "radius_percent": 8 },
      { "op": "brightness", "amount": 0.6 }
    ]
  },
  "settings": {
    "ui.size.dynamic.min_aspect_ratio": "4:3",
    "ui.size.dynamic.max_aspect_ratio": "21:9",
    "ui.video.fill.mode": "ambient",
    "ui.video.fill.filter": "soft"
  }
}
```

## Contrast and diagnostics

Lux checks pairs of text, control and focus colours in all three palettes and in every context. A theme that fails is
rejected. `lux-theme` applies the same checks that a player applies when it registers a theme.

| Pair | Rejected below | Warning below |
|------|----------------|---------------|
| Text | 4.5:1 | 7:1 |
| Large text (24 px, or 18.66 px bold) | 3:1 | 4.5:1 |
| Graphics, such as the focus ring | 3:1 | no warning |

To see a failure, break a second copy:

```sh
cp -R dusk dusk-faint
```

Save this as `dusk-faint/tokens/faint-time.tokens.json`. It paints secondary text in the colour of the surface behind
it:

```json title="test/fixtures/theme_design/faint-time.tokens.json"
{
  "$schema": "https://www.designtokens.org/schemas/2025.10/format.json",
  "color": {
    "text": {
      "$type": "color",
      "secondary": {
        "$value": "{color.surface.base}"
      }
    }
  }
}
```

Add it to the base files of `dusk-faint/theme.json`:

```json title="test/fixtures/theme_design/faint.json"
{
  "tokens": {
    "base": [
      "tokens/primitives.tokens.json",
      "tokens/semantic.tokens.json",
      "tokens/components.tokens.json",
      "tokens/accent.tokens.json",
      "tokens/faint-time.tokens.json"
    ]
  }
}
```

```sh
lux-theme check dusk-faint
```

The check fails with `theme.contrast.error`. Each diagnostic reads `severity [rule] where: message`, and a contrast
message names the two tokens, the ratio found and required, the palette, the option values and the contexts. The rule
says where to look:

| Rules that start with | Look at |
|-----------------------|---------|
| `theme.manifest`, `theme.contract` | The identity and required members of `theme.json` |
| `theme.token`, `theme.colour`, `theme.alias` | A token file: a missing token, a wrong type or a broken alias |
| `theme.layout` | A layout or `layoutDefaults` |
| `theme.icon`, `theme.svg`, `theme.decoration` | An SVG file or its entry in the manifest |
| `theme.option`, `theme.settings` | `options` or `settings` |
| `theme.filter`, `theme.surface` | `filters` or `surfaces` |
| `theme.contrast` | Two colours that are too close |
| `theme.path`, `theme.file`, `theme.limit` | A file name, an unexpected file or a size limit |

`--strict` turns every warning except a contrast warning into an error. The official themes are checked that way.

## Check and pack

When the theme passes, pack it into one file and check what you packed:

```sh
lux-theme check --strict dusk
lux-theme pack dusk -o dusk.lux
lux-theme check dusk.lux
```

`pack` normalises the SVG and JSON files and prints the SHA-256 digest of the bundle. Packing the same folder again
gives the same bytes. For a build script, `--json` prints the result as one JSON document:

```sh
lux-theme check --json dusk.lux
```

## Use your theme

Build your folder into Lux with the CMake variable `LUX_THEMES`, which lists the theme folders a build embeds. You need
the tools that [CONTRIBUTING](../../CONTRIBUTING.md) lists for a desktop build.

```sh
cmake --preset release -DLUX_BUILD_TESTS=OFF -DLUX_THEMES="dusk;themes/classic"
cmake --build --preset release
```

The build compiles `dusk` with `lux-theme` and stops if the theme is rejected. The list replaces the official themes,
and its first folder is the default, so this player starts with Dusk and also holds Classic. It takes folders, not
`.lux` bundles. CMake remembers the list in the build directory; configure with `-ULUX_THEMES` to embed the official
themes again. [Embedding themes](../architecture/theme-bundle.md#embedding-themes-in-the-build) covers cross builds.

Two settings choose what a player draws from what it embeds:

- `ui.theme.id` is the `id` of a manifest, such as `cat.lux.theme.classic`. Empty selects the default theme.
- `ui.theme.options` is a list of `name=value` entries, such as `accent=amber`.

The desktop player draws its default theme when it does not embed the `id` it is given; `lux_ui_create` in the C API
fails instead. To see your theme, play a file with the [`lux-cli`](lux-cli.md) of this build.

Keep the `.lux` file and its source. [Signing a theme](signing-a-theme.md) describes how you will publish releases from
Lux 1.0.

## Register a bundle while the player runs

A tool that edits or previews themes can give a `.lux` bundle to a running player instead of building it in. This needs
a build of Lux configured with `-DLUX_THEME_RUNTIME_LOADER=ON`, which links the theme parser into the player
([compiled and runtime themes](../architecture/compiled-and-runtime-themes.md) lists what that costs). The npm package
and the default web, Apple and Android builds leave it out. Such a player registers nothing and reports
`theme.registry.unavailable`.

The steps are the same everywhere:

1. Register the bytes of the bundle. The player checks them as `lux-theme check` does.
2. Set `ui.theme.id` to the identifier of the theme. A UI that is already open changes without stopping playback.
3. Read the theme report. It says whether the operation worked and lists every diagnostic. Before there is a UI, it
   describes the registration, and creating the UI writes a new one.

Registering the same `id` again replaces the theme, at once if the settings already select it, so you can register each
saved bundle of a theme you are editing. A lower `version` needs an explicit downgrade, and the `id` of a theme that
the build holds needs an explicit change of publisher. You can also pass the digest of the bundle, as the 64
hexadecimal digits that `pack` prints after `sha256:`, and a bundle that differs is refused. When
`ui.theme.signature` is `required`, every registration is refused, because Lux does not verify signatures yet.

In C, the report is JSON text:

```c title="test/c_api/theme_guide_sample.c"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

static void PrintThemeReport(lux_handle player) {
  size_t size = 0;
  char* report = NULL;
  if (lux_theme_read_report(player, NULL, &size) !=
      LUX_STATUS_BUFFER_TOO_SMALL) {
    return;
  }
  report = malloc(size);
  if (report != NULL &&
      lux_theme_read_report(player, report, &size) == LUX_STATUS_OK &&
      fwrite(report, 1, size, stdout) == size) {
    putchar('\n');
  }
  free(report);
}

int UseDuskTheme(lux_handle player, const uint8_t* bundle, size_t bundle_size) {
  static const char kKey[] = "ui.theme.id";
  static const char kDusk[] = "com.example.theme.dusk";
  lux_theme_registration registration = {0};
  uint8_t registered = 0;
  int selected = 0;
  registration.struct_size = sizeof(registration);
  registration.bundle = bundle;
  registration.bundle_size = bundle_size;
  if (lux_theme_register(player, &registration, &registered) == LUX_STATUS_OK &&
      registered != 0) {
    selected = lux_settings_set(player, kKey, sizeof(kKey) - 1, kDusk,
                                sizeof(kDusk) - 1) == LUX_STATUS_OK;
  }
  PrintThemeReport(player);
  return selected;
}
```

On the web, `registerTheme` returns the report:

```js title="web/samples/theme_guide_sample.mjs"
export function useTheme(player, bundle) {
  const registration = player.registerTheme(bundle);
  if (!registration.registered) {
    return registration;
  }
  player.setSetting("ui.theme.id", registration.id);
  return player.getThemeReport();
}
```

In Swift:

```swift title="tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/ThemeGuideSample.swift"
import Foundation
import LuxConsumer

@MainActor
func useTheme(_ bundle: Data, on player: LuxPlayer) throws -> LuxThemeReport? {
    let registration = try player.registerTheme(bundle)
    guard registration.registered == true else {
        return registration
    }
    try player.setSetting(registration.id, for: LuxSettings.uiThemeId)
    return try player.themeReport
}
```

In Kotlin:

```kotlin title="antumbra/android/core/src/test/kotlin/com/example/themes/ThemeGuideSample.kt"
package com.example.themes

import cat.lux.core.LuxPlayer
import cat.lux.core.LuxThemeReport
import cat.lux.settings.LuxSettings

fun useTheme(player: LuxPlayer, bundle: ByteArray): LuxThemeReport? {
    val registration = player.registerTheme(bundle)
    if (registration.registered != true) {
        return registration
    }
    player.setSetting(LuxSettings.UI_THEME_ID, registration.id)
    return player.themeReport
}
```
