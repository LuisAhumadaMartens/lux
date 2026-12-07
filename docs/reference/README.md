# Reference

Reference pages document generated resources and API contracts. Where a page is generated, its generator owns it, so
never edit it by hand ([ADR-0022](../adr/0022-documentation-site-and-api-reference.md)).

| Reference | Source | Status |
|-----------|--------|--------|
| [Error catalogue](error-catalogue.md) | `errors/catalogue.toml`, through `tools/errors/generate.py` | Published |
| [UI string catalogue](ui-strings.md) | `ui/strings.json`, through `tools/ui/generate_catalogue.py` | Partial: desktop formatting; native consumers pending |
| [HTMLMediaElement conformance](html-media-element-conformance.md) | `umbra/player/conformance.toml`, through `tools/api_conformance/generate.py` | Published |
| [Settings reference](settings/README.md) | The settings schema ([ADR-0017](../adr/0017-settings-schema-and-configuration.md)), through `tools/settings/generate.py` | Published |
| C++ API reference: Umbra and the C ABI | Installed public headers and the sidecars in `docs/api/cpp/`, through Doxygen | Published at `/api/cpp/` on the site by #63 |
| TypeScript, Kotlin and Swift API references | Each SDK's public declarations and sidecars | Published at `/api/typescript/`, `/api/kotlin/` and `/api/swift/` in M2, M6 and M7 |

The documentation site lists every page in this directory under **Reference**, so generated pages appear in its
navigation without further changes. API references are separate HTML trees that the Pages workflow adds to the
site; see [CONTRIBUTING.md](../../CONTRIBUTING.md#documentation-site).
