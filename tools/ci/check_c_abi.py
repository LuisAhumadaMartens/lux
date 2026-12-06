import argparse
import json
import pathlib
import re
import subprocess
import sys


ROOT = pathlib.Path(__file__).resolve().parents[2]
HEADER = ROOT / "umbra/c_api/include/umbra/c_api/c_api.h"
BASELINE = ROOT / "tools/ci/c_abi_baseline.json"
IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z_0-9]*\Z")
SYMBOL = re.compile(r"lux_[A-Za-z_0-9]*\Z")
QUALIFIERS = {"const", "volatile", "restrict"}
BUILTINS = {
    "void", "char", "short", "int", "long", "float", "double",
    "signed", "unsigned", "_Bool",
}
INTEGER_TYPES = {
    tuple(sorted(words.split()))
    for sign in ("", "signed", "unsigned")
    for width in ("", "short", "long", "long long")
    for integer in ("", "int")
    if (words := " ".join(part for part in (sign, width, integer) if part))
}
VALID_BUILTINS = INTEGER_TYPES | {
    ("void",), ("char",), ("char", "signed"), ("char", "unsigned"),
    ("float",), ("double",), ("double", "long"), ("_Bool",),
}
KEYWORDS = BUILTINS | QUALIFIERS | {
    "auto", "break", "case", "continue", "default", "do", "else", "enum",
    "extern", "for", "goto", "if", "inline", "register", "return", "sizeof",
    "static", "struct", "switch", "typedef", "union", "while", "_Alignas",
    "_Alignof", "_Atomic", "_Complex", "_Generic", "_Imaginary", "_Noreturn",
    "_Static_assert", "_Thread_local",
}


class CheckError(Exception):
    pass


def version_tuple(version):
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+){0,3}", version):
        raise CheckError(f"invalid CMake project version: {version!r}")
    try:
        return tuple(int(part) for part in version.split("."))
    except ValueError as exc:
        raise CheckError(f"invalid CMake project version: {version!r}") from exc


def read_text(path):
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise CheckError(f"cannot read {path}: {exc}") from exc


def strip_directives(text):
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.DOTALL)
    if "/*" in text or "*/" in text:
        raise CheckError("unterminated or unmatched comment")
    lines = text.splitlines()
    result = []
    stack = []
    for line in lines:
        if line.lstrip().startswith("#"):
            directive = line.strip()
            if "\\" in directive or re.search(r"\blux_[A-Za-z_0-9]*\s*\(", directive):
                raise CheckError(f"unsupported preprocessor directive: {directive}")
            match = re.fullmatch(r"#\s*(\w+)(?:\s+(.*?))?\s*", directive)
            if not match:
                raise CheckError(f"invalid preprocessor directive: {directive}")
            name, arg = match.group(1), match.group(2) or ""
            if name == "ifndef" and not stack and re.fullmatch(r"[A-Z][A-Z_0-9]*_H_?", arg):
                stack.append("guard")
            elif name == "ifdef" and arg == "__cplusplus":
                stack.append("cplusplus")
            elif name == "endif" and stack:
                stack.pop()
            elif name not in {"define", "include"}:
                raise CheckError(f"unsupported preprocessor directive: {directive}")
        else:
            if "cplusplus" in stack:
                if line.strip() not in {'extern "C" {', "}", ""}:
                    raise CheckError("unsupported __cplusplus conditional contents")
            else:
                result.append(line)
    if stack:
        raise CheckError("unclosed preprocessor conditional")
    return "\n".join(result)


def parse_type(tokens, parameter=False):
    original = tokens[:]
    i = 0
    while i < len(tokens) and tokens[i] in QUALIFIERS:
        i += 1
    if i == len(tokens):
        raise CheckError(f"missing type in {' '.join(original)}")
    if tokens[i] in {"struct", "union", "enum"}:
        i += 1
        if i >= len(tokens) or not IDENTIFIER.fullmatch(tokens[i]):
            raise CheckError(f"unsupported type: {' '.join(original)}")
        i += 1
    elif tokens[i] in BUILTINS:
        start = i
        while i < len(tokens) and tokens[i] in BUILTINS:
            i += 1
        if tuple(sorted(tokens[start:i])) not in VALID_BUILTINS:
            raise CheckError(f"unsupported builtin type: {' '.join(original)}")
    elif IDENTIFIER.fullmatch(tokens[i]) and tokens[i] not in KEYWORDS | {"__attribute__"}:
        i += 1
    else:
        raise CheckError(f"unsupported type: {' '.join(original)}")
    while i < len(tokens) and tokens[i] in QUALIFIERS:
        i += 1
    while i < len(tokens) and tokens[i] == "*":
        i += 1
        while i < len(tokens) and tokens[i] in QUALIFIERS:
            i += 1
    type_tokens = tokens[:i]
    if parameter and i + 1 == len(tokens) and IDENTIFIER.fullmatch(tokens[i]):
        i += 1
    if i != len(tokens):
        raise CheckError(f"unsupported type or declarator: {' '.join(original)}")
    return " ".join(type_tokens)


def type_dependency(type_name):
    tokens = type_name.split()
    index = 0
    while index < len(tokens) and tokens[index] in QUALIFIERS:
        index += 1
    if index == len(tokens) or tokens[index] in BUILTINS | {"struct", "union", "enum"}:
        return None
    return tokens[index]


def validate_typedefs(typedefs):
    for name in typedefs:
        seen = set()
        current = name
        while current in typedefs:
            if current in seen:
                raise CheckError(f"cyclic typedef involving {current}")
            seen.add(current)
            current = type_dependency(typedefs[current])


def parse_typedef(statement):
    body = statement[1:]
    if not body:
        raise CheckError("empty typedef")
    if "{" in body:
        opening = body.index("{")
        prefix = body[:opening]
        if not (prefix in (["struct"], ["union"]) or (
            len(prefix) == 2 and prefix[0] in {"struct", "union"}
            and IDENTIFIER.fullmatch(prefix[1])
        )):
            raise CheckError(f"unsupported typedef: {' '.join(statement)}")
        depth = 0
        closing = None
        for i in range(opening, len(body)):
            if body[i] == "{":
                depth += 1
            elif body[i] == "}":
                depth -= 1
                if depth == 0:
                    closing = i
                    break
        if closing is None or closing + 2 != len(body):
            raise CheckError(f"unsupported typedef: {' '.join(statement)}")
        alias = body[-1]
        target = None
    else:
        if len(body) < 2:
            raise CheckError(f"unsupported typedef: {' '.join(statement)}")
        alias = body[-1]
        target = parse_type(body[:-1])
        target_tokens = target.split()
        if "enum" in target_tokens:
            raise CheckError(f"unsupported enum typedef: {' '.join(statement)}")
        if (body[0] in {"struct", "union"} and len(body) == 3):
            target = None
    if not IDENTIFIER.fullmatch(alias) or alias in KEYWORDS:
        raise CheckError(f"unsupported typedef name: {alias}")
    return alias, target


def parse_header(text):
    text = strip_directives(text)
    tokens = re.findall(r'[A-Za-z_][A-Za-z_0-9]*|[0-9]+|"(?:\\.|[^"\\])*"|[^\s]', text)
    statements = []
    current = []
    depth = 0
    for token in tokens:
        if token == "{":
            depth += 1
            current.append(token)
        elif token == "}":
            if depth == 0:
                raise CheckError("unmatched closing brace")
            depth -= 1
            current.append(token)
        elif token == ";" and depth == 0:
            statements.append(current)
            current = []
        else:
            current.append(token)
    if depth or current:
        raise CheckError("incomplete header declaration")
    result = {}
    typedefs = {}
    typedef_names = set()
    for statement in statements:
        if not statement:
            continue
        if statement[0] == "typedef":
            alias, target = parse_typedef(statement)
            if alias in typedef_names:
                raise CheckError(f"duplicate typedef: {alias}")
            typedef_names.add(alias)
            if target is not None:
                typedefs[alias] = target
            continue
        names = [
            i for i, token in enumerate(statement)
            if SYMBOL.fullmatch(token) and i + 1 < len(statement) and statement[i + 1] == "("
        ]
        if not names:
            if any(SYMBOL.fullmatch(token) for token in statement):
                raise CheckError(f"unsupported declaration: {' '.join(statement)}")
            continue
        if len(names) != 1:
            raise CheckError(f"unsupported declaration: {' '.join(statement)}")
        index = names[0]
        name = statement[index]
        if index + 1 >= len(statement) or statement[index + 1] != "(" or statement[-1] != ")":
            raise CheckError(f"unsupported declaration for {name}")
        return_type = parse_type(statement[:index])
        param_tokens = statement[index + 2:-1]
        if not param_tokens:
            raise CheckError(f"unspecified parameter list for {name}")
        params = []
        chunk = []
        for token in param_tokens + [","]:
            if token == ",":
                if not chunk:
                    raise CheckError(f"empty parameter for {name}")
                params.append(parse_type(chunk, parameter=True))
                chunk = []
            else:
                chunk.append(token)
        if "void" in params and params != ["void"]:
            raise CheckError(f"invalid void parameter for {name}")
        if name in result:
            raise CheckError(f"duplicate declaration for {name}")
        result[name] = f"{return_type} ({', '.join(params)})"
    if not result:
        raise CheckError("header contains no lux_ function declarations")
    validate_typedefs(typedefs)
    return dict(sorted(result.items())), dict(sorted(typedefs.items()))


def declarations(text):
    return parse_header(text)[0]


def signature_typedefs(signature, typedefs):
    match = re.fullmatch(r"(.+) \((.*)\)", signature)
    types = [match.group(1), *match.group(2).split(", ")]
    dependencies = {}
    for type_name in types:
        name = type_dependency(type_name)
        while name in typedefs and name not in dependencies:
            dependencies[name] = typedefs[name]
            name = type_dependency(typedefs[name])
    return dict(sorted(dependencies.items()))


def exported_symbols(library):
    if not library.is_file():
        raise CheckError(f"library is not a file: {library}")
    if sys.platform == "darwin":
        args = ["nm", "-gU", str(library)]
        prefix = "_"
    elif sys.platform.startswith("linux"):
        args = ["nm", "-g", "--defined-only", str(library)]
        prefix = ""
    else:
        raise CheckError(f"unsupported platform: {sys.platform}")
    try:
        process = subprocess.run(args, text=True, capture_output=True, check=True)
    except (OSError, UnicodeError, subprocess.SubprocessError) as exc:
        raise CheckError(f"nm failed: {exc}") from exc
    symbols = set()
    for line in process.stdout.splitlines():
        match = re.fullmatch(r"\s*(?:[0-9a-fA-F]+\s+)?([A-Za-z?])\s+(\S+)\s*", line)
        if not match:
            if re.search(r"(?:^|\s)_?lux_[A-Za-z_0-9]*(?:\s|$)", line):
                raise CheckError(f"unrecognized nm output: {line}")
            continue
        kind, name = match.groups()
        if kind == "U":
            continue
        if name.startswith(prefix + "lux_"):
            name = name[len(prefix):]
            if not SYMBOL.fullmatch(name):
                raise CheckError(f"unsupported exported symbol: {name}")
            symbols.add(name)
    if not symbols:
        raise CheckError("nm found no defined global lux_ exports")
    return symbols


def load_baseline(path):
    def unique_keys(pairs):
        result = {}
        for key, value in pairs:
            if key in result:
                raise CheckError(f"duplicate baseline key: {key}")
            result[key] = value
        return result

    try:
        data = json.loads(read_text(path), object_pairs_hook=unique_keys)
    except json.JSONDecodeError as exc:
        raise CheckError(f"invalid baseline JSON: {exc}") from exc
    if not isinstance(data, dict) or set(data) != {"version", "symbols", "typedefs"}:
        raise CheckError("invalid baseline structure")
    if not isinstance(data["version"], str):
        raise CheckError("invalid baseline version")
    version_tuple(data["version"])
    symbols = data["symbols"]
    if not isinstance(symbols, dict) or not symbols or any(
        not isinstance(k, str) or not SYMBOL.fullmatch(k)
        or not isinstance(v, str) or not v.strip()
        for k, v in symbols.items()
    ):
        raise CheckError("invalid baseline symbols")
    for name, signature in symbols.items():
        match = re.fullmatch(r"(.+) \((.*)\)", signature)
        if not match:
            raise CheckError(f"invalid baseline signature: {name}")
        try:
            parsed = declarations(f"{match.group(1)} {name}({match.group(2)});")
        except CheckError as exc:
            raise CheckError(f"invalid baseline signature: {name}") from exc
        if parsed != {name: signature}:
            raise CheckError(f"invalid baseline signature: {name}")
    typedefs = data["typedefs"]
    if not isinstance(typedefs, dict):
        raise CheckError("invalid baseline typedefs")
    for name, target in typedefs.items():
        if (not isinstance(name, str) or not IDENTIFIER.fullmatch(name)
                or name in KEYWORDS or not isinstance(target, str)):
            raise CheckError("invalid baseline typedef")
        try:
            if parse_type(target.split()) != target or "enum" in target.split():
                raise CheckError("invalid baseline typedef")
        except CheckError as exc:
            raise CheckError(f"invalid baseline typedef: {name}") from exc
    validate_typedefs(typedefs)
    return symbols, typedefs


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Check the C ABI. Regenerate: python3 tools/ci/check_c_abi.py "
        "--library build/debug/umbra/c_api/libumbra_c_api.a --version <PROJECT_VERSION> --update. "
        "Only plain function declarations are supported; unsupported syntax is rejected.",
        epilog="Signatures track scalar typedef targets and alias chains in this header; "
        "external typedefs are opaque. Struct aliases retain their names; struct layouts, "
        "macro values, and calling conventions are not checked. "
        "nm verifies symbol names, not binary function signatures. Windows is unsupported."
    )
    parser.add_argument("--library", type=pathlib.Path, required=True)
    parser.add_argument("--version", required=True, help="CMake PROJECT_VERSION")
    parser.add_argument("--update", action="store_true")
    parser.add_argument("--header", type=pathlib.Path, default=HEADER)
    parser.add_argument("--baseline", type=pathlib.Path, default=BASELINE)
    args = parser.parse_args(argv)
    try:
        version = version_tuple(args.version)
        current, current_typedefs = parse_header(read_text(args.header))
        exports = exported_symbols(args.library)
        missing = sorted(current.keys() - exports)
        undeclared = sorted(exports - current.keys())
        if missing or undeclared:
            for name in missing:
                print(f"header declaration missing from binary: {name}", file=sys.stderr)
            for name in undeclared:
                print(f"binary export missing from header: {name}", file=sys.stderr)
            return 1
        if args.update:
            data = {"version": args.version, "symbols": current, "typedefs": current_typedefs}
            try:
                args.baseline.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
            except OSError as exc:
                raise CheckError(f"cannot write baseline: {exc}") from exc
            print(f"updated {args.baseline} with {len(current)} symbols")
            return 0
        old, old_typedefs = load_baseline(args.baseline)
        added = sorted(current.keys() - old.keys())
        removed = sorted(old.keys() - current.keys())
        changed = sorted(
            name for name in current.keys() & old.keys()
            if current[name] != old[name]
            or signature_typedefs(current[name], current_typedefs)
            != signature_typedefs(old[name], old_typedefs)
        )
        for name in added:
            print(f"added: {name}: {current[name]}")
        for name in removed:
            print(f"removed: {name}: {old[name]}")
        for name in changed:
            print(f"changed: {name}: {old[name]} -> {current[name]}")
            before = signature_typedefs(old[name], old_typedefs)
            after = signature_typedefs(current[name], current_typedefs)
            for alias in sorted(before.keys() | after.keys()):
                if before.get(alias) != after.get(alias):
                    print(f"  typedef {alias}: {before.get(alias, '<absent>')} -> "
                          f"{after.get(alias, '<absent>')}")
        print(f"C ABI: {len(added)} added, {len(removed)} removed, {len(changed)} changed"
              + (" (enforced)" if version[0] >= 1 else " (informational before 1.0)"))
        return int(version[0] >= 1 and bool(removed or changed))
    except CheckError as exc:
        print(f"C ABI check error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
