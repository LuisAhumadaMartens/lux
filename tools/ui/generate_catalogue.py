import argparse
import html
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
CATALOGUE = ROOT / "ui/strings.json"
LOCALES = ("en", "ru")
PSEUDO_LOCALES = ("en-XA", "ar-XB")
LOCALE_DIRECTIONS = {"en": "ltr", "ru": "ltr", "en-XA": "ltr", "ar-XB": "rtl"}
ARGUMENT_TYPES = {"number", "string"}
KEY_PATTERN = re.compile(r"[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*)+")


def parse_pattern(pattern):
    def parse_message(index, nested=False):
        nodes = []
        text = []
        while index < len(pattern):
            char = pattern[index]
            if char == "}":
                if not nested:
                    raise ValueError("unexpected closing brace")
                if text:
                    nodes.append(("text", "".join(text)))
                return nodes, index + 1
            if char != "{":
                text.append(char)
                index += 1
                continue
            if text:
                nodes.append(("text", "".join(text)))
                text = []
            index += 1
            name, index = read_until(index, ",}")
            name = name.strip()
            if not name or not re.fullmatch(r"[a-z][a-z0-9_]*", name):
                raise ValueError("invalid argument name")
            if index >= len(pattern):
                raise ValueError("unterminated argument")
            if pattern[index] == "}":
                nodes.append(("argument", name))
                index += 1
                continue
            index += 1
            kind, index = read_until(index, ",}")
            kind = kind.strip()
            if kind not in ("plural", "select") or index >= len(pattern):
                raise ValueError("only plural and select arguments are supported")
            if pattern[index] != ",":
                raise ValueError("selector requires branches")
            index += 1
            branches = {}
            while index < len(pattern):
                while index < len(pattern) and pattern[index].isspace():
                    index += 1
                if index < len(pattern) and pattern[index] == "}":
                    index += 1
                    break
                selector, index = read_until(index, "{")
                selector = selector.strip()
                if not selector or index >= len(pattern) or pattern[index] != "{":
                    raise ValueError("selector branch requires a body")
                if selector in branches:
                    raise ValueError(f"duplicate selector branch {selector}")
                branch, index = parse_message(index + 1, True)
                branches[selector] = branch
            else:
                raise ValueError("unterminated selector")
            if "other" not in branches:
                raise ValueError("plural and select arguments require an other branch")
            if kind == "plural":
                if any(branch.startswith("=") for branch in branches):
                    raise ValueError("exact-number plural branches are not supported")
                if any(branch not in ("zero", "one", "two", "few", "many", "other")
                       for branch in branches):
                    raise ValueError("unsupported plural category")
            if kind == "select" and any(
                    not re.fullmatch(r"[a-z][a-z0-9_-]*", branch)
                    for branch in branches):
                raise ValueError("unsupported select option")
            nodes.append((kind, name, branches))
        if nested:
            raise ValueError("unterminated selector branch")
        if text:
            nodes.append(("text", "".join(text)))
        return nodes, index

    def read_until(index, chars):
        start = index
        while index < len(pattern) and pattern[index] not in chars:
            index += 1
        return pattern[start:index], index

    nodes, end = parse_message(0)
    if end != len(pattern):
        raise ValueError("trailing message content")
    return nodes


def pattern_arguments(nodes):
    found = set()
    for node in nodes:
        if node[0] in ("argument", "plural", "select"):
            found.add(node[1])
        if node[0] in ("plural", "select"):
            for branch in node[2].values():
                found.update(pattern_arguments(branch))
    return found


def validate(records):
    if (not isinstance(records, dict) or set(records) != {"version", "messages"}
            or records["version"] != 1):
        raise ValueError("catalogue requires version 1 and messages")
    messages = records["messages"]
    if not isinstance(messages, list) or not messages:
        raise ValueError("catalogue must contain messages")
    keys = set()
    for message in messages:
        if (not isinstance(message, dict)
                or set(message) != {"key", "description", "arguments", "locales"}):
            raise ValueError("message has missing or unknown fields")
        key = message["key"]
        if not isinstance(key, str) or not KEY_PATTERN.fullmatch(key) or key in keys:
            raise ValueError("message keys must be unique dotted lower_snake identifiers")
        if not isinstance(message["description"], str) or not message["description"].strip():
            raise ValueError(f"{key}: translator description is required")
        arguments = message["arguments"]
        if not isinstance(arguments, dict) or any(
                not re.fullmatch(r"[a-z][a-z0-9_]*", name)
                or kind not in ARGUMENT_TYPES
                for name, kind in arguments.items()):
            raise ValueError(f"{key}: invalid argument declaration")
        locales = message["locales"]
        if not isinstance(locales, dict) or set(locales) != set(LOCALES):
            raise ValueError(f"{key}: en and ru source messages are required")
        for locale, pattern in locales.items():
            if not isinstance(pattern, str) or not pattern:
                raise ValueError(f"{key}/{locale}: message must be non-empty text")
            if "'" in pattern:
                raise ValueError(f"{key}/{locale}: apostrophe quoting is not supported")
            if any(char.isspace() and char not in " \t\r\n" for char in pattern):
                raise ValueError(f"{key}/{locale}: unsupported whitespace")
            if any(not xml_character(ord(char)) for char in pattern):
                raise ValueError(f"{key}/{locale}: text contains a character unsupported by XML")
            try:
                nodes = parse_pattern(pattern)
            except ValueError as error:
                raise ValueError(f"{key}/{locale}: {error}") from error
            if pattern_arguments(nodes) != set(arguments):
                raise ValueError(f"{key}/{locale}: argument usage differs from its declaration")
            check_selector_types(nodes, arguments, key, locale)
        keys.add(key)
    resource_names = [message["key"].replace(".", "_") for message in messages]
    if len(set(resource_names)) != len(resource_names):
        raise ValueError("keys collide as Android string resource identifiers")
    return sorted(messages, key=lambda message: message["key"])


def xml_character(codepoint):
    return (
        codepoint in (0x09, 0x0A, 0x0D)
        or 0x20 <= codepoint <= 0xD7FF
        or 0xE000 <= codepoint <= 0xFFFD
        or 0x10000 <= codepoint <= 0x10FFFF
    ) and codepoint & 0xFFFF not in (0xFFFE, 0xFFFF)


def check_selector_types(nodes, arguments, key, locale):
    for node in nodes:
        if node[0] in ("plural", "select"):
            expected = "number" if node[0] == "plural" else "string"
            if arguments.get(node[1]) != expected:
                raise ValueError(f"{key}/{locale}: {node[0]} argument {node[1]} must be {expected}")
            for branch in node[2].values():
                check_selector_types(branch, arguments, key, locale)


def render_pattern(nodes):
    output = []
    for node in nodes:
        if node[0] == "text":
            output.append(node[1])
        elif node[0] == "argument":
            output.append("{" + node[1] + "}")
        else:
            branches = " ".join(
                selector + " {" + render_pattern(branch) + "}"
                for selector, branch in node[2].items())
            output.append("{" + node[1] + ", " + node[0] + ", " + branches + "}")
    return "".join(output)


def accent_text(text):
    mapping = str.maketrans({
        "a": "á", "e": "é", "i": "í", "o": "ó", "u": "ú", "c": "ç",
        "n": "ñ", "y": "ý", "A": "Á", "E": "É", "I": "Í", "O": "Ó",
        "U": "Ú", "C": "Ç", "N": "Ñ",
    })
    return text.translate(mapping)


def pseudo_pattern(nodes, rtl=False):
    def visit(items):
        output = []
        for node in items:
            if node[0] == "text":
                text = node[1]
                if not rtl:
                    text = accent_text(text)
                output.append(text)
            elif node[0] == "argument":
                output.append("{" + node[1] + "}")
            else:
                branches = " ".join(
                    selector + " {" + visit(branch) + "}"
                    for selector, branch in node[2].items())
                output.append("{" + node[1] + ", " + node[0] + ", " + branches + "}")
        return "".join(output)

    body = visit(nodes)
    return "[" + body + ("]" if rtl else " ~~~]")


def locale_patterns(message):
    result = dict(message["locales"])
    result["en-XA"] = pseudo_pattern(parse_pattern(message["locales"]["en"]))
    result["ar-XB"] = pseudo_pattern(parse_pattern(message["locales"]["en"]), True)
    return result


def cpp_string(value):
    return '"' + "".join(
        f"\\U{ord(char):08x}" if ord(char) > 0xFFFF
        else json.dumps(char, ensure_ascii=True)[1:-1]
        for char in value
    ) + '"'


def kotlin_string(value):
    escaped = []
    for char in value:
        if char in ('"', "\\", "$"):
            escaped.append("\\" + char)
        elif char == "\n":
            escaped.append("\\n")
        elif char == "\r":
            escaped.append("\\r")
        elif char == "\t":
            escaped.append("\\t")
        elif ord(char) < 0x20:
            escaped.append(f"\\u{ord(char):04x}")
        else:
            escaped.append(char)
    return '"' + "".join(escaped) + '"'


def swift_string(value):
    escaped = []
    for char in value:
        if char in ('"', "\\"):
            escaped.append("\\" + char)
        elif char == "\n":
            escaped.append("\\n")
        elif char == "\r":
            escaped.append("\\r")
        elif char == "\t":
            escaped.append("\\t")
        elif ord(char) < 0x20:
            escaped.append(f"\\u{{{ord(char):x}}}")
        else:
            escaped.append(char)
    return '"' + "".join(escaped) + '"'


def render(messages):
    locales = (*LOCALES, *PSEUDO_LOCALES)
    header = [
        "#ifndef LUX_DESKTOP_UI_GENERATED_STRINGS_H_",
        "#define LUX_DESKTOP_UI_GENERATED_STRINGS_H_",
        "",
        "#include <array>",
        "#include <string_view>",
        "",
        "namespace lux::desktop_ui::generated {",
        "",
        "struct Message {",
        "  std::string_view key;",
        "  std::string_view english;",
        "  std::string_view russian;",
        "  std::string_view pseudo_accented;",
        "  std::string_view pseudo_mirrored;",
        "};",
        "",
        f"inline constexpr std::array<Message, {len(messages)}> kMessages{{{{",
    ]
    for message in messages:
        patterns = locale_patterns(message)
        entry = [
            "    {.key = " + cpp_string(message["key"]) + ",",
            "     .english = " + cpp_string(patterns["en"]) + ",",
            "     .russian = " + cpp_string(patterns["ru"]) + ",",
            "     .pseudo_accented = " + cpp_string(patterns["en-XA"]) + ",",
            "     .pseudo_mirrored = " + cpp_string(patterns["ar-XB"]) + "},",
        ]
        if sum(len(line) for line in entry) <= 80:
            header.append(" ".join(line.strip() for line in entry))
        else:
            header.extend(entry)
    header.extend(["}};", "", "}", "", "#endif", ""])

    platform_data = {
        message["key"]: {
            "description": message["description"],
            "arguments": message["arguments"],
            "locales": locale_patterns(message),
        }
        for message in messages
    }
    web_json = json.dumps(
        {"localeDirections": LOCALE_DIRECTIONS, "messages": platform_data},
        ensure_ascii=False, indent=2, sort_keys=True) + "\n"
    ts = [
        "export type UiStringKey =",
        *[f'  | "{message["key"]}"' for message in messages],
        "",
        "export const uiStrings = " + json.dumps(
            {key: value["locales"] for key, value in platform_data.items()},
            ensure_ascii=False, indent=2, sort_keys=True) + " as const",
        "",
        "export const uiLocaleDirections = " + json.dumps(
            LOCALE_DIRECTIONS, ensure_ascii=False, indent=2, sort_keys=True) + " as const",
        "",
    ]
    web_module = "\n".join([
        "export const uiStrings = " + json.dumps(
            {key: value["locales"] for key, value in platform_data.items()},
            ensure_ascii=False, indent=2, sort_keys=True) + ";",
        "",
        "export const uiLocaleDirections = " + json.dumps(
            LOCALE_DIRECTIONS, ensure_ascii=False, indent=2, sort_keys=True) + ";",
        "",
    ])
    kotlin = [
        "package org.lux",
        "",
        "internal object UiStringCatalogue {",
        "  val localeDirections: Map<String, String> = mapOf(" +
        ", ".join(f'{kotlin_string(locale)} to {kotlin_string(direction)}'
                  for locale, direction in LOCALE_DIRECTIONS.items()) + ")",
        "  val messages: Map<String, Map<String, String>> = mapOf(",
    ]
    swift = [
        "public enum UiStringCatalogue {",
        "  public static let localeDirections: [String: String] = " +
        "[" + ", ".join(
            f'{swift_string(locale)}: {swift_string(direction)}'
            for locale, direction in LOCALE_DIRECTIONS.items()) + "]",
        "  public static let messages: [String: [String: String]] = [",
    ]
    for index, (key, message) in enumerate(platform_data.items()):
        inner_kotlin = ", ".join(
            f'{kotlin_string(locale)} to {kotlin_string(message["locales"][locale])}'
            for locale in locales)
        inner_swift = ", ".join(
            f'{swift_string(locale)}: {swift_string(message["locales"][locale])}'
            for locale in locales)
        comma = "," if index + 1 < len(platform_data) else ""
        kotlin.append(f'    {kotlin_string(key)} to mapOf({inner_kotlin}){comma}')
        swift.append(f'    {swift_string(key)}: [{inner_swift}]{comma}')
    kotlin.extend(["  )", "}", ""])
    swift.extend(["  ]", "}", ""])

    outputs = {
        "antumbra/desktop_ui/internal_include/lux/desktop_ui/ui_strings/generated/strings.h":
            "\n".join(header),
        "antumbra/generated/UiStringCatalogue.kt": "\n".join(kotlin),
        "antumbra/generated/UiStringCatalogue.swift": "\n".join(swift),
        "antumbra/generated/UiStringCatalogue.ts": "\n".join(ts),
        "antumbra/generated/ui-strings.json": web_json,
        "web/generated/ui_strings.mjs": web_module,
        "antumbra/generated/Localizable.xcstrings":
            json.dumps(render_xcstrings(platform_data, locales), ensure_ascii=False, indent=2) + "\n",
    }
    for locale, directory in (
            ("en", "values"), ("ru", "values-ru"),
            ("en-XA", "values-en-rXA"), ("ar-XB", "values-ar-rXB")):
        outputs[f"antumbra/generated/ui_strings/android/res/{directory}/strings.xml"] = render_android(
            platform_data, locale)
    return outputs


def render_xcstrings(platform_data, locales):
    entries = {}
    for key, message in platform_data.items():
        entries[key] = {
            "comment": message["description"],
            "extractionState": "manual",
            "localizations": {
                locale: {
                    "stringUnit": {
                        "state": "translated",
                        "value": message["locales"][locale],
                    }
                }
                for locale in locales
            },
        }
    return {"sourceLanguage": "en", "strings": entries, "version": "1.0"}


def android_escape(text):
    escaped = (text.replace("\\", "\\\\").replace('"', '\\"').replace("'", "\\'")
               .replace("\n", "\\n").replace("\t", "\\t").replace("\r", "\\u000d"))
    if escaped[:1] in ("@", "?"):
        escaped = "\\" + escaped
    if re.search(r"^ | $|  ", escaped):
        escaped = f'"{escaped}"'
    return escaped


def render_android(platform_data, locale):
    output = ['<?xml version="1.0" encoding="utf-8"?>', "<resources>"]
    for key, message in platform_data.items():
        name = key.replace(".", "_")
        text = html.escape(android_escape(message["locales"][locale]), quote=False)
        output.append(f'  <string name="{name}" formatted="false">{text}</string>')
    output.extend(["</resources>", ""])
    return "\n".join(output)


def source_keys(root):
    paths = sorted((root / "umbra/ui").glob("*.cc"))
    paths += sorted((root / "antumbra/desktop_ui").glob("*.cc"))
    references = set()
    pattern = re.compile(r'"([a-z][a-z0-9_]*\.[a-z][a-z0-9_.]*)"')
    for path in paths:
        text = path.read_text(encoding="utf-8")
        references.update(key for key in pattern.findall(text)
                         if not key.startswith("icon."))
    return references


def check_keys(messages, root):
    catalogue_keys = {message["key"] for message in messages}
    referenced = source_keys(root)
    return key_problems(catalogue_keys, referenced)


def key_problems(catalogue_keys, referenced):
    missing = sorted(referenced - catalogue_keys)
    unused = sorted(catalogue_keys - referenced)
    problems = []
    if missing:
        problems.append("missing catalogue keys: " + ", ".join(missing))
    if unused:
        problems.append("unused catalogue keys: " + ", ".join(unused))
    return problems


def write_outputs(outputs, root, check):
    stale = []
    for relative, content in outputs.items():
        path = root / relative
        if check:
            if not path.is_file() or path.read_text(encoding="utf-8") != content:
                stale.append(relative)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
    if stale:
        raise ValueError("stale generated files: " + ", ".join(stale))


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT)
    args = parser.parse_args(argv)
    try:
        source = json.loads((args.root / "ui/strings.json").read_text(encoding="utf-8"))
        messages = validate(source)
        problems = check_keys(messages, args.root)
        if problems:
            raise ValueError("; ".join(problems))
        write_outputs(render(messages), args.root, args.check)
    except (OSError, json.JSONDecodeError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
