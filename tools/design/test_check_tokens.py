import contextlib
import io
import json
import pathlib
import shutil
import tempfile
import unittest

import generate_tokens
import token_fixture
import token_model
from token_contract import contrast_threshold
from check_tokens import (
    CSS_SYNTAX,
    check_contrast,
    contrast_ratio,
    form_contrast,
    require_description,
    resolve_tokens,
    run,
    tokens_in,
)

REPOSITORY = pathlib.Path(__file__).resolve().parents[2]


class DesignTokenChecksTest(unittest.TestCase):
    def test_root_token_uses_reserved_path_segment(self):
        tokens = list(tokens_in({
            "button": {
                "$type": "color",
                "$root": {
                    "$value": {
                        "colorSpace": "srgb",
                        "components": [0, 0, 0],
                    }
                },
            }
        }))
        self.assertEqual(tokens[0][0], ("button", "$root"))

    def test_tokens_require_non_empty_descriptions(self):
        require_description("Neutral palette shade for surfaces.", "color.neutral.0")
        for description in (None, "", "  "):
            with self.subTest(description=description):
                with self.assertRaisesRegex(ValueError, "non-empty \\$description"):
                    require_description(description, "color.neutral.0")

    def test_alias_cycles_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "circular alias"):
            resolve_tokens({
                "a": {"$type": "number", "$value": "{b}"},
                "b": {"$type": "number", "$value": "{a}"},
            })

    def test_alias_targets_must_exist_and_match_type(self):
        with self.assertRaisesRegex(ValueError, "unresolved alias target"):
            resolve_tokens({"a": {"$type": "number", "$value": "{missing}"}})
        with self.assertRaisesRegex(ValueError, "aliases a color token"):
            resolve_tokens({
                "a": {"$type": "number", "$value": "{b}"},
                "b": {
                    "$type": "color",
                    "$value": {"colorSpace": "srgb", "components": [0, 0, 0]},
                },
            })

    def test_shadow_subvalue_aliases_resolve(self):
        shadow = {
            "color": "{palette.black}",
            "offsetX": "{space.zero}",
            "offsetY": "{space.zero}",
            "blur": "{space.zero}",
            "spread": "{space.zero}",
        }
        resolved = resolve_tokens({
            "palette": {
                "black": {
                    "$type": "color",
                    "$value": {"colorSpace": "srgb", "components": [0, 0, 0]},
                }
            },
            "space": {
                "$type": "dimension",
                "zero": {"$value": {"value": 0, "unit": "px"}},
            },
            "elevation": {"$type": "shadow", "$value": shadow},
        })
        self.assertEqual(resolved[("elevation",)][1]["color"], {
            "colorSpace": "srgb",
            "components": [0, 0, 0],
        })
        self.assertEqual(resolved[("elevation",)][1]["offsetX"], {
            "value": 0,
            "unit": "px",
        })

    def test_wcag_black_white_ratio(self):
        black = {"colorSpace": "srgb", "components": [0, 0, 0]}
        white = {"colorSpace": "srgb", "components": [1, 1, 1]}
        self.assertAlmostEqual(contrast_ratio(black, white), 21)

    def test_button_focus_pairs_fail_then_pass_in_both_high_contrast_schemes(self):
        black = {"colorSpace": "srgb", "components": [0, 0, 0]}
        white = {"colorSpace": "srgb", "components": [1, 1, 1]}
        yellow = {"colorSpace": "srgb", "components": [1, 1, 0]}
        foreground = "player.button.foreground.focus"
        background = "player.button.background.focus"
        pair = {"foreground": foreground, "background": background, "role": "text"}
        for scheme, surface, text, failing in [("dark", white, black, yellow), ("light", black, white, black)]:
            with self.subTest(scheme=scheme):
                selection = {"scheme": scheme, "contrast": "high"}
                with self.assertRaisesRegex(ValueError, "player.button.foreground.focus"):
                    check_contrast({foreground: failing, background: surface}, selection, {}, [pair])
                check_contrast({foreground: text, background: surface}, selection, {}, [pair])

    def test_translucent_foreground_is_composited_over_opaque_background(self):
        half_black = {
            "colorSpace": "srgb",
            "components": [0, 0, 0],
            "alpha": 0.5,
        }
        white = {"colorSpace": "srgb", "components": [1, 1, 1]}
        self.assertAlmostEqual(contrast_ratio(half_black, white), 3.98, places=2)

    def test_translucent_background_requires_an_opaque_backdrop(self):
        translucent_white = {
            "colorSpace": "srgb",
            "components": [1, 1, 1],
            "alpha": 0.5,
        }
        black = {"colorSpace": "srgb", "components": [0, 0, 0]}
        with self.assertRaisesRegex(ValueError, "declared opaque backdrop"):
            contrast_ratio(black, translucent_white)


    def test_contrast_is_the_lowest_ratio_among_the_emitted_color_forms(self):
        vivid = {"colorSpace": "oklch", "components": [0.76, 0.27, 60]}
        grey = {"colorSpace": "oklch", "components": [0.6, 0, 0]}
        ratios = [form_contrast(vivid, grey, None, form) for form in (
            "srgb", "native-p3", "authored", ("rec2020", frozenset(CSS_SYNTAX)))]
        self.assertEqual(len({round(ratio, 3) for ratio in ratios}), 4)
        mixed = form_contrast(vivid, grey, None, ("srgb", frozenset({"oklch"})))
        self.assertLess(mixed, min(ratios))
        self.assertEqual(contrast_ratio(vivid, grey), mixed)
        narrow = {"colorSpace": "oklch", "components": [0.65, 0.15, 270]}
        ratios = [form_contrast(narrow, grey, None, form) for form in (
            "srgb", "native-p3", "authored", ("rec2020", frozenset(CSS_SYNTAX)))]
        self.assertAlmostEqual(min(ratios), max(ratios), places=3)

    def test_rec2020_mapping_can_fail_an_otherwise_passing_contrast_pair(self):
        foreground = {"colorSpace": "oklch", "components": [0.76, 0.27, 220]}
        background = {"colorSpace": "srgb", "components": [72 / 255] * 3}
        for form in ("srgb", "native-p3", "authored"):
            self.assertGreater(form_contrast(foreground, background, None, form), 4.5)
        self.assertAlmostEqual(contrast_ratio(foreground, background), 4.451, places=3)

    def test_oklch_black_and_white_reach_the_wcag_maximum(self):
        black = {"colorSpace": "oklch", "components": [0, 1, 220]}
        white = {"colorSpace": "oklch", "components": [1, 1, 60]}
        self.assertAlmostEqual(contrast_ratio(black, white), 21, places=4)


class TokenTree:
    def __init__(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        token_fixture.copy_sources(self.root)
        contract = pathlib.Path("design/contract/contract.json")
        (self.root / contract.parent).mkdir(parents=True)
        shutil.copyfile(REPOSITORY / contract, self.root / contract)

    def edit_resolver(self, change):
        self.edit_file(self.root / "tools/design/classic.resolver.json", change)

    def edit(self, name, change):
        self.edit_file(self.root / "themes/classic/tokens" / name, change)

    def edit_file(self, path, change):
        data = json.loads(path.read_text(encoding="utf-8"))
        change(data)
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")

    def run(self):
        with contextlib.redirect_stdout(io.StringIO()):
            run(self.root)

    def close(self):
        self.directory.cleanup()


class TokenFailureFixturesTest(unittest.TestCase):
    def tree(self):
        tree = TokenTree()
        self.addCleanup(tree.close)
        return tree

    def assert_fails(self, tree, pattern):
        with self.assertRaisesRegex(ValueError, pattern):
            tree.run()

    def test_unmodified_base_set_passes(self):
        self.tree().run()

    def test_legacy_modifier_warns_once_per_file_and_generates_identical_outputs(self):
        tree = self.tree()
        tokens = tree.root / "themes/classic/tokens"
        expected = generate_tokens.render(token_model.load(tokens))
        path = tree.root / "tools/design/classic.resolver.json"
        path.write_text(path.read_text().replace('"scheme"', '"theme"').replace(
            "#/modifiers/scheme", "#/modifiers/theme"), encoding="utf-8")
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            self.assertEqual(generate_tokens.render(token_model.load(tokens)), expected)
        self.assertEqual(len(errors.getvalue().splitlines()), 1)
        self.assertIn(str(path), errors.getvalue())
        self.assertIn("deprecated", errors.getvalue())

    def test_declaring_the_modifier_twice_is_ambiguous(self):
        tree = self.tree()
        tree.edit_resolver(lambda doc: doc["modifiers"].update(theme=doc["modifiers"]["scheme"]))
        self.assert_fails(tree, "theme and scheme name the same modifier")

    def test_target_range_is_checked_per_density(self):
        tree = self.tree()
        def shrink(data):
            data["target"]["size"]["minimum"]["$value"] = {"value": 47, "unit": "px"}
        tree.edit("density-phone.tokens.json", shrink)
        self.assert_fails(tree, r"target.minimum is 47 px, outside the bounds .*phone")

    def test_broken_alias_names_the_missing_target(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].update(
            {"$value": "{color.blue.999}"}))
        self.assert_fails(tree, r"unresolved alias target color\.blue\.999")

    def test_alias_cycle_names_the_token(self):
        tree = self.tree()

        def change(data):
            surface = data["color"]["surface"]
            surface["base"]["$value"] = "{color.surface.elevated}"
            surface["elevated"]["$value"] = "{color.surface.base}"

        tree.edit("semantic.tokens.json", change)
        self.assert_fails(tree, r"circular alias at color\.surface\.")

    def test_wrong_type_is_reported_against_the_alias_target(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].update(
            {"$type": "dimension"}))
        self.assert_fails(
            tree, r"color\.accent\.played aliases a color token, expected dimension")

    def test_unknown_type_is_rejected(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].update(
            {"$type": "gradient", "$value": {"colorSpace": "srgb", "components": [0, 0, 0]}}))
        self.assert_fails(tree, r"token type 'gradient' is outside this base-set checker")

    def test_raw_value_in_semantic_tier_is_rejected(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].update(
            {"$value": {"colorSpace": "srgb", "components": [0, 0.4, 1]}}))
        self.assert_fails(tree, r"semantic token color\.accent\.played holds a raw value")

    def test_semantic_alias_to_semantic_requires_deprecation(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].update(
            {"$value": "{color.border.subtle}"}))
        self.assert_fails(
            tree, r"color\.accent\.played aliases semantic token color\.border\.subtle "
            r"without \$deprecated")

    def test_deprecated_same_tier_alias_is_accepted(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"].update({
            "played_legacy": {
                "$value": "{color.accent.played}",
                "$description": "Deprecated name for color.accent.played.",
                "$deprecated": "Renamed to color.accent.played.",
            }}))
        tree.run()

    def test_deprecated_alias_to_a_component_token_is_rejected(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"].update({
            "played_legacy": {
                "$value": "{player.button.background.$root}",
                "$description": "Deprecated name.",
                "$deprecated": True,
            }}))
        self.assert_fails(tree, r"color\.accent\.played_legacy must reference a primitive token")

    def test_component_may_not_reference_a_primitive(self):
        tree = self.tree()
        tree.edit("components.tokens.json", lambda data: data["player"]["button"]["background"][
            "$root"].update({"$value": "{color.blue.500}"}))
        self.assert_fails(
            tree, r"component token player\.button\.background\.\$root references primitive "
            r"token color\.blue\.500")

    def test_low_contrast_pair_reports_ratio_and_minimum(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["text"]["primary"].update(
            {"$value": "{color.scheme.normal.surface}"}))
        self.assert_fails(
            tree, r"color\.text\.primary on color\.surface\.base is 1\.000:1, below the "
            r"4\.5:1 minimum")

    def test_oklch_components_outside_their_ranges_are_rejected(self):
        for components in (
            [1.2, 0.1, 200], [0.5, -0.1, 200], [0.5, 0.1, 360], [50, 0.1, 200],
            [0.5, 1.000001, 20], [0.5, 1e140, 20], [0.5, 10**400, 20],
        ):
            with self.subTest(components=components):
                tree = self.tree()
                tree.edit("primitives.tokens.json", lambda data: data["color"]["blue"]["500"].update(
                    {"$value": {"colorSpace": "oklch", "components": components}}))
                self.assert_fails(tree, r"color\.blue\.500.*OKLCH components must be a lightness")

    def test_missing_oklch_components_are_rejected(self):
        tree = self.tree()
        tree.edit("primitives.tokens.json", lambda data: data["color"]["blue"]["500"].update(
            {"$value": {"colorSpace": "oklch", "components": [0.5, 0.1, "none"]}}))
        self.assert_fails(tree, r"color components must be finite numbers")

    def test_unsupported_color_space_is_rejected(self):
        tree = self.tree()
        tree.edit("primitives.tokens.json", lambda data: data["color"]["blue"]["500"].update(
            {"$value": {"colorSpace": "oklab", "components": [0.5, 0.1, 0.1]}}))
        self.assert_fails(tree, r"must be three-component OKLCH, sRGB, Display P3 or Rec\. 2020")

    def test_hex_that_differs_from_the_srgb_fallback_is_rejected(self):
        tree = self.tree()
        tree.edit("primitives.tokens.json", lambda data: data["color"]["neutral"]["50"][
            "$value"].update({"hex": "#f8fafd"}))
        self.assert_fails(
            tree, r"color\.neutral\.50: hex fallback #f8fafd must be the sRGB fallback #f8fafc")

    def test_out_of_gamut_oklch_color_is_accepted_with_its_mapped_hex(self):
        tree = self.tree()
        tree.edit("primitives.tokens.json", lambda data: data["color"]["scheme"]["high"][
            "focus"].update({"$value": {
                "colorSpace": "oklch", "components": [0.96476, 0.24503, 110.23],
                "hex": "#feff00"}}))
        tree.run()

    def test_rec2020_color_keeps_the_hex_of_its_bt2020_fallback(self):
        def grey(value):
            return lambda data: data["color"]["neutral"]["500"].update({"$value": {
                "colorSpace": "rec2020", "components": [0.5, 0.5, 0.5], "hex": value}})

        tree = self.tree()
        tree.edit("primitives.tokens.json", grey("#8b8b8b"))
        tree.run()
        tree.edit("primitives.tokens.json", grey("#787878"))
        self.assert_fails(
            tree, r"color\.neutral\.500: hex fallback #787878 must be the sRGB fallback #8b8b8b")

    def test_missing_description_is_rejected(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"]["played"].pop(
            "$description"))
        self.assert_fails(tree, r"color\.accent\.played: token requires a non-empty \$description")

    def test_name_outside_the_lower_snake_rule_is_rejected(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["accent"].update(
            {"Played": data["color"]["accent"]["played"]}))
        self.assert_fails(tree, r"color\.accent\.Played: invalid lower_snake path segment")

    def test_tier_metadata_must_match_the_source_file(self):
        tree = self.tree()
        tree.edit("semantic.tokens.json", lambda data: data["color"]["surface"]["base"][
            "$extensions"]["com.lux"].update({"tier": "component"}))
        self.assert_fails(tree, r"declares tier 'component' but lives in the semantic tier file")


class RoleTest(unittest.TestCase):
    def test_large_text_uses_the_resolved_size_and_weight(self):
        pair = {"role": "large_text", "fontSize": "size", "fontWeight": "weight"}
        for unit, size, weight, minimum in [
            ("px", 24, 400, 3), ("px", 18.66, "bold", 3),
            ("px", 18.65, 700, 4.5), ("px", 23, "regular", 4.5), ("rem", 1.5, 400, 3)
        ]:
            with self.subTest(size=size, weight=weight):
                self.assertEqual(contrast_threshold(pair, {
                    "size": {"value": size, "unit": unit}, "weight": weight,
                }), minimum)


class ScrimContrastTest(unittest.TestCase):
    def resolved(self, scrim_alpha):
        def color(components, alpha=None):
            value = {"colorSpace": "srgb", "components": components}
            if alpha is not None:
                value["alpha"] = alpha
            return value

        return {"text": color([1, 1, 1]), "scrim": color([0, 0, 0], scrim_alpha), "frame": color([1, 1, 1])}

    def test_scrim_is_composited_over_its_declared_backdrop(self):
        pairs = [{"foreground": "text", "background": "scrim", "backdrop": "frame", "role": "text"}]
        measured = {}
        check_contrast(self.resolved(0.72), {"scheme": "dark", "contrast": "normal"}, measured, pairs)
        self.assertAlmostEqual(next(iter(measured.values())), 9.23, places=2)

    def test_scrim_too_translucent_for_its_backdrop_fails(self):
        pairs = [{"foreground": "text", "background": "scrim", "backdrop": "frame", "role": "text"}]
        with self.assertRaisesRegex(ValueError, r"text on scrim is 1\.\d+:1, below the 4\.5:1"):
            check_contrast(
                self.resolved(0.1), {"scheme": "dark", "contrast": "high"}, {}, pairs)

    def test_media_text_is_checked_over_black_and_white_pictures(self):
        pairs = [{"foreground": "text", "background": "scrim", "role": "media_text"}]
        dark = {"scheme": "dark", "contrast": "normal"}
        measured = {}
        check_contrast(self.resolved(0.72), dark, measured, pairs)
        self.assertAlmostEqual(next(iter(measured.values())), 9.23, places=2)
        with self.assertRaisesRegex(ValueError, r"text on scrim is 1\.\d+:1, below the 4\.5:1"):
            check_contrast(self.resolved(0.1), dark, {}, pairs)

    def test_media_text_follows_the_dark_scheme_only(self):
        pairs = [{"foreground": "text", "background": "scrim", "role": "media_text"}]
        measured = {}
        check_contrast(self.resolved(0.1), {"scheme": "light", "contrast": "normal"}, measured, pairs)
        self.assertEqual(measured, {})


if __name__ == "__main__":
    unittest.main()
