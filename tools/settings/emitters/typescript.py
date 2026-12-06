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


def literal(text):
    return json.dumps(text, ensure_ascii=True)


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
