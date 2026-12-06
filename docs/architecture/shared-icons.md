# Shared icons

The original paths in `design/icons/icons.json` define the control glyphs and their `icon.*` names. Aliases preserve
the names already emitted by the headless UI. Unknown desktop tokens fall back to a dot; application-registered
icons are not yet supported by the desktop renderer.

Run `python3 tools/icons/generate.py` after changing the source, and commit its outputs. The generator accepts closed
absolute `M` and `L` polygon paths on a 24-unit grid. Subpaths must have the same winding and their filled regions
are combined. This restricted format lets each output use the same silhouettes without a platform-specific path
parser. It emits:

- an embedded desktop signed-distance-field atlas and token table;
- SVG files and a token map under `web/generated/icons/`;
- Android vector drawables and a token map under `antumbra/generated/android/`;
- an Apple vector asset catalogue and token map under `antumbra/generated/apple/`.

The desktop renderer consumes its atlas now. Web, Android and Apple UI renderers are future work and do not yet
package or consume these assets. The source paths are Lux-owned; no third-party icon licence is required.

`python3 tools/icons/generate.py --check` detects missing, changed and unexpected generated files. The icon tests
compare platform paths and token maps to the source, check the atlas silhouette and compare the icon sheet against
the reviewed golden image. `tools/icons/check_literals.py` checks renderer code for literal vector paths outside
the generated set. These checks also run in CTest.
