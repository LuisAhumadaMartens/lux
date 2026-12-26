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

export declare const LuxUiThemeSection: Readonly<{
  THEME_PALETTE: 6;
  THEME_TOKENS: 7;
  THEME_ICONS: 8;
  THEME_ANIMATIONS: 9;
  THEME_SURFACES: 10;
  THEME_FONTS: 14;
}>;

export declare const LuxUiViewSection: Readonly<{ LAYOUT: 11; PROGRESS: 12; ANIMATION: 15 }>;
export declare const LuxUiSizeSection: Readonly<{ SIZE: 13 }>;

export declare const LuxUiScheme: Readonly<{ DARK: 0; LIGHT: 1 }>;

export declare const LuxUiContrast: Readonly<{ STANDARD: 0; HIGH: 1 }>;

export declare const LuxUiDensity: Readonly<{ DESKTOP: 0; PHONE: 1; TABLET: 2; TV: 3 }>;

export declare const LuxUiMotion: Readonly<{ FULL: 0; REDUCED: 1 }>;

export declare const LuxUiDynamicRange: Readonly<{ SDR: 0; HDR: 1 }>;

export interface LuxUiContexts {
  scheme?: "dark" | "light" | (typeof LuxUiScheme)[keyof typeof LuxUiScheme];
  contrast?: "standard" | "high" | (typeof LuxUiContrast)[keyof typeof LuxUiContrast];
  density?: "desktop" | "phone" | "tablet" | "tv" | (typeof LuxUiDensity)[keyof typeof LuxUiDensity];
  motion?: "full" | "reduced" | (typeof LuxUiMotion)[keyof typeof LuxUiMotion];
  dynamicRange?: "sdr" | "hdr" | (typeof LuxUiDynamicRange)[keyof typeof LuxUiDynamicRange];
}

export declare const LuxUiGamut: Readonly<{ SRGB: 0; DISPLAY_P3: 1; REC2020: 2 }>;

export type LuxUiGamutName = keyof typeof LuxUiGamut;
export type LuxUiGamutKind = LuxUiGamutName | (typeof LuxUiGamut)[LuxUiGamutName];

export declare const LuxUiPresentation: Readonly<{
  INLINE: 0;
  FULLSCREEN: 1;
  PICTURE_IN_PICTURE: 2;
}>;

export declare const LuxUiDirection: Readonly<{ UP: 0; DOWN: 1; LEFT: 2; RIGHT: 3 }>;

export declare const LuxUiSlot: Readonly<{ PROGRESS: 0; LEADING: 1; TRAILING: 2 }>;

export declare const LuxUiTriState: Readonly<{ OFF: 0; ON: 1; UNCHANGED: 2 }>;

export declare const LuxUiAdEvent: Readonly<{
  BREAK_START: 0;
  AD_START: 1;
  PROGRESS: 2;
  SKIPPABLE_STATE_CHANGE: 3;
  PAUSE: 4;
  RESUME: 5;
  BREAK_END: 6;
}>;

export declare const LuxUiAdFlag: Readonly<{ SKIPPABLE: 1; PROVIDER_RENDERS_UI: 2; PROVIDER_OWNS_SKIP: 4 }>;

export interface LuxUiAdReport {
  readonly type: "adbreakstart" | "adstart" | "adprogress" | "adskippablestatechange" | "adpause" | "adresume"
    | "adbreakend" | "alladscompleted";
  readonly currentTime?: number;
  readonly skipOffset?: number;
  readonly podPosition?: number;
  readonly podSize?: number;
  readonly skippable?: boolean;
  readonly providerRendersUi?: boolean;
  readonly providerOwnsSkip?: boolean;
}

export declare const LuxUiEffect: Readonly<{
  REQUEST_PRESENTATION: 0;
  BACK_TO_APP: 1;
  CUSTOM_ACTION: 2;
  MENU_CHOICE: 3;
  SKIP_AD: 4;
  SET_CAPTION_MIRRORING: 5;
  AD_CLICK_THROUGH: 6;
  AD_PAUSE: 7;
  AD_RESUME: 8;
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
  SEEK_TO_LIVE: 42;
  AD_CLICK_THROUGH: 43;
  POINTER_TRACK_DISTANCE: 44;
  CYCLE_TIME_MODE: 45;
}>;

export type LuxUiIntentName = keyof typeof LuxUiIntent;
export type LuxUiIntentKind = LuxUiIntentName | (typeof LuxUiIntent)[LuxUiIntentName];
export type LuxUiLayoutName = "desktop" | "mobile" | "tv";
export type LuxUiVideoFitName = "contain" | "cover" | "stretch";
export type LuxUiVideoFillModeName = "solid" | "ambient";
export type LuxUiLayoutKind = LuxUiLayoutName | (typeof LuxUiLayout)[keyof typeof LuxUiLayout];
export type LuxUiPresentationName = keyof typeof LuxUiPresentation;
export type LuxUiPresentationKind = LuxUiPresentationName | (typeof LuxUiPresentation)[LuxUiPresentationName];
export type LuxUiSectionName =
  | "controls" | "menu" | "seek_bar" | "focus" | "announcements" | "modes" | "layout" | "progress"
  | "theme_palette" | "theme_tokens" | "theme_icons" | "theme_animations" | "theme_surfaces"
  | "theme_fonts" | "animation";
export type LuxUiSectionIndex =
  | (typeof LuxUiSection)[keyof typeof LuxUiSection]
  | (typeof LuxUiThemeSection)[keyof typeof LuxUiThemeSection]
  | (typeof LuxUiViewSection)[keyof typeof LuxUiViewSection];

export declare const luxUiSectionNames: readonly LuxUiSectionName[];

export type LuxUiTextArgs = Readonly<Record<string, number | string>>;
export type LuxUiControlKind = "button" | "toggle_button" | "slider" | "menu_button" | "custom";
export type LuxUiControlRole = "button" | "slider" | "menu" | "menuitem" | "menuitemradio" | "menuitemcheckbox";
export type LuxUiControlSlot = "progress" | "leading" | "trailing";

export interface LuxUiCustomControl {
  readonly name: string;
  readonly labelKey?: string;
  readonly iconToken?: string;
  readonly slot?: LuxUiControlSlot | (typeof LuxUiSlot)[keyof typeof LuxUiSlot];
}

export interface LuxUiControlChanges {
  readonly visible?: boolean;
  readonly enabled?: boolean;
  readonly pressed?: boolean;
}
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
  readonly at_live_edge: boolean;
  readonly window_us: readonly [number, number];
  readonly buffered_us: readonly (readonly [number, number])[];
  readonly ad_markers: readonly LuxUiAdMarker[];
  readonly scrub: { readonly fraction: number; readonly position_us: number } | null;
}

export interface LuxUiAdMarker {
  readonly start_us: number;
  readonly duration_us: number;
  readonly occupies: "point" | "range";
  readonly style: "highlight" | "primary";
  readonly played: boolean;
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
  readonly control_bar_rtl?: boolean;
  readonly video_fit?: LuxUiVideoFitName;
  readonly video_fill_mode?: LuxUiVideoFillModeName;
  readonly video_fill_color?: string;
}

export interface LuxUiLayoutItem {
  readonly item: "progress" | "spacer" | "time_primary" | "time_secondary" | "title" | "slot";
  readonly slot?: string;
  readonly grow: boolean;
  readonly controls?: readonly string[];
}

export interface LuxUiLayoutRegion {
  readonly region: "top" | "centre" | "bottom" | "edge";
  readonly surface: string | null;
  readonly rows: readonly (readonly LuxUiLayoutItem[])[];
}

export interface LuxUiLayoutSection {
  readonly version: number;
  readonly active: boolean;
  readonly name: string;
  readonly regions: readonly LuxUiLayoutRegion[];
  readonly ad_band: readonly string[];
}

export interface LuxUiProgressSection {
  readonly version: number;
  readonly visible: boolean;
  readonly awake: boolean;
  readonly rest: "hidden" | "line" | "buffered";
  readonly wake: "always" | "hover" | "proximity";
  readonly proximity_px: number;
  readonly knob: "always" | "awake" | "never";
  readonly segments: "none" | "chapters";
  readonly preview: "none" | "time" | "thumbnail";
  readonly idle: "hidden" | "progress";
  readonly time_mode: "elapsed_total" | "elapsed_remaining" | "split_total" | "split_remaining" | "remaining";
  readonly time_toggle: boolean;
}

export type LuxUiAnimationSlot =
  | "controls.show" | "controls.hide" | "loading" | "buffering" | "playPause" | "volume"
  | "captionsToggle" | "fullscreenToggle" | "seek" | "scrub" | "error";

export interface LuxUiAnimationStart {
  readonly sequence: number;
  readonly slot: LuxUiAnimationSlot;
  readonly direction: "forwards" | "backwards";
  readonly mirrored: boolean;
  readonly at_end: boolean;
  readonly reduced: boolean;
  readonly at_us: number;
  readonly control: string | null;
  readonly from: string;
  readonly to: string;
}

export interface LuxUiAnimationLoop {
  readonly slot: LuxUiAnimationSlot;
  readonly static_icon: boolean;
  readonly reduced: boolean;
}

export interface LuxUiAnimationSection {
  readonly version: number;
  readonly give_way: boolean;
  readonly starts: readonly LuxUiAnimationStart[];
  readonly loops: readonly LuxUiAnimationLoop[];
}

export interface LuxUiThemeDocument {
  readonly version: number;
  readonly schema: number;
}

export interface LuxUiThemeColour {
  readonly space: "srgb" | "display-p3" | "rec2020";
  readonly red: number;
  readonly green: number;
  readonly blue: number;
  readonly alpha: number;
}

export interface LuxUiThemePaletteSection extends LuxUiThemeDocument {
  readonly theme: string;
  readonly palette: LuxUiThemeColour["space"];
  readonly contexts: Readonly<Record<"scheme" | "contrast" | "density" | "motion" | "dynamic_range", string>>;
  readonly options: Readonly<Record<string, string>>;
}

export interface LuxUiThemeTokensSection extends LuxUiThemeDocument {
  readonly palette: LuxUiThemeColour["space"];
  readonly tokens: Readonly<Record<string, { readonly type: string; readonly value: unknown }>>;
  readonly media?: Readonly<Record<string, { readonly type: string; readonly value: unknown }>>;
}

export interface LuxUiThemeDrawing {
  readonly view_box: readonly [number, number, number, number];
  readonly nodes: ReadonlyArray<{
    readonly element: string;
    readonly parent: number | null;
    readonly attributes: Readonly<Record<string, string>>;
    readonly commands: ReadonlyArray<readonly [string, ...number[]]>;
  }>;
}

export interface LuxUiThemeIconsSection extends LuxUiThemeDocument {
  readonly icons: Readonly<Record<string, LuxUiThemeDrawing>>;
  readonly decorations: Readonly<Record<string, LuxUiThemeDrawing>>;
}

export interface LuxUiThemeAnimationsSection extends LuxUiThemeDocument {
  readonly palette: LuxUiThemeColour["space"];
  readonly animations: Readonly<Record<string, unknown>>;
}

export interface LuxUiThemeSurface {
  readonly kind: string;
  readonly color?: LuxUiThemeColour;
  readonly tint?: LuxUiThemeColour;
  readonly fallback?: LuxUiThemeColour;
  readonly filter?: string;
  readonly decoration?: string;
}

export interface LuxUiThemeSurfacesSection extends LuxUiThemeDocument {
  readonly palette: LuxUiThemeColour["space"];
  readonly surfaces: Readonly<Record<string, LuxUiThemeSurface>>;
  readonly media?: Readonly<Record<string, LuxUiThemeSurface>>;
  readonly filters: Readonly<Record<string, unknown>>;
}

export interface LuxUiThemeFontFace {
  readonly weight: readonly [number, number];
  readonly style: "normal" | "italic";
  readonly data: string;
}

export interface LuxUiThemeFontFamily {
  readonly family: string;
  readonly faces: readonly LuxUiThemeFontFace[];
}

export interface LuxUiThemeFontsSection {
  readonly fonts: Readonly<Record<string, LuxUiThemeFontFamily>>;
}

export interface LuxUiSections {
  readonly animation: LuxUiAnimationSection;
  readonly theme_palette: LuxUiThemePaletteSection;
  readonly theme_tokens: LuxUiThemeTokensSection;
  readonly theme_icons: LuxUiThemeIconsSection;
  readonly theme_animations: LuxUiThemeAnimationsSection;
  readonly theme_surfaces: LuxUiThemeSurfacesSection;
  readonly theme_fonts: LuxUiThemeFontsSection;
  readonly layout: LuxUiLayoutSection;
  readonly progress: LuxUiProgressSection;
  readonly controls: LuxUiControlsSection;
  readonly menu: LuxUiMenuSection;
  readonly seek_bar: LuxUiSeekBarSection;
  readonly focus: LuxUiFocusSection;
  readonly announcements: LuxUiAnnouncementsSection;
  readonly modes: LuxUiModesSection;
}

export interface LuxUiAspectRatio {
  readonly width: number;
  readonly height: number;
}

export interface LuxUiSizeSectionData {
  readonly version: number;
  readonly active: boolean;
  readonly mode: "fixed" | "dynamic";
  readonly latched: boolean;
  readonly aspect_ratio: LuxUiAspectRatio;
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
  readonly drawsThemeLayout?: boolean;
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
  reportGamut(gamut: LuxUiGamutKind): void;
  reportContexts(contexts: LuxUiContexts): void;
  reportAdEvent(event: LuxUiAdReport): void;
  registerControl(control: LuxUiCustomControl): number;
  updateControl(name: string, changes?: LuxUiControlChanges): void;
  takeFrame(): LuxUiFrame;
  section<K extends LuxUiSectionName>(name: K): LuxUiSections[K];
  section(name: LuxUiSectionIndex): LuxUiSections[LuxUiSectionName];
  section(name: "size" | (typeof LuxUiSizeSection)["SIZE"]): LuxUiSizeSectionData;
  now(): number;
  dispose(): void;
}
