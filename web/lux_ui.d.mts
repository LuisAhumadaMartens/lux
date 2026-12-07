import type { LuxPlayer } from "./lux.d.ts";

export declare const LuxUiLayout: Readonly<{ DESKTOP: 0; MOBILE: 1; TV: 2 }>;

export declare const LuxUiSection: Readonly<{
  CONTROLS: 0;
  MENU: 1;
  SEEK_BAR: 2;
  FOCUS: 3;
  ANNOUNCEMENTS: 4;
  MODES: 5;
}>;

export declare const LuxUiPresentation: Readonly<{
  INLINE: 0;
  FULLSCREEN: 1;
  PICTURE_IN_PICTURE: 2;
}>;

export declare const LuxUiDirection: Readonly<{ UP: 0; DOWN: 1; LEFT: 2; RIGHT: 3 }>;

export declare const LuxUiEffect: Readonly<{
  REQUEST_PRESENTATION: 0;
  BACK_TO_APP: 1;
  CUSTOM_ACTION: 2;
  MENU_CHOICE: 3;
  SKIP_AD: 4;
  SET_CAPTION_MIRRORING: 5;
}>;

export declare const LuxUiIntent: Readonly<{
  TOGGLE_PLAY: 0;
  PLAY: 1;
  PAUSE: 2;
  SEEK_STEPS: 3;
  SEEK_TO_FRACTION: 4;
  SCRUB_BEGIN: 5;
  SCRUB_MOVE: 6;
  SCRUB_END: 7;
  SCRUB_CANCEL: 8;
  SET_VOLUME: 9;
  VOLUME_STEPS: 10;
  TOGGLE_MUTE: 11;
  TOGGLE_FULLSCREEN: 12;
  SHOW_CONTROLS: 13;
  HIDE_CONTROLS: 14;
  TOGGLE_CONTROLS: 15;
  POINTER_ACTIVITY: 16;
  POINTER_ENTERED: 17;
  POINTER_LEFT: 18;
  NAVIGATE: 19;
  BACK: 20;
  ACTIVATE_FOCUSED: 21;
  ACTIVATE: 22;
  FOCUS_CONTROL: 23;
  FOCUS_TRAVERSE: 24;
  FOCUS_CHROME: 25;
  MOVE_FOCUS: 26;
  OPEN_MENU: 27;
  MENU_NAVIGATE: 28;
  MENU_BACK: 29;
  MENU_ACTIVATE: 30;
  MENU_PICK: 31;
  SKIP_AD: 32;
  ACTIVATE_CUSTOM: 33;
  PASS_BACK: 34;
  ENTER_PIP: 35;
  EXIT_PIP: 36;
  TOGGLE_PIP: 37;
  CANCEL_PIP: 38;
  APP_BACKGROUNDED: 39;
  APP_FOREGROUNDED: 40;
  TOGGLE_CAPTIONS: 41;
}>;

export type LuxUiIntentName = keyof typeof LuxUiIntent;
export type LuxUiIntentKind = LuxUiIntentName | (typeof LuxUiIntent)[LuxUiIntentName];
export type LuxUiLayoutName = "desktop" | "mobile" | "tv";
export type LuxUiLayoutKind = LuxUiLayoutName | (typeof LuxUiLayout)[keyof typeof LuxUiLayout];
export type LuxUiPresentationName = keyof typeof LuxUiPresentation;
export type LuxUiPresentationKind = LuxUiPresentationName | (typeof LuxUiPresentation)[LuxUiPresentationName];
export type LuxUiSectionName = "controls" | "menu" | "seek_bar" | "focus" | "announcements" | "modes";
export type LuxUiSectionIndex = (typeof LuxUiSection)[keyof typeof LuxUiSection];

export declare const luxUiSectionNames: readonly LuxUiSectionName[];

export type LuxUiTextArgs = Readonly<Record<string, number | string>>;
export type LuxUiControlKind = "button" | "toggle_button" | "slider" | "menu_button" | "custom";
export type LuxUiControlRole = "button" | "slider" | "menu" | "menuitem" | "menuitemradio" | "menuitemcheckbox";
export type LuxUiControlSlot = "progress" | "leading" | "trailing";
export type LuxUiPresentationValue = "inline" | "fullscreen" | "picture_in_picture";

export interface LuxUiValueText {
  readonly key: string;
  readonly args: LuxUiTextArgs;
}

export interface LuxUiControl {
  readonly control_id: number;
  readonly name: string;
  readonly kind: LuxUiControlKind;
  readonly role: LuxUiControlRole;
  readonly slot: LuxUiControlSlot;
  readonly visible: boolean;
  readonly enabled: boolean;
  readonly focusable: boolean;
  readonly pressed: boolean | null;
  readonly expanded: boolean | null;
  readonly label_key: string;
  readonly icon_token: string;
  readonly value_min?: number;
  readonly value_max?: number;
  readonly value_now?: number;
  readonly value_text?: LuxUiValueText;
}

export interface LuxUiControlsSection {
  readonly version: number;
  readonly items: readonly LuxUiControl[];
}

export interface LuxUiMenuNode {
  readonly id: string;
  readonly label_key: string;
  readonly kind: "submenu" | "choice" | "toggle";
  readonly selected: boolean;
  readonly label_args?: LuxUiTextArgs;
  readonly children: readonly LuxUiMenuNode[];
}

export interface LuxUiMenuSection {
  readonly version: number;
  readonly open: boolean;
  readonly path: readonly number[];
  readonly highlighted: number;
  readonly root: LuxUiMenuNode | null;
}

export interface LuxUiSeekBarSection {
  readonly version: number;
  readonly playhead: {
    readonly position_us: number;
    readonly rate: number;
    readonly anchor_us: number;
  };
  readonly duration_us: number;
  readonly duration_known: boolean;
  readonly live: boolean;
  readonly window_us: readonly [number, number];
  readonly buffered_us: readonly (readonly [number, number])[];
  readonly scrub: { readonly fraction: number; readonly position_us: number } | null;
}

export interface LuxUiFocusEdges {
  readonly id: string;
  readonly up: string | null;
  readonly down: string | null;
  readonly left: string | null;
  readonly right: string | null;
}

export interface LuxUiFocusSection {
  readonly version: number;
  readonly target: string | null;
  readonly restore: string;
  readonly edges: readonly LuxUiFocusEdges[];
}

export interface LuxUiAnnouncement {
  readonly sequence: number;
  readonly key: string;
  readonly args: LuxUiTextArgs;
  readonly politeness: "polite" | "assertive";
}

export interface LuxUiAnnouncementsSection {
  readonly version: number;
  readonly queue: readonly LuxUiAnnouncement[];
}

export type LuxUiPhase = "idle" | "loading" | "playing" | "paused" | "buffering" | "ended" | "error";

export interface LuxUiModesSection {
  readonly version: number;
  readonly phase: LuxUiPhase;
  readonly spinner: boolean;
  readonly error: { readonly code: number; readonly retryable: boolean } | null;
  readonly chrome_visible: boolean;
  readonly ad: {
    readonly active: boolean;
    readonly owner: "ui" | "provider";
    readonly skip: "not_skippable" | "waiting" | "available";
    readonly phase: "loading" | "playing" | "paused" | "buffering";
    readonly provider_owns_skip: boolean;
    readonly show_countdown: boolean;
    readonly show_pod_position: boolean;
    readonly countdown_seconds: number;
    readonly pod_index: number;
    readonly pod_size: number;
  };
  readonly presentation: LuxUiPresentationValue;
  readonly pip: {
    readonly suspended: boolean;
    readonly held: boolean;
    readonly restore: LuxUiPresentationValue;
    readonly captions_mirrored: boolean;
  };
  readonly layout: LuxUiLayoutName;
  readonly rtl: boolean;
}

export interface LuxUiSections {
  readonly controls: LuxUiControlsSection;
  readonly menu: LuxUiMenuSection;
  readonly seek_bar: LuxUiSeekBarSection;
  readonly focus: LuxUiFocusSection;
  readonly announcements: LuxUiAnnouncementsSection;
  readonly modes: LuxUiModesSection;
}

export interface LuxUiFrame {
  readonly changed: number;
  readonly versions: readonly number[];
  readonly now: number;
}

export interface LuxUiEffectDetail {
  readonly kind: (typeof LuxUiEffect)[keyof typeof LuxUiEffect];
  readonly sequence: number;
  readonly presentation: (typeof LuxUiPresentation)[keyof typeof LuxUiPresentation];
  readonly enabled: boolean;
  readonly text: string;
}

export interface LuxUiEventMap {
  effect: CustomEvent<LuxUiEffectDetail>;
  frame: CustomEvent<LuxUiFrame>;
}

export interface LuxUiIntentOptions {
  readonly argument?: number;
  readonly value?: number;
}

export interface LuxUiKeyEvent {
  readonly key: string;
  readonly shiftKey?: boolean;
  readonly ctrlKey?: boolean;
  readonly metaKey?: boolean;
  readonly altKey?: boolean;
}

export interface LuxUiCreateOptions {
  readonly layout?: LuxUiLayoutKind;
  readonly rtl?: boolean;
  readonly clock?: () => number;
  readonly requestFrame?: ((callback: () => void) => unknown) | null;
  readonly cancelFrame?: ((token: unknown) => void) | null;
}

export declare class LuxUi extends EventTarget {
  static create(player: LuxPlayer, options?: LuxUiCreateOptions): LuxUi;
  private constructor(player: LuxPlayer, handle: bigint, options: LuxUiCreateOptions);
  addEventListener<K extends keyof LuxUiEventMap>(type: K, listener: ((this: LuxUi, event: LuxUiEventMap[K]) => void) | { handleEvent(event: LuxUiEventMap[K]): void } | null, options?: boolean | AddEventListenerOptions): void;
  removeEventListener<K extends keyof LuxUiEventMap>(type: K, listener: ((this: LuxUi, event: LuxUiEventMap[K]) => void) | { handleEvent(event: LuxUiEventMap[K]): void } | null, options?: boolean | EventListenerOptions): void;
  dispatch(kind: LuxUiIntentKind, options?: LuxUiIntentOptions): void;
  dispatchKey(event: LuxUiKeyEvent | string): boolean;
  notifyPresentation(mode: LuxUiPresentationKind): void;
  takeFrame(): LuxUiFrame;
  section<K extends LuxUiSectionName>(name: K): LuxUiSections[K];
  section(name: LuxUiSectionIndex): LuxUiSections[LuxUiSectionName];
  now(): number;
  dispose(): void;
}
