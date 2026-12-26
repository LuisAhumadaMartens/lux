import type { LuxCaptionDocument, LuxCaptionSource } from "./lux_captions.d.mts";

export interface CaptionOccupiedRect {
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

export interface CaptionLayerOptions {
  readonly occupiedRects?: () => readonly CaptionOccupiedRect[];
  readonly now?: () => number;
  readonly reduceMotion?: () => boolean;
  readonly document?: Document;
  readonly source?: LuxCaptionSource;
  readonly measure?: (node: HTMLElement) => { readonly width: number; readonly height: number };
  readonly size?: () => { readonly width: number; readonly height: number };
  readonly requestFrame?: ((callback: () => void) => number) | null;
  readonly cancelFrame?: ((token: number) => void) | null;
  readonly lineHeight?: () => number;
  readonly observeResize?: boolean;
}

export declare class CaptionLayer {
  constructor(container: HTMLElement, options?: CaptionLayerOptions);
  readonly safe: HTMLElement;
  readonly showing: boolean;
  setSource(source: LuxCaptionSource | null): void;
  setShowing(showing: boolean): void;
  setOccupiedRects(rectangles: readonly CaptionOccupiedRect[]): void;
  setControlsTop(top: number | null): void;
  refresh(): void;
  paint(document: LuxCaptionDocument): void;
  relayout(): void;
  clear(): void;
  dispose(): void;
}
