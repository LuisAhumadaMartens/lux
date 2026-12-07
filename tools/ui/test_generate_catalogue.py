import json
import xml.etree.ElementTree as ET
import unittest

import generate_catalogue


def android_resource_value(text):
    result = []
    quoted = False
    pending_space = False
    index = 0
    while index < len(text):
        char = text[index]
        if char == "\\":
            if pending_space:
                result.append(" ")
                pending_space = False
            index += 1
            escape = text[index]
            if escape == "u":
                result.append(chr(int(text[index + 1:index + 5], 16)))
                index += 4
            else:
                result.append({"n": "\n", "t": "\t"}.get(escape, escape))
            pending_space = False
        elif char == '"':
            quoted = not quoted
        elif char == "'" and not quoted:
            raise ValueError("unescaped apostrophe")
        elif char.isspace() and not quoted:
            pending_space = bool(result)
        else:
            if pending_space:
                result.append(" ")
                pending_space = False
            result.append(char)
        index += 1
    if quoted:
        raise ValueError("unterminated quote")
    return "".join(result)


class CatalogueGeneratorTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        cls.messages = generate_catalogue.validate(source)
        cls.outputs = generate_catalogue.render(cls.messages)

    def test_generated_files_match_the_golden_outputs(self):
        for relative, content in self.outputs.items():
            with self.subTest(path=relative):
                self.assertEqual(
                    (generate_catalogue.ROOT / relative).read_text(encoding="utf-8"),
                    content,
                )

    def test_outputs_are_deterministic(self):
        self.assertEqual(
            self.outputs,
            generate_catalogue.render(generate_catalogue.validate(
                json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8")))),
        )

    def test_all_target_resources_preserve_the_same_locale_patterns(self):
        web = json.loads(self.outputs["antumbra/generated/ui-strings.json"])
        apple = json.loads(self.outputs["antumbra/generated/Localizable.xcstrings"])
        android = {}
        for locale, directory in (
                ("en", "values"), ("ru", "values-ru"),
                ("en-XA", "values-en-rXA"), ("ar-XB", "values-ar-rXB")):
            root = ET.fromstring(self.outputs[
                f"antumbra/generated/ui_strings/android/res/{directory}/strings.xml"])
            android[locale] = {
                item.attrib["name"]: android_resource_value(item.text or "")
                for item in root.findall("string")
            }
        for message in self.messages:
            key = message["key"]
            patterns = generate_catalogue.locale_patterns(message)
            self.assertEqual(web["messages"][key]["locales"], patterns)
            for locale, pattern in patterns.items():
                with self.subTest(key=key, locale=locale):
                    self.assertEqual(
                        apple["strings"][key]["localizations"][locale]
                        ["stringUnit"]["value"],
                        pattern,
                    )
                    self.assertEqual(
                        android[locale][key.replace(".", "_")],
                        pattern,
                    )
                    self.assertIn(
                        generate_catalogue.cpp_string(pattern),
                        self.outputs[
                            "antumbra/desktop_ui/internal_include/lux/"
                            "desktop_ui/ui_strings/generated/strings.h"],
                    )
                    self.assertIn(
                        json.dumps(pattern, ensure_ascii=False),
                        self.outputs["antumbra/generated/UiStringCatalogue.ts"],
                    )
                    self.assertIn(
                        generate_catalogue.kotlin_string(pattern),
                        self.outputs["antumbra/generated/UiStringCatalogue.kt"],
                    )
                    self.assertIn(
                        generate_catalogue.swift_string(pattern),
                        self.outputs["antumbra/generated/UiStringCatalogue.swift"],
                    )

    def test_every_runtime_key_has_one_catalogue_entry(self):
        self.assertEqual(
            generate_catalogue.check_keys(self.messages, generate_catalogue.ROOT),
            [],
        )
        self.assertEqual(len({message["key"] for message in self.messages}),
                         len(self.messages))

    def test_missing_and_unused_key_checks_are_symmetric(self):
        self.assertEqual(
            generate_catalogue.key_problems({"a.one", "a.two"}, {"a.one", "a.three"}),
            [
                "missing catalogue keys: a.three",
                "unused catalogue keys: a.two",
            ],
        )

    def test_rejects_unrepresentable_message_syntax(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        source["messages"][0]["locales"]["en"] = (
            "{seconds, plural, one {one second} other {# seconds} offset:1}")
        with self.assertRaisesRegex(ValueError, "selector branch requires a body"):
            generate_catalogue.validate(source)

    def test_rejects_exact_plural_selectors(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        source["messages"][0]["locales"]["en"] = (
            "{seconds, plural, =1.0 {one second} other {# seconds}}")
        with self.assertRaisesRegex(ValueError, "exact-number plural branches"):
            generate_catalogue.validate(source)

    def test_rejects_argument_contract_drift(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        source["messages"][0]["arguments"] = {}
        with self.assertRaisesRegex(ValueError, "argument usage differs"):
            generate_catalogue.validate(source)

    def test_kotlin_interpolation_and_android_xml_are_escaped(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        message = next(item for item in source["messages"]
                       if item["key"] == "control.play")
        message["locales"]["en"] = "Pay $price & <press>"
        message["locales"]["ru"] = "Pay $price & <press>"
        outputs = generate_catalogue.render(generate_catalogue.validate(source))
        self.assertIn(r"Pay \$price & <press>",
                      outputs["antumbra/generated/UiStringCatalogue.kt"])
        android = ET.fromstring(outputs[
            "antumbra/generated/ui_strings/android/res/values/strings.xml"])
        resource = android.find("string[@name='control_play']")
        self.assertIsNotNone(resource)
        self.assertEqual(resource.text, "Pay $price & <press>")

    def test_android_resources_use_android_string_escaping(self):
        cases = (
            "Say \"hi\" it's",
            "Back\\slash and \\n",
            "@android:string/ok",
            "?attr/colour",
            "  padded  and  spaced  ",
            "line\nbreak\ttab\rreturn",
            "100% {count} \\u0041",
        )
        for text in cases:
            with self.subTest(text=text):
                escaped = generate_catalogue.android_escape(text)
                self.assertEqual(android_resource_value(escaped), text)
                root = ET.fromstring(
                    f"<resources><string>{generate_catalogue.html.escape(escaped, quote=False)}"
                    "</string></resources>")
                self.assertEqual(android_resource_value(root[0].text), text)
        self.assertNotIn("'", generate_catalogue.android_escape("it's").replace("\\'", ""))

    def test_android_resources_carry_escaped_patterns(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        message = next(item for item in source["messages"]
                       if item["key"] == "control.play")
        message["locales"]["en"] = "Do \"play\" \\ @now"
        message["locales"]["ru"] = "Do \"play\" \\ @now"
        outputs = generate_catalogue.render(generate_catalogue.validate(source))
        android = ET.fromstring(outputs[
            "antumbra/generated/ui_strings/android/res/values/strings.xml"])
        resource = android.find("string[@name='control_play']")
        self.assertEqual(android_resource_value(resource.text), "Do \"play\" \\ @now")

    def test_cpp_non_bmp_characters_use_valid_universal_escapes(self):
        self.assertEqual(generate_catalogue.cpp_string("Play \U0001f600"),
                         r'"Play \U0001f600"')
        self.assertEqual(generate_catalogue.cpp_string(r"\ud83d\ude00"),
                         r'"\\ud83d\\ude00"')

    def test_rejects_text_that_xml_resources_cannot_encode(self):
        source = json.loads(generate_catalogue.CATALOGUE.read_text(encoding="utf-8"))
        message = next(item for item in source["messages"]
                       if item["key"] == "control.play")
        message["locales"]["en"] = "Play\u0000"
        with self.assertRaisesRegex(ValueError, "unsupported by XML"):
            generate_catalogue.validate(source)


if __name__ == "__main__":
    unittest.main()
