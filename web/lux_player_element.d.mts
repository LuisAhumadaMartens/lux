import type { LuxPlayerEventMap, LuxTimeRange } from "./lux.d.ts";

export interface LuxPlayerLike extends EventTarget {
  src: string;
  autoplay: boolean;
  muted: boolean;
  volume: number;
  playbackRate: number;
  currentTime: number;
  readonly paused: boolean;
  readonly ended: boolean;
  readonly seeking: boolean;
  readonly duration: number;
  readonly readyState: number;
  readonly buffered: readonly LuxTimeRange[];
  readonly seekable: readonly LuxTimeRange[];
  readonly error: { readonly code: number } | null;
  play(): Promise<void>;
  pause(): void;
  getSetting?(key: string): unknown;
  getStatistics?(): { readonly droppedFrames: number | bigint | null; readonly averagePlaybackBitrateKbps: number | null; readonly renditionSwitchCount: number | bigint | null } | null;
  getTextTracks?(): ReadonlyArray<{ readonly id: string; readonly kind: number | string; readonly label: string; readonly language: string; mode: number | string }>;
}

export interface LuxPlayerLabels {
  captions: string;
  captionsOff: string;
  speed: string;
  stats: string;
  stateLabel: string;
  position: string;
  droppedFrames: string;
  bitrate: string;
  switches: string;
  player: string;
}

export declare const FORWARDED_EVENTS: readonly (keyof LuxPlayerEventMap)[];
export declare const PLAYBACK_RATES: readonly number[];
export declare const DEFAULT_LABELS: Readonly<LuxPlayerLabels>;
export declare function iconUrl(name: "play" | "pause" | "volumeOn" | "volumeOff" | "captions" | "settings" | "spinner"): string;

export declare class LuxPlayerElement extends HTMLElement {
  static readonly observedAttributes: readonly string[];
  player: LuxPlayerLike | null;
  readonly videoElement: HTMLVideoElement;
  readonly canvasElement: HTMLCanvasElement;
  src: string;
  poster: string;
  controls: boolean;
  autoplay: boolean;
  muted: boolean;
  readonly paused: boolean;
  currentTime: number;
  readonly duration: number;
  volume: number;
  cueMarkers: readonly number[];
  statsExtras: Readonly<Record<string, string | number>>;
  labels: Partial<LuxPlayerLabels>;
  statsVisible: boolean;
  play(): Promise<void>;
  pause(): void;
  attachPlayer(player: LuxPlayerLike | null): void;
  detachPlayer(): void;
  showControls(): void;
  addEventListener<K extends keyof LuxPlayerEventMap | "playrejected">(type: K, listener: (event: CustomEvent) => void, options?: boolean | AddEventListenerOptions): void;
  addEventListener(type: string, listener: EventListenerOrEventListenerObject, options?: boolean | AddEventListenerOptions): void;
}

export declare function defineLuxPlayer(name?: string, registry?: CustomElementRegistry): typeof LuxPlayerElement;

declare global {
  interface HTMLElementTagNameMap {
    "lux-player": LuxPlayerElement;
  }
}
