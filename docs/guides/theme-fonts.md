# Theme fonts

A theme can bundle the fonts for the player's interface text. This guide covers the order in which fonts are tried,
how to declare a face and the rules a face must pass. The contract behind it is
[ADR-0069](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md), "Fonts".

**Status:** `lux-theme` checks, subsets and packs theme fonts as described here. The web player draws the fonts of a
theme built into it. The native renderers do not draw a bundled font yet: they use their own or the inherited font.

## The font order

Every piece of interface text tries these in order:

1. The theme's bundled font, if the theme declares one and it passes the checks below.
2. The inherited font: on the web, the font of the page around the player; in a native app, the font the app registers.
3. The system interface font.

A character that one font lacks falls to the next, so a title in another script still shows. A `fontFamily` token is a
list of bundled font keys, `inherit` and `system`, and it ends with `system`. The default is `["inherit", "system"]`. A
theme cannot name an installed font, so it cannot find out which fonts a device has.

## Declare a font

This example bundles one Hebrew face. Put the face and its licence text in `fonts/`, then add these members to the
`theme.json` of a copy of the official [classic theme](../../themes/classic/theme.json):

```json title="test/themes/guide/fonts/theme.patch.json"
{
  "id": "cat.example.theme.fonts",
  "name": "Font example",
  "fonts": {
    "hebrew": {
      "family": "Noto Sans Hebrew",
      "licence": "OFL-1.1",
      "licenceFile": "fonts/ofl.txt",
      "unicodeRanges": ["U+0590-05FF"],
      "faces": [
        {
          "file": "fonts/hebrew.ttf",
          "weight": 400,
          "style": "normal"
        }
      ]
    }
  },
  "tokens": {
    "base": [
      "tokens/primitives.tokens.json",
      "tokens/semantic.tokens.json",
      "tokens/components.tokens.json",
      "tokens/type.tokens.json"
    ]
  }
}
```

The key, `hebrew`, is how tokens refer to the family. A face can give one `weight` or, for a variable font, the lowest
and highest weight, and a `style` of `normal` or `italic`.

Then point the interface font token at the key, in `tokens/type.tokens.json`:

```json title="test/themes/guide/fonts/tokens/type.tokens.json"
{
  "typography": {
    "font_family": {
      "$type": "fontFamily",
      "ui": {
        "$value": ["hebrew", "inherit", "system"]
      }
    }
  }
}
```

Latin characters are not in the bundled face, so they fall to the next font in the order. Check and pack the folder
with [`lux-theme`](../../antumbra/apps/lux-theme/README.md):

```sh
lux-theme check --strict my-theme
lux-theme pack --strict -o my-theme.luxtheme my-theme
```

The classic theme reports some contrast warnings. A warning does not reject a theme.

## Rules for a face

Every face goes through the OpenType Sanitizer, and the player receives the sanitiser's rewrite, never your bytes.
`lux-theme` rejects a theme that breaks a rule. A player that loads a bundle at run time rejects the whole theme when it
breaks a stored size limit, the licence rule or the count. When a face fails one of the other rules, the player drops
that family with a warning, keeps the theme and uses the next font in the order.

| Rule | Limit or requirement | Diagnostic |
|------|----------------------|------------|
| Format | TrueType, OpenType or WOFF2; no collections or WOFF 1 | `theme.font.format` |
| Size of one face | At most 256 KiB as stored | `theme.limit.font` |
| Size of all faces | At most 512 KiB as stored | `theme.limit.fonts` |
| Unpacked size | At most 1 MiB | `theme.font.unpacked` |
| Glyphs | At most 2,048 | `theme.font.glyphs` |
| Embedding | The font's `OS/2` table must allow it | `theme.font.embedding` |
| Licence | An SPDX expression in `licence` and a `licenceFile` that is not empty | `theme.font.licence`, `theme.font.licence_file` |
| Count | Two families and four faces in total | `theme.font.limit` |

The 256 KiB limit applies to the file in your folder, before any subsetting. Cut a larger font down to the characters
you need with a font tool first.

**Hinting** instructions are programs, which the player does not accept. `lux-theme pack` removes them. In a bundle that
still has them, the face fails with `theme.font.hinting`.

## Subsetting

`lux-theme pack` keeps only the characters in `unicodeRanges`. Without that member it keeps Basic Latin, Latin-1
Supplement and General Punctuation, so declare the ranges for any other script, as the example does. It keeps the
OpenType features that text shaping applies by default, such as `kern`, `liga` and `mark`, the features listed in
`features`, and always `tnum`. It drops other optional features.

The SIL Open Font License treats subsetting as modification. If your font declares a reserved font name and the subset
still carries it, `lux-theme` reports `theme.font.reserved_name`: rename the font, then pack it.

With `--strict`, the packed faces must total at most 128 KiB (`theme.limit.fonts.official`). Official themes are held
to that budget.

## Built-in themes

`lux-theme compile`, which the build runs for a theme folder in `LUX_THEMES`, applies the same rules and rewrites each
face as `pack` does. A face that breaks a rule rejects the theme. The compiled theme carries the rewritten faces, and
the player hands them to the renderer in the [theme fonts section](../architecture/ui-projection.md#theme_fonts).

## Timecodes

Timecodes use tabular figures, so that the display does not change width as it counts, and a theme cannot turn this
off. `lux-theme pack` therefore always keeps `tnum`. For a font without that feature, ADR-0069 has the renderer give
each digit a cell as wide as the widest one.

## The web player

The WebAssembly build leaves out the sanitiser (`LUX_THEME_FONTS` is off) until the size it adds is measured. A build
without it registers no font from a bundle loaded at run time: it reports `font_sanitiser_unavailable` and uses the
inherited font. Fonts built into the app with the theme are not affected.

The [web player element](../architecture/web-player-element.md#bundled-theme-fonts) gives each face to the browser as
a `FontFace` built from memory, which needs no `font-src` in the page's content security policy.
