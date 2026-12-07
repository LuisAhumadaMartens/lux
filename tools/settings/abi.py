import pathlib
import re
import tomllib


class AbiError(ValueError):
    pass


ROOT = pathlib.Path(__file__).resolve().parents[2]
SCHEMA = "tools/settings/abi/schema.toml"
OUTPUTS = {
    "c": "umbra/c_api/include/umbra/c_api/abi.h",
    "typescript": "antumbra/generated/Abi.ts",
    "kotlin": "antumbra/generated/Abi.kt",
    "swift": "antumbra/generated/Abi.swift",
}
IDENTIFIER = re.compile(r"[A-Z][A-Za-z0-9]*")
MACRO = re.compile(r"[A-Z][A-Z0-9_]*")
SCALAR_TYPES = {
    "uint32_t": ("number", "UInt", "UInt32"),
    "uint64_t": ("bigint", "ULong", "UInt64"),
    "double": ("number", "Double", "Double"),
}


def _require(condition, message):
    if not condition:
        raise AbiError(message)


def load(path):
    try:
        with pathlib.Path(path).open("rb") as stream:
            source = tomllib.load(stream)
    except tomllib.TOMLDecodeError as error:
        raise AbiError(f"invalid ABI schema: {error}") from error
    _require(set(source) == {"version", "enums", "event_struct", "events"},
             "ABI schema has missing or unknown top-level fields")
    _require(type(source["version"]) is int and source["version"] == 1,
             "ABI schema version must be 1")
    enums = source["enums"]
    _require(isinstance(enums, list) and bool(enums),
             "ABI schema must define enums")
    enum_names, c_names = set(), set()
    event_enum = None
    for enum in enums:
        _require(isinstance(enum, dict)
                 and set(enum) == {"name", "c_prefix", "c_type", "swift_type",
                                   "values"},
                 "enum has missing or unknown fields")
        name, prefix = enum["name"], enum["c_prefix"]
        _require(isinstance(name, str) and IDENTIFIER.fullmatch(name)
                 and name not in enum_names, "enum names must be unique identifiers")
        _require(isinstance(prefix, str) and MACRO.fullmatch(prefix)
                 and prefix.endswith("_"),
                 "enum C prefix must be a macro prefix")
        _require(isinstance(enum["c_type"], str)
                 and enum["c_type"] in ("", "lux_status"),
                 "unsupported enum C type")
        _require(isinstance(enum["swift_type"], str)
                 and enum["swift_type"] in ("UInt32", "Int32"),
                 "unsupported Swift enum type")
        values = enum["values"]
        _require(isinstance(values, list) and bool(values),
                 f"{name} must have values")
        value_names, values_seen = set(), set()
        for value in values:
            _require(isinstance(value, dict)
                     and set(value) == {"name", "c_name", "value"},
                     f"{name} value has missing or unknown fields")
            value_name, c_name, number = (value["name"], value["c_name"],
                                          value["value"])
            _require(isinstance(value_name, str)
                     and IDENTIFIER.fullmatch(value_name)
                     and value_name not in value_names,
                     f"{name} value names must be unique identifiers")
            macro_name = prefix + c_name if isinstance(c_name, str) else ""
            _require(isinstance(c_name, str) and MACRO.fullmatch(c_name)
                     and macro_name not in c_names,
                     "C enum names must be unique macros")
            _require(type(number) is int and 0 <= number <= 2**31 - 1
                     and number not in values_seen,
                     f"{name} values must be unique nonnegative integers")
            value_names.add(value_name)
            values_seen.add(number)
            c_names.add(macro_name)
        if name == "LuxEventType":
            event_enum = enum
        enum_names.add(name)
    _require(event_enum is not None, "ABI schema must define LuxEventType")
    struct = source["event_struct"]
    _require(isinstance(struct, dict) and set(struct) == {"name", "fields"}
             and struct["name"] == "lux_event",
             "event_struct must define lux_event")
    fields = struct["fields"]
    expected_fields = ["struct_size", "type", "sequence", "current_time",
                       "duration", "error_code"]
    _require(isinstance(fields, list)
             and all(isinstance(field, dict) for field in fields),
             "lux_event fields must be tables")
    _require(all("name" in field for field in fields),
             "lux_event field is missing name")
    _require([field["name"] for field in fields] == expected_fields,
             "lux_event fields must preserve the public ABI layout")
    field_names = set()
    for field in fields:
        _require(isinstance(field, dict)
                 and set(field) == {"name", "c_type", "ts_name", "ts_type",
                                    "kotlin_name", "kotlin_type",
                                    "swift_name", "swift_type"},
                 "event field has missing or unknown fields")
        name = field["name"]
        _require(isinstance(field["c_type"], str)
                 and field["c_type"] in SCALAR_TYPES
                 and name not in field_names,
                 f"unsupported or duplicate event field: {name}")
        ts_type, kotlin_type, swift_type = SCALAR_TYPES[field["c_type"]]
        _require((field["ts_type"], field["kotlin_type"], field["swift_type"])
                 == (ts_type, kotlin_type, swift_type),
                 f"language types do not match {field['c_type']}")
        for key in ("ts_name", "kotlin_name", "swift_name"):
            _require(isinstance(field[key], str)
                     and re.fullmatch(r"[a-z][A-Za-z0-9]*", field[key]),
                     f"invalid event field name: {field[key]!r}")
        field_names.add(name)
    _require([field["c_type"] for field in fields]
             == ["uint32_t", "uint32_t", "uint64_t", "double", "double",
                 "uint32_t"], "lux_event field types must preserve the ABI layout")
    events = source["events"]
    _require(isinstance(events, list) and bool(events),
             "ABI schema must define event payloads")
    event_values = {value["name"]: value
                    for value in event_enum["values"]}
    event_names = set()
    for event in events:
        _require(isinstance(event, dict)
                 and set(event) == {"name", "payload_fields"},
                 "event payload has missing or unknown fields")
        name, payload = event["name"], event["payload_fields"]
        _require(name in event_values and name not in event_names,
                 f"event payload references an unknown or duplicate event: {name}")
        _require(isinstance(payload, list)
                 and payload in (["sequence", "current_time", "duration"],
                                 ["sequence", "current_time", "duration",
                                  "error_code"]),
                 f"invalid event payload fields for {name}")
        _require((name in ("Error", "Warning"))
                 == ("error_code" in payload),
                 f"error_code payload does not match the {name} event")
        event_names.add(name)
    _require(event_names == set(event_values),
             "every LuxEventType must have exactly one payload")
    return source


def _render_c(source):
    lines = [
        "#ifndef UMBRA_C_API_ABI_H_",
        "#define UMBRA_C_API_ABI_H_",
        "",
        "#include <stdint.h>",
        "",
        "typedef int32_t lux_status;",
        "",
    ]
    for enum in source["enums"]:
        for value in enum["values"]:
            number = value["value"]
            constant = (f"(({enum['c_type']}){number})"
                        if enum["c_type"] else str(number))
            lines.append(f"#define {enum['c_prefix']}{value['c_name']} {constant}")
        lines.append("")
    lines.append("typedef struct lux_event {")
    lines.extend(f"  {field['c_type']} {field['name']};"
                 for field in source["event_struct"]["fields"])
    lines.extend(["} lux_event;", "", "#endif", ""])
    return "\n".join(lines)


def _render_typescript(source):
    lines = []
    for enum in source["enums"]:
        lines.extend([f"export enum {enum['name']} {{"])
        lines.extend(f"  {value['name']} = {value['value']},"
                     for value in enum["values"])
        lines.extend(["}", ""])
    fields = {field["name"]: field
              for field in source["event_struct"]["fields"]}
    for event in source["events"]:
        lines.append(f"export interface Lux{event['name']}Event {{")
        lines.append(f"  readonly type: LuxEventType.{event['name']};")
        for name in event["payload_fields"]:
            field = fields[name]
            lines.append(
                f"  readonly {field['ts_name']}: {field['ts_type']};")
        lines.extend(["}", ""])
    lines.append("export type LuxEvent =")
    lines.extend(f"  | Lux{event['name']}Event"
                 for event in source["events"])
    lines.append(";")
    lines.append("")
    return "\n".join(lines)


def _render_kotlin(source):
    lines = ["package cat.lux", ""]
    for enum in source["enums"]:
        value_type = "UInt" if enum["swift_type"] == "UInt32" else "Int"
        suffix = "u" if value_type == "UInt" else ""
        lines.append(
            f"enum class {enum['name']}(val value: {value_type}) {{")
        lines.extend(f"  {value['name']}({value['value']}{suffix}),"
                     for value in enum["values"])
        lines.extend(["}", ""])
    fields = {field["name"]: field
              for field in source["event_struct"]["fields"]}
    common = ["  val type: LuxEventType"]
    common.extend(
        f"  val {fields[name]['kotlin_name']}: {fields[name]['kotlin_type']}"
        for name in ("sequence", "current_time", "duration"))
    lines.extend(["sealed interface LuxEvent {", *common,
                  f"  val {fields['error_code']['kotlin_name']}: "
                  f"{fields['error_code']['kotlin_type']}?",
                  "    get() = null", "}", ""])
    for event in source["events"]:
        args = [f"override val {fields[name]['kotlin_name']}: "
                f"{fields[name]['kotlin_type']}"
                for name in event["payload_fields"]]
        lines.append(f"data class Lux{event['name']}Event(")
        lines.extend(f"  {argument}{',' if index + 1 < len(args) else ''}"
                     for index, argument in enumerate(args))
        lines.append(") : LuxEvent {")
        lines.append(
            f"  override val type = LuxEventType.{event['name']}")
        lines.extend(["}", ""])
    return "\n".join(lines)


def _render_swift(source):
    lines = []
    for enum in source["enums"]:
        lines.extend([
            f"public enum {enum['name']}: {enum['swift_type']} {{",
        ])
        lines.extend(
            f"  case {value['name'][0].lower() + value['name'][1:]} = "
            f"{value['value']}"
            for value in enum["values"])
        lines.extend(["}", ""])
    fields = {field["name"]: field
              for field in source["event_struct"]["fields"]}
    lines.append("public enum LuxEvent {")
    for event in source["events"]:
        args = [f"{fields[name]['swift_name']}: "
                f"{fields[name]['swift_type']}"
                for name in event["payload_fields"]]
        case_name = event["name"][0].lower() + event["name"][1:]
        lines.append(f"  case {case_name}(")
        lines.extend(f"    {argument}{',' if index + 1 < len(args) else ''}"
                     for index, argument in enumerate(args))
        lines.append("  )")
    lines.extend(["}", ""])
    return "\n".join(lines)


def render(source):
    return {
        OUTPUTS["c"]: _render_c(source),
        OUTPUTS["typescript"]: _render_typescript(source),
        OUTPUTS["kotlin"]: _render_kotlin(source),
        OUTPUTS["swift"]: _render_swift(source),
    }


def render_from_path(path=None):
    return render(load(path or ROOT / SCHEMA))
