import type { LuxPlayer } from "./lux.d.ts";

export interface LuxCaptionFrame {
  readonly changed: boolean;
  readonly version: number;
  readonly showing: number;
  readonly cueCount: number;
}

export type LuxCaptionAnchor = "start" | "centre" | "end";

export interface LuxCaptionAxis {
  readonly from: "start" | "end";
  readonly anchor: LuxCaptionAnchor;
  readonly unit: "percent" | "lines";
  readonly offset: number;
  readonly extent: number | null;
}

export interface LuxCaptionRun {
  readonly text: string;
  readonly voice: string;
  readonly language: string;
  readonly classes: readonly string[];
  readonly bold: boolean;
  readonly italic: boolean;
  readonly underline: boolean;
  readonly font_family: string | null;
  readonly font_size: number;
  readonly colour: string | null;
}

export interface LuxCaptionCue {
  readonly track: number;
  readonly id: string;
  readonly start_us: number;
  readonly end_us: number;
  readonly region: string | null;
  readonly writing_mode: "horizontal" | "vertical_rl";
  readonly direction: "ltr" | "rtl";
  readonly text_align: "left" | "centre" | "right";
  readonly placement: "flow" | "fixed";
  readonly box: { readonly horizontal: LuxCaptionAxis; readonly vertical: LuxCaptionAxis };
  readonly fade_in_us: number;
  readonly fade_out_us: number;
  readonly runs: readonly LuxCaptionRun[];
  readonly ruby: string | null;
}

export interface LuxCaptionPreferences {
  readonly enabled: boolean | null;
  readonly font_family:
    | "default" | "monospace_serif" | "proportional_serif" | "monospace_sans"
    | "proportional_sans" | "casual" | "cursive" | "small_caps" | null;
  readonly font_size_scale: number | null;
  readonly text_color: string | null;
  readonly text_opacity: number | null;
  readonly background_color: string | null;
  readonly background_opacity: number | null;
  readonly window_color: string | null;
  readonly window_opacity: number | null;
  readonly edge_style: "none" | "raised" | "depressed" | "uniform" | "drop_shadow" | null;
  readonly position_offset_percent: number | null;
}

export interface LuxCaptionBitmapCue {
  readonly id: string;
  readonly start_us: number;
  readonly end_us: number;
  readonly width: number;
  readonly height: number;
}

export interface LuxCaptionDocument {
  readonly version: number;
  readonly showing: number;
  readonly safe_area: { readonly inset_percent: number };
  readonly avoid_controls: boolean;
  readonly preferences: LuxCaptionPreferences;
  readonly cues: readonly LuxCaptionCue[];
  readonly bitmap_cues: readonly LuxCaptionBitmapCue[];
}

export interface LuxCaptionSource {
  take(): LuxCaptionFrame;
  read(): LuxCaptionDocument;
}

export declare class LuxCaptions implements LuxCaptionSource {
  private constructor();
  static create(player: LuxPlayer): LuxCaptions;
  readonly released: boolean;
  take(): LuxCaptionFrame;
  read(): LuxCaptionDocument;
  release(): void;
}
