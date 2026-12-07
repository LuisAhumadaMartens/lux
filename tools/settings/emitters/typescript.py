import json

from emitters.base import EmitError, Emitter

TYPE_NAMES = {
    "boolean": "boolean",
    "integer": "number",
    "double": "number",
    "duration": "number",
    "byte_size": "number",
    "string": "string",
    "string_list": "readonly string[]",
}


SAFE_INTEGER = 9007199254740991
SLIDER_MAX_SPAN = 10000
NUMERIC_TYPES = ("integer", "duration", "byte_size", "double")


def literal(text):
    return json.dumps(text, ensure_ascii=True)


def escape_comment_markers(text):
    return text.replace("//", "/\\/").replace("/*", "/\\*")


def number_text(value):
    if isinstance(value, float):
        return repr(value)
    return str(value)


def clamp_bound(setting, value):
    if value is None or setting.type == "double":
        return value
    return max(-SAFE_INTEGER, min(SAFE_INTEGER, value))


class TypeScriptEmitter(Emitter):
    name = "typescript"

    def render(self, model):
        directory = self.options["directory"]
        platform = self.options["platform"]
        if platform not in model.platforms:
            raise EmitError(f"unknown platform {platform}")
        index = model.platforms.index(platform)
        settings = [setting for setting in model.settings
                    if index in setting.platforms]
        return {
            f"{directory}/settings.d.mts": self.declarations(settings),
            f"{directory}/settings.mjs": self.runtime(settings),
            f"{directory}/settings_panel.d.mts": self.panel_declarations(),
            f"{directory}/settings_panel.mjs": self.panel_runtime(settings),
        }

    def value_type(self, setting):
        if setting.type == "enum":
            if not setting.values:
                raise EmitError(f"{setting.key} has no enum values")
            return " | ".join(literal(value) for value in setting.values)
        try:
            return TYPE_NAMES[setting.type]
        except KeyError as error:
            raise EmitError(
                f"{setting.key} has unsupported type {setting.type}") from error

    def declarations(self, settings):
        lines = ["export interface LuxSettingValues {"]
        for setting in settings:
            lines.append(f"  {literal(setting.key)}: "
                         f"{self.value_type(setting)};")
        lines.append("}")
        lines.append("")
        lines.append("export type LuxSettingKey = keyof LuxSettingValues;")
        lines.append("")
        lines.append("export type LuxSettingKind =")
        kinds = sorted({setting.type for setting in settings})
        for position, kind in enumerate(kinds):
            end = ";" if position + 1 == len(kinds) else ""
            lines.append(f"  | {literal(kind)}{end}")
        lines.append("")
        lines.append("export declare const settingKinds: "
                     "Readonly<Record<LuxSettingKey, LuxSettingKind>>;")
        return "\n".join(lines) + "\n"

    def runtime(self, settings):
        lines = ["export const settingKinds = Object.freeze({"]
        for position, setting in enumerate(settings):
            comma = "," if position + 1 < len(settings) else ""
            lines.append(f"  {literal(setting.key)}: "
                         f"{literal(setting.type)}{comma}")
        lines.append("});")
        return "\n".join(lines) + "\n"

    def control(self, setting):
        if setting.type == "boolean":
            return "switch"
        if setting.type == "enum":
            return "select"
        if setting.type in NUMERIC_TYPES:
            if (setting.minimum is not None and setting.maximum is not None
                    and setting.maximum - setting.minimum <= SLIDER_MAX_SPAN):
                return "slider"
            return "number"
        if setting.type == "string_list":
            return "list"
        if setting.format == "rgb_hex":
            return "colour"
        return "text"

    def range_message(self, setting):
        if setting.type not in NUMERIC_TYPES:
            return ""
        unit = f" {setting.unit}" if setting.unit else ""
        if setting.minimum is not None and setting.maximum is not None:
            return (f"{setting.key} must be between "
                    f"{number_text(setting.minimum)} and "
                    f"{number_text(setting.maximum)}{unit}.")
        if setting.minimum is not None:
            return (f"{setting.key} must be at least "
                    f"{number_text(setting.minimum)}{unit}.")
        if setting.maximum is not None:
            return (f"{setting.key} must be at most "
                    f"{number_text(setting.maximum)}{unit}.")
        return ""

    def descriptor(self, setting):
        return {
            "key": setting.key,
            "group": setting.key.split(".")[0],
            "kind": setting.type,
            "control": self.control(setting),
            "default": setting.default,
            "minimum": clamp_bound(setting, setting.minimum),
            "maximum": clamp_bound(setting, setting.maximum),
            "rangeMessage": self.range_message(setting),
            "unit": setting.unit,
            "format": setting.format,
            "values": [{"value": value, "description": description}
                       for value, description in setting.value_docs],
            "description": setting.description,
            "apply": setting.apply,
            "audience": setting.audience,
            "stability": setting.stability,
            "since": setting.since,
            "deprecated": setting.deprecated,
            "replacement": setting.replacement,
        }

    def panel_declarations(self):
        return "\n".join([
            'import type { LuxSettingKey, LuxSettingKind } from "./settings.mjs";',
            "",
            "export type LuxSettingControl =",
            '  | "switch"',
            '  | "select"',
            '  | "slider"',
            '  | "number"',
            '  | "text"',
            '  | "colour"',
            '  | "list";',
            "",
            'export type LuxSettingApply = "live" | "next_load" | "restart";',
            "",
            "export interface LuxSettingValueDescriptor {",
            "  readonly value: string;",
            "  readonly description: string;",
            "}",
            "",
            "export interface LuxSettingDescriptor {",
            "  readonly key: LuxSettingKey;",
            "  readonly group: string;",
            "  readonly kind: LuxSettingKind;",
            "  readonly control: LuxSettingControl;",
            "  readonly default: boolean | number | string | readonly string[];",
            "  readonly minimum: number | null;",
            "  readonly maximum: number | null;",
            "  readonly rangeMessage: string;",
            "  readonly unit: string;",
            "  readonly format: string;",
            "  readonly values: readonly LuxSettingValueDescriptor[];",
            "  readonly description: string;",
            "  readonly apply: LuxSettingApply;",
            '  readonly audience: "integrator" | "end_user";',
            '  readonly stability: "stable" | "experimental";',
            "  readonly since: string;",
            "  readonly deprecated: boolean;",
            "  readonly replacement: string;",
            "}",
            "",
            "export declare const settingsPanelDescriptors: "
            "readonly LuxSettingDescriptor[];",
            "",
        ])

    def panel_runtime(self, settings):
        body = json.dumps([self.descriptor(setting) for setting in settings],
                          indent=2, ensure_ascii=True)
        return ("export const settingsPanelDescriptors = "
                f"{escape_comment_markers(body)};\n")
