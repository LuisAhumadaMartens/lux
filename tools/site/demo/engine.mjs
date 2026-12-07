import { LuxPlayer } from "lux";
import { CapabilitySession, SelectOutputPath } from "lux/output-selection";
import { loadWasm } from "lux/wasm-loader";

export class EngineUnavailableError extends Error {
  constructor(message, options) {
    super(message, options);
    this.name = "EngineUnavailableError";
  }
}

const referenceRendition = Object.freeze({
  id: "reference",
  streams: Object.freeze([
    Object.freeze({
      id: "video",
      type: "video",
      codec: "avc1.640028",
      mimeType: 'video/mp4; codecs="avc1.640028"',
      width: 1920,
      height: 1080,
      frameRate: 30,
      bitrate: 5000000,
    }),
    Object.freeze({
      id: "audio",
      type: "audio",
      codec: "mp4a.40.2",
      mimeType: 'audio/mp4; codecs="mp4a.40.2"',
      channels: "2",
      sampleRate: 48000,
      bitrate: 128000,
    }),
  ]),
});

export function variantLabel(variant) {
  return variant.threaded ? "threaded" : "single-threaded";
}

export async function loadEngine({
  settings = {},
  video = null,
  environment = {},
  base = import.meta.url,
  importModule = (url) => import(url),
} = {}) {
  const artifacts = {
    "lux-single.js": new URL("./engine/lux_web_bindings.mjs", base).href,
  };
  try {
    await import("lux/fetch-transport");
    const loaded = await loadWasm({
      artifacts,
      settings: { threading: "single", useWorker: settings.useWorker ?? true },
      environment,
      instantiate: async (url, variant) => {
        const { default: create } = await importModule(url);
        return { module: await create(), variant };
      },
    });
    return {
      player: LuxPlayer.create(loaded.module, video === null ? {} : { video }),
      variant: loaded.variant,
      label: variantLabel(loaded.variant),
    };
  } catch (error) {
    throw new EngineUnavailableError("The playback engine could not be loaded", { cause: error });
  }
}

export async function probeOutputPath({ api = globalThis, preferredPath = "auto" } = {}) {
  const isIphone = /iPhone/.test(api.navigator?.userAgent ?? "");
  const result = await SelectOutputPath(
    { preferredPath, isIphone, renditions: [referenceRendition] },
    new CapabilitySession(api),
  );
  return { path: result.path, reason: result.reason };
}
