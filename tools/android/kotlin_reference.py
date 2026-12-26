import argparse
from pathlib import Path
import re
import shutil
import sys
import textwrap
import tomllib

ROOT = Path(__file__).resolve().parents[2]
SIDECAR = "docs/api/kotlin/sdk.md"
ERRORS = "errors/catalogue.toml"
SETTINGS = "settings/schema"
ABI = "tools/settings/abi/schema.toml"
C_REFERENCE = "docs/api/cpp/lux/c_api.md"
MAIN_SOURCES = "antumbra/android/core/src/main/kotlin"
GENERATED_SOURCES = ("antumbra/generated/Abi.kt", "antumbra/generated/ErrorCode.kt",
                     "antumbra/generated/Settings.kt")
ROOT_PACKAGE = "cat.lux"
SETTINGS_PACKAGE = "settings"

TOKEN = re.compile(r'''
    (?P<raw>"""(?:.|\n)*?"""(?!"))
  | (?P<string>"(?:\\.|\$\{(?:[^{}"]|"(?:\\.|[^"\\])*"|\{[^{}]*\})*\}|\$(?!\{)|[^"\\\n$])*")
  | (?P<char>'(?:\\u[0-9a-fA-F]{4}|\\.|[^'\\\n])')
  | (?P<comment>//[^\n]*|/\*(?:.|\n)*?\*/)
  | (?P<name>`[^`\n]+`|[A-Za-z_][A-Za-z0-9_]*)
  | (?P<number>[0-9][0-9A-Za-z_.]*)
  | (?P<arrow>->|::|\?:|\?\.|<=|>=|==|!=)
  | (?P<newline>\n)
  | (?P<space>[ \t\r]+)
  | (?P<punct>.)
''', re.VERBOSE)

MODIFIERS = frozenset((
    "public", "private", "internal", "protected", "open", "abstract", "final", "sealed", "data",
    "enum", "annotation", "companion", "override", "lateinit", "const", "inline", "noinline",
    "crossinline", "suspend", "operator", "infix", "external", "tailrec", "value", "inner", "vararg",
    "actual", "expect",
))
HIDDEN = frozenset(("private", "internal", "protected"))
KEYWORDS = frozenset(("class", "interface", "object", "fun", "val", "var", "typealias"))
OPENING = {"(": ")", "[": "]", "{": "}"}
CLOSING = frozenset(OPENING.values())


class Token:
    __slots__ = ("kind", "text", "offset", "line_start")

    def __init__(self, kind, text, offset, line_start):
        self.kind = kind
        self.text = text
        self.offset = offset
        self.line_start = line_start


class Declaration:
    def __init__(self, key, offset, kind, path=None):
        self.key = key
        self.offset = offset
        self.kind = kind
        self.path = path

    def __repr__(self):
        return f"Declaration({self.key!r}, {self.kind!r})"


def tokenize(text):
    tokens = []
    line_start = True
    position = 0
    while position < len(text):
        match = TOKEN.match(text, position)
        kind = match.lastgroup
        if kind == "newline":
            line_start = True
        elif kind not in ("space", "comment"):
            tokens.append(Token(kind, match.group(), position, line_start))
            line_start = False
        position = match.end()
    return tokens


def matching(tokens, index):
    depth = 0
    for position in range(index, len(tokens)):
        text = tokens[position].text
        if text in OPENING:
            depth += 1
        elif text in CLOSING:
            depth -= 1
            if depth == 0:
                return position
    raise ValueError(f"unbalanced {tokens[index].text!r} at offset {tokens[index].offset}")


def closing_angle(tokens, index):
    depth = 0
    for position in range(index, len(tokens)):
        text = tokens[position].text
        if text == "<":
            depth += 1
        elif text == ">":
            depth -= 1
            if depth == 0:
                return position
    raise ValueError(f"unbalanced '<' at offset {tokens[index].offset}")


def annotation_end(tokens, index):
    position = index + 1
    while position < len(tokens) and tokens[position].kind == "name":
        position += 1
        if position < len(tokens) and tokens[position].text in (":", "."):
            position += 1
            continue
        break
    if position < len(tokens) and tokens[position].text == "(":
        position = matching(tokens, position) + 1
    return position


def prefix(tokens, index, end):
    modifiers = set()
    position = index
    while position < end:
        token = tokens[position]
        if token.text == "@":
            position = annotation_end(tokens, position)
        elif token.text in MODIFIERS:
            modifiers.add(token.text)
            position += 1
        else:
            break
    return modifiers, position


def declared_name(tokens, index, end):
    position = index
    if position < end and tokens[position].text == "<":
        position = closing_angle(tokens, position) + 1
    name = None
    while position < end:
        token = tokens[position]
        if token.kind == "name":
            name = token.text.strip("`")
            position += 1
        elif token.text == "<":
            position = closing_angle(tokens, position) + 1
        elif token.text in (".", "?"):
            position += 1
        elif token.text == "(" and name is None:
            position = matching(tokens, position) + 1
        else:
            break
    return name, position


def split_list(tokens, start, end):
    items = []
    first = start
    depth = 0
    for position in range(start, end):
        text = tokens[position].text
        if text in OPENING or text == "<":
            depth += 1
        elif text in CLOSING or text == ">":
            depth -= 1
        elif text == "," and depth == 0:
            items.append((first, position))
            first = position + 1
    items.append((first, end))
    return [(a, b) for a, b in items if a < b]


def constructor_properties(tokens, start, end, owner, found):
    for first, last in split_list(tokens, start, end):
        modifiers, position = prefix(tokens, first, last)
        if position < last and tokens[position].text in ("val", "var") and not modifiers & HIDDEN:
            name = tokens[position + 1].text.strip("`")
            found.append(Declaration(f"{owner}.{name}", tokens[first].offset, "property"))


def enum_entries(tokens, start, end, owner, found):
    position = start
    while position < end and tokens[position].text != ";":
        first = position
        while tokens[position].text == "@":
            position = annotation_end(tokens, position)
        found.append(Declaration(f"{owner}.{tokens[position].text.strip('`')}",
                                 tokens[first].offset, "entry"))
        position += 1
        while position < end and tokens[position].text not in (",", ";"):
            position = matching(tokens, position) + 1 if tokens[position].text in OPENING else position + 1
        if position < end and tokens[position].text == ",":
            position += 1
    return position


def header(tokens, position, end, keyword, owner, found):
    supertypes = False
    while position < end and tokens[position].text != "{":
        token = tokens[position]
        if token.text == ":":
            supertypes = True
            position += 1
        elif token.text == "<":
            position = closing_angle(tokens, position) + 1
        elif token.text == "(":
            close = matching(tokens, position)
            if keyword == "class" and not supertypes:
                constructor_properties(tokens, position + 1, close, owner, found)
            position = close + 1
        elif token.text == "@" or (token.line_start and (token.text in MODIFIERS
                                                         or token.text in KEYWORDS)):
            _, after = prefix(tokens, position, end)
            if after < end and tokens[after].text == "constructor":
                position = after + 1
            elif token.line_start:
                break
            else:
                position = max(after, position + 1)
        else:
            position += 1
    return position


def scan(tokens, start, end, scope, found):
    position = start
    pending = None
    while position < end:
        token = tokens[position]
        begins = token.line_start or position == start or tokens[position - 1].text in (";", "}")
        if pending is None and begins and (token.text == "@" or token.text in MODIFIERS
                                           or token.text in KEYWORDS):
            pending = position
        if pending is None:
            position = matching(tokens, position) + 1 if token.text in OPENING else position + 1
            continue
        if token.text == "@":
            position = annotation_end(tokens, position)
            continue
        if token.text in MODIFIERS and position + 1 < end and (
                tokens[position + 1].kind == "name" or tokens[position + 1].text == "@"):
            position += 1
            continue
        if token.text == "fun" and position + 1 < end and tokens[position + 1].text == "interface":
            position += 1
            continue
        if token.text not in KEYWORDS:
            pending = None
            continue
        modifiers, _ = prefix(tokens, pending, position)
        offset = tokens[pending].offset
        pending = None
        hidden = bool(modifiers & HIDDEN)
        keyword = token.text
        if keyword in ("val", "var", "fun", "typealias"):
            name, position = declared_name(tokens, position + 1, end)
            if not hidden:
                kind = "function" if keyword == "fun" else "property"
                found.append(Declaration(scope + name, offset, kind))
            if keyword == "fun" and position < end and tokens[position].text == "(":
                position = matching(tokens, position) + 1
            continue
        position += 1
        name = "Companion"
        if position < end and tokens[position].kind == "name":
            name = tokens[position].text.strip("`")
            position += 1
        owner = scope + name
        if not hidden:
            found.append(Declaration(owner, offset, "type"))
        members = [] if hidden else found
        position = header(tokens, position, end, keyword, owner, members)
        if position < end and tokens[position].text == "{":
            close = matching(tokens, position)
            inner = position + 1
            if "enum" in modifiers:
                inner = enum_entries(tokens, inner, close, owner, members)
                inner += 1
            scan(tokens, min(inner, close), close, owner + ".", members)
            position = close + 1
    return found


def declarations(text):
    tokens = tokenize(text)
    package = ""
    for position, token in enumerate(tokens):
        if token.text == "package":
            parts = []
            index = position + 1
            while index < len(tokens) and tokens[index].kind == "name":
                parts.append(tokens[index].text)
                if index + 1 >= len(tokens) or tokens[index + 1].text != ".":
                    break
                index += 2
            package = ".".join(parts)
            break
    if package != ROOT_PACKAGE and not package.startswith(ROOT_PACKAGE + "."):
        raise ValueError(f"unexpected package {package!r}")
    relative = package[len(ROOT_PACKAGE) + 1:]
    return scan(tokens, 0, len(tokens), relative + "." if relative else "", [])


def source_paths(root):
    paths = sorted((root / MAIN_SOURCES).rglob("*.kt"))
    paths += [root / name for name in GENERATED_SOURCES]
    return paths


def read_sidecar(text):
    entries = {}
    errors = []
    key = None
    lines = []

    def finish():
        if key is None:
            return
        body = "\n".join(lines).strip()
        if key in entries:
            errors.append(f"{key}: documented more than once")
        if not body:
            errors.append(f"{key}: has no description")
        if "/*" in body or "*/" in body:
            errors.append(f"{key}: must not contain a comment delimiter")
        if re.search(r"\[[^\]]*\](?!\()", re.sub(r"`[^`]*`", "", body)):
            errors.append(f"{key}: brackets outside code and links become symbol references")
        if re.search(r"(?m)^@", body):
            errors.append(f"{key}: a line must not start with '@'")
        entries[key] = body

    for line in text.splitlines():
        heading = re.fullmatch(r"## `([A-Za-z0-9_.]+)`", line)
        if heading:
            finish()
            key, lines = heading.group(1), []
        elif line.startswith("## "):
            errors.append(f"{line}: a heading names one declaration in code formatting")
            finish()
            key, lines = None, []
        else:
            lines.append(line)
    finish()
    return entries, errors


def escape_brackets(text):
    return re.sub(r"(`[^`]*`)|([\[\]])",
                  lambda match: match.group(1) or "\\" + match.group(2), text)


def escape(text):
    return escape_brackets(text).replace("/*", "/&#42;").replace("*/", "&#42;/")


def setting_descriptions(root):
    described = {}
    for path in sorted((root / SETTINGS).glob("*.toml")):
        with path.open("rb") as stream:
            for setting in tomllib.load(stream).get("settings", []):
                described[setting["key"]] = setting["description"]
    return described


def error_descriptions(root):
    with (root / ERRORS).open("rb") as stream:
        return {row["name"]: row for row in tomllib.load(stream)["error"]}


def constant_descriptions(root):
    described = {}
    for block in re.split(r"\n(?=\\)", (root / C_REFERENCE).read_text()):
        match = re.match(r"\\def (\w+)[ \t]*\n(.*)", block, re.DOTALL)
        if match:
            described[match.group(1)] = match.group(2).strip()
    return described


def abi_descriptions(root):
    with (root / ABI).open("rb") as stream:
        schema = tomllib.load(stream)
    constants = constant_descriptions(root)
    fields = {field["kotlin_name"]: field["summary"] for field in schema["event_struct"]["fields"]}
    described = {
        "LuxEvent": "A media event from the queue of a player.",
    }
    described.update({f"LuxEvent.{name}": summary for name, summary in fields.items()})
    for enum in schema["enums"]:
        name = enum["name"]
        described[name] = f"Values of the `{enum['c_prefix']}*` constants of the C ABI."
        described[f"{name}.value"] = "Number of the value in the C ABI."
        for value in enum["values"]:
            text = constants.get(enum["c_prefix"] + value["c_name"])
            if text:
                described[f"{name}.{value['name']}"] = text
    for event in schema["events"]:
        owner = f"Lux{event['name']}Event"
        described[owner] = event["summary"]
        described[f"LuxEventType.{event['name']}"] = event["summary"]
        described.update({f"{owner}.{name}": summary for name, summary in fields.items()})
    return {key: escape_brackets(value) for key, value in described.items()}


def generated_descriptions(root, found, texts):
    settings = setting_descriptions(root)
    errors = error_descriptions(root)
    constants = {}
    enumerations = {}
    for text in texts.values():
        for name, key in re.findall(
                r'val ([A-Z0-9_]+): LuxSettingKey<[^\n]*?> = \w+Setting\("([a-z0-9_.]+)"', text):
            constants[name] = key
        for key, enumeration in re.findall(
                r'enumSetting\("([a-z0-9_.]+)", ([A-Za-z0-9_]+)\.entries\)', text):
            enumerations.setdefault(enumeration, []).append(key)
    abi = abi_descriptions(root)
    described = {}
    for declaration in found:
        parts = declaration.key.split(".")
        if declaration.path is not None and declaration.path.name == "Abi.kt":
            if declaration.key in abi:
                described[declaration.key] = abi[declaration.key]
        elif parts[0] == "ErrorCode":
            if len(parts) == 1:
                described[declaration.key] = "Lux error codes. `code` is the number in `LUX-` messages."
            elif parts[1] == "code":
                described[declaration.key] = "Number of the error, as in `LUX-1001`."
            elif parts[1] in errors:
                row = errors[parts[1]]
                described[declaration.key] = escape(f"LUX-{row['code']}: {row['description']}.")
        elif parts[0] == SETTINGS_PACKAGE:
            described.update(setting_entry(declaration, parts[1:], settings, constants, enumerations))
    return described


def setting_entry(declaration, parts, settings, constants, enumerations):
    if parts == ["LuxSettings", "all"]:
        return {declaration.key: "Every typed key in `LuxSettings`."}
    if parts == ["LuxSettings"]:
        return {declaration.key: "Typed keys of the settings that apply to Android and Google TV."}
    if parts[0] == "LuxSettings":
        key = constants.get(parts[1])
        if key in settings:
            return {declaration.key: f"`{key}`. {escape(settings[key])}"}
        return {}
    keys = enumerations.get(parts[0])
    if not keys:
        return {}
    named = ", ".join(f"`{key}`" for key in keys)
    if len(parts) == 1:
        return {declaration.key: f"Values of {named}."}
    if parts[1] == "value":
        return {declaration.key: "Text of the value in the settings schema."}
    return {declaration.key: f"A value of {named}."}


def analyse(root):
    errors = []
    texts = {}
    found = []
    for path in source_paths(root):
        texts[path] = path.read_text()
        for declaration in declarations(texts[path]):
            declaration.path = path
            found.append(declaration)
    entries, sidecar_errors = read_sidecar((root / SIDECAR).read_text())
    errors += sidecar_errors
    keys = {declaration.key for declaration in found}
    if not keys:
        errors.append("no public Kotlin declarations were found")
    automatic = generated_descriptions(root, found, texts)
    for key in sorted(entries):
        if key not in keys:
            errors.append(f"{key}: documents no public declaration")
        elif key in automatic:
            errors.append(f"{key}: is already described by its ABI, settings or error source")
    described = automatic | entries
    for key in sorted(keys - set(described)):
        errors.append(f"{key}: has no entry in {SIDECAR}")
    return texts, found, described, errors


def kdoc(description):
    lines = []
    for paragraph in description.split("\n\n"):
        if lines:
            lines.append("")
        lines += textwrap.wrap(" ".join(paragraph.split()), 100, break_long_words=False,
                               break_on_hyphens=False)
    body = "".join(f" * {line}".rstrip() + "\n" for line in lines)
    return f"/**\n{body} */\n"


def inject(text, found, described):
    pieces = []
    end = 0
    for declaration in sorted(found, key=lambda item: item.offset):
        pieces.append(text[end:declaration.offset])
        pieces.append(kdoc(described[declaration.key]))
        end = declaration.offset
    pieces.append(text[end:])
    return "".join(pieces)


def write(root, output, texts, found, described):
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    for path, text in texts.items():
        destination = output / path.relative_to(root)
        destination.parent.mkdir(parents=True, exist_ok=True)
        local = [declaration for declaration in found if declaration.path == path]
        destination.write_text(inject(text, local, described))


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Check the Kotlin API descriptions and add them to a copy of the sources.")
    parser.add_argument("--root", type=Path, default=ROOT)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--output", type=Path, help="directory for the documented copy of the sources")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    texts, found, described, errors = analyse(root)
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        return 1
    if args.output:
        output = args.output.resolve()
        if root.is_relative_to(output) or (output.exists() and not output.is_relative_to(
                root / "antumbra/android/core/build")):
            print(f"{output}: refusing to replace this directory", file=sys.stderr)
            return 1
        write(root, output, texts, found, described)
    return 0


if __name__ == "__main__":
    sys.exit(main())
