import type { LuxSettingDescriptor } from "./generated/settings_panel.mjs";
import type { LuxSettingKey, LuxSettingValues } from "./generated/settings.mjs";

export type { LuxSettingApply, LuxSettingControl, LuxSettingDescriptor, LuxSettingValueDescriptor } from "./generated/settings_panel.mjs";

export declare const settingsStorageKey: "lux.settings";
export declare const settingsPermalinkPrefix: "set.";
export declare const applyLabels: Readonly<Record<"live" | "next_load" | "restart", string>>;

export type SettingValidation<V = unknown> =
  | { readonly ok: true; readonly value: V }
  | { readonly ok: false; readonly message: string };

export type SettingStatus =
  | "default"
  | "stored"
  | "applied"
  | "invalid"
  | "rejected"
  | "pending_next_load"
  | "pending_restart";

export interface SettingsTarget {
  setSetting<K extends LuxSettingKey>(key: K, value: LuxSettingValues[K]): void | Promise<void>;
}

export interface SettingsModelOptions {
  readonly descriptors?: readonly LuxSettingDescriptor[];
  readonly storage?: Pick<Storage, "getItem" | "setItem" | "removeItem"> | null;
  readonly hash?: string;
  readonly target?: SettingsTarget | null;
}

export declare function validateSetting(descriptor: LuxSettingDescriptor, input: unknown): SettingValidation;
export declare function settingText(value: unknown): string;

export declare class SettingsModel {
  constructor(options?: SettingsModelOptions);
  readonly descriptors: readonly LuxSettingDescriptor[];
  readonly groups: readonly string[];
  readonly persistenceError: boolean;
  descriptor(key: string): LuxSettingDescriptor | undefined;
  get<K extends LuxSettingKey>(key: K): LuxSettingValues[K];
  isDefault(key: LuxSettingKey): boolean;
  error(key: LuxSettingKey): string;
  status(key: LuxSettingKey): SettingStatus;
  values(): Record<string, unknown>;
  subscribe(listener: (model: SettingsModel) => void): () => boolean;
  settled(): Promise<void>;
  attach(target: SettingsTarget | null): void;
  set<K extends LuxSettingKey>(key: K, input: unknown): Promise<SettingValidation<LuxSettingValues[K]>>;
  reset(key: LuxSettingKey): Promise<SettingValidation>;
  resetAll(): Promise<{ readonly ok: true }>;
  applyTo(target: SettingsTarget, options?: { readonly restart?: boolean }): Promise<void>;
  permalink(href: string): string;
}

export interface RenderedSettingsPanel {
  readonly element: HTMLElement;
  row(key: LuxSettingKey): HTMLElement | undefined;
  dispose(): void;
}

export declare function renderSettingsPanel(model: SettingsModel, container: Element): RenderedSettingsPanel;
