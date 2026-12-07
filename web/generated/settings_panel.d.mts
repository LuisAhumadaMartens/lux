import type { LuxSettingKey, LuxSettingKind } from "./settings.mjs";

export type LuxSettingControl =
  | "switch"
  | "select"
  | "slider"
  | "number"
  | "text"
  | "colour"
  | "list";

export type LuxSettingApply = "live" | "next_load" | "restart";

export interface LuxSettingValueDescriptor {
  readonly value: string;
  readonly description: string;
}

export interface LuxSettingDescriptor {
  readonly key: LuxSettingKey;
  readonly group: string;
  readonly kind: LuxSettingKind;
  readonly control: LuxSettingControl;
  readonly default: boolean | number | string | readonly string[];
  readonly minimum: number | null;
  readonly maximum: number | null;
  readonly rangeMessage: string;
  readonly unit: string;
  readonly format: string;
  readonly values: readonly LuxSettingValueDescriptor[];
  readonly description: string;
  readonly apply: LuxSettingApply;
  readonly audience: "integrator" | "end_user";
  readonly stability: "stable" | "experimental";
  readonly since: string;
  readonly deprecated: boolean;
  readonly replacement: string;
}

export declare const settingsPanelDescriptors: readonly LuxSettingDescriptor[];
