# Shared icons

The original paths in `design/icons/icons.json` define the control glyphs and their `icon.*` names. Aliases preserve
the names already emitted by the headless UI. Unknown desktop tokens fall back to a dot; application-registered
icons are not yet supported by the desktop renderer.

Run `python3 tools/icons/generate.py` after changing the source, and commit its outputs. The generator accepts closed
absolute `M` and `L` polygon paths on a 24-unit grid. Each polygon must be simple, with no self-intersections,
touching non-adjacent edges, repeated vertices, or overlapping adjacent edges. The generator also rejects polygons
that become invalid at raster precision. Subpaths must have the same winding and their filled regions are combined.
These restrictions keep the desktop even-odd rasterisation consistent with the vector assets' non-zero fill. It
emits:

- an embedded desktop signed-distance-field atlas and token table;
- SVG files and a token map under `web/generated/icons/`;
- Android vector drawables and a token map under `antumbra/generated/android/`;
- an Apple vector asset catalogue and token map under `antumbra/generated/apple/`.

The desktop renderer consumes its atlas now. The WASM build copies the web assets and a token-to-URL resolver to
`build/<preset>/web/ui/`; the resolver returns `null` for unknown tokens. Android's generated `res` directory
contains vector drawables and parallel `lux_icon_tokens` and `lux_icon_drawables` resource arrays for aliases.
The [Apple packaging workflow](apple-packaging.md) builds a separate icon bundle for each slice. Web, Android and
Apple UI renderers are future work and do not yet consume these assets. Android resource compilation remains
separate from those renderers. The source paths are Lux-owned; no third-party icon licence is required.

`python3 tools/icons/generate.py --check` detects missing, changed and unexpected generated files. The icon tests
compare platform paths and token maps to the source, check the atlas silhouette and compare the icon sheet against
the reviewed golden image. `tools/icons/check_literals.py` checks renderer code for literal vector paths outside
the generated set. The lint heuristically recognises literal Core Graphics path calls, Kotlin path calls including
relative and named-coordinate curves, and Canvas path arcs, ellipses and rectangles; it is not a complete language
parser and may miss other forms. It also recognises SwiftUI `Path` rectangle, rounded rectangle, and ellipse
initialisers and path-adding operations with literal decimal rectangle coordinates; ordinary `CGRect` layout
values are not checked.
These checks also run in CTest.

To compile and link the Android resources with the Android SDK, set `LUX_ANDROID_AAPT2` to the `aapt2`
executable and `LUX_ANDROID_JAR` to a platform `android.jar`, then run
`python3 tools/icons/test_icons.py`. The check links against a minimal API 28 manifest and verifies every compiled
drawable path and token-to-drawable mapping, including aliases, against the source. It is skipped when neither
variable is set; setting only one is an error. This validates the resources, not integration with a future Android
renderer or AAR.
