# UI string catalogue

Built-in UI strings are authored in [`ui/strings.json`](../../ui/strings.json) as ICU MessageFormat patterns. Each
key is dotted `lower_snake`; every message has a translator description and a declared argument contract. English and
Russian are shipped. English has the CLDR `one` and `other` cardinal categories; Russian has `one`, `few`, `many` and
`other`. The pseudo-locales `en-XA` (accented and expanded) and `ar-XB` (right-to-left layout) are generated from
English for renderer tests.

The stdlib-only generator is `tools/ui/generate_catalogue.py`. Run it to refresh generated resources, then run
`python3 tools/ui/generate_catalogue.py --check` to verify them. Generated files are committed and must not be edited
by hand. CI runs the same drift check, validates runtime keys against the catalogue and rejects unused catalogue
entries.

## Message contract

Patterns may use named arguments (`{code}`), plural selectors, select selectors and `#` inside a plural branch.
Selectors require an `other` branch. Number/date/time formatting styles, plural offsets, and other MessageFormat
constructs are rejected because the generated desktop formatter does not implement them. Argument names and types
must match the declaration for every locale. Renderers format numeric values with their platform's locale facilities;
the desktop formatter selects English and Russian plural categories without ICU4C.

The platform outputs contain the same ICU pattern source:

| Platform | Generated output |
|----------|------------------|
| C++ desktop | `antumbra/desktop_ui/internal_include/lux/desktop_ui/ui_strings/generated/strings.h` |
| TypeScript | `antumbra/generated/UiStringCatalogue.ts` |
| Web resource | `antumbra/generated/ui-strings.json` |
| Kotlin | `antumbra/generated/UiStringCatalogue.kt` |
| Android resources | `antumbra/generated/ui_strings/android/res/values*/strings.xml` |
| Swift | `antumbra/generated/UiStringCatalogue.swift` |
| Apple String Catalogue | `antumbra/generated/Localizable.xcstrings` |

The catalogue owns the `ui_strings` output directories so that it does not collide with the icon generator, which
rejects any file it does not own under its own directories. Android resource text is written with Android
string-resource escaping on top of XML escaping: backslashes, double quotes and apostrophes are backslash-escaped, a
leading `@` or `?` is escaped, newlines, tabs and carriage returns become `\n`, `\t` and `\u000d`, and a value with
leading, trailing or repeated spaces is wrapped in double quotes so that resource compilation preserves the ICU
pattern exactly. Apostrophe quoting is rejected in source patterns, so apostrophes never appear in shipped text.

The C++ desktop resolver formats this subset. The Kotlin, Swift and TypeScript modules and Android and Apple resources
currently expose pattern data only. Standard Android `getString`, Apple `String(localized:)`, and JavaScript string
lookup do not resolve these named ICU arguments and selectors; using those values directly would display the pattern
source. This is intentionally incomplete for non-desktop renderers, not a supported formatting capability. The
generated modules expose per-key patterns and locale-direction metadata (`ar-XB` is right-to-left), but callers must
not treat them as formatted strings.

Before a non-desktop renderer consumes this catalogue, a follow-up must provide and test a platform formatter for this
subset, including plural categories, select branches, argument escaping, and locale selection. A feasible boundary is
the platform ICU MessageFormat API on Android, with generated/tested formatters for Swift and TypeScript; the Apple
String Catalogue remains a resource source, not a formatter. Alternatively, change the schema to a common target-
representable format and make generation reject any message outside it. No such runtime formatter or new dependency
is claimed here.

## Integrator overrides

An application may supply its own string for a built-in key in its platform resource bundle, using the same stable key
and argument names and types. The Android XML resource identifier maps dots to underscores; for example,
`value.time_of_total` is `value_time_of_total`. Apple, web, Kotlin and Swift catalogue keys retain the dotted form.
Keep all declared arguments, including selector arguments, even if a translation does not display each argument in
every branch. For example, an override of `value.time_of_total` must accept `elapsed_s` and `total_s`; an override of
`error.message` must accept `category` and `code`. A platform should use its normal resource-override mechanism before
consulting the generated built-in pattern.

Application-owned custom-control and menu keys are deliberately outside the built-in catalogue and key check. Their
labels remain in the integrating application's own resources. Unknown keys passed to the desktop catalogue are
returned unchanged so the app's renderer integration can resolve them; this is not a fallback for missing built-in
translations.

## Key enforcement

The generator scans production C++ in `umbra/ui/` and `antumbra/desktop_ui/` for built-in control, value, announcement,
error, time and advertisement keys. Every such key must have an English entry, and every catalogue entry must be used.
The check intentionally ignores test fixtures and application-owned keys such as `app.cast` and `menu.quality`.
