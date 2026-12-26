import {
  MediaSourceController,
  mediaSourceSupports,
  sourceBufferSupportsChangeType,
} from "./media_source_driver.mjs";
import { reportOutputCommit } from "./output_commit.mjs";
import { offerFrameOutput } from "./webcodecs_decoder.mjs";

function allocateString(module, value) {
  const size = module.lengthBytesUTF8(value) + 1;
  const pointer = module._malloc(size);
  module.stringToUTF8(value, pointer, size);
  return pointer;
}

function withRanges(module, ranges, call) {
  const pointer = module._malloc(Math.max(1, ranges.length) * 16);
  try {
    const view = module.HEAPF64;
    ranges.forEach(([start, end], index) => {
      view[(pointer >>> 3) + index * 2] = start;
      view[(pointer >>> 3) + index * 2 + 1] = end;
    });
    call(pointer, ranges.length);
  } finally {
    module._free(pointer);
  }
}

function createSink(module, core) {
  return {
    operation: (operation, trackId, outcome, ranges) => withRanges(
      module, ranges,
      (pointer, count) => module._lux_web_mse_operation(
        core, operation, trackId, outcome, pointer, count)),
    element: (snapshot) => module._lux_web_mse_element(
      core, snapshot.epoch, snapshot.observedAt, snapshot.currentTime,
      snapshot.readyState, snapshot.advancing ? 1 : 0, snapshot.seeking ? 1 : 0,
      snapshot.ended ? 1 : 0, snapshot.totalVideoFrames,
      snapshot.droppedVideoFrames, snapshot.corruptedVideoFrames,
      snapshot.displayWidth, snapshot.displayHeight, snapshot.videoHeight),
    buffered: (trackId, ranges, trimmedEnd = NaN) => withRanges(
      module, ranges,
      (pointer, count) => module._lux_web_mse_buffered(
        core, trackId, pointer, count, trimmedEnd)),
    streaming: (streaming) => module._lux_web_mse_streaming(core, streaming ? 1 : 0),
    error: (kind, message) => {
      const pointer = allocateString(module, String(message));
      try {
        module._lux_web_mse_error(core, kind, pointer);
      } finally {
        module._free(pointer);
      }
    },
  };
}

export function createMediaOutputs(module, api = globalThis) {
  let pending = null;
  let nextOutput = 1;
  const outputs = new Map();
  const controllers = new Map();
  const buffers = new Map();

  const output = (id) => {
    const entry = outputs.get(id);
    if (!entry) {
      throw new Error("Unknown media output");
    }
    return entry;
  };
  const controller = (core) => {
    const entry = controllers.get(core);
    if (!entry) {
      throw new Error("Unknown media source controller");
    }
    return entry;
  };

  return {
    offer(options) {
      pending = options;
    },
    discard() {
      pending = null;
    },
    claim() {
      if (pending === null) {
        return 0;
      }
      const id = nextOutput++;
      outputs.set(id, pending);
      pending = null;
      return id;
    },
    release(id) {
      outputs.delete(id);
    },
    isTypeSupported(id, mimeType) {
      return mediaSourceSupports(api, output(id).mediaSource, mimeType);
    },
    supportsChangeType() {
      return sourceBufferSupportsChangeType(api);
    },
    preferredOutputPath(id) {
      return output(id).preferredOutputPath;
    },
    deviceRequiresMse() {
      return typeof api.MediaSource !== "function" && typeof api.ManagedMediaSource === "function";
    },
    createController(id, core) {
      const options = output(id);
      controllers.set(core, new MediaSourceController({
        element: options.element,
        sink: createSink(module, core),
        api,
        options: {
          mediaSource: options.mediaSource,
          airplayAlternateSource: options.airplayAlternateSource,
          alternateSourceUrl: options.alternateSourceUrl,
        },
      }));
      buffers.set(core, []);
      reportOutputCommit(options.element, "mse");
    },
    addBuffer(core, trackId, mimeType) {
      buffers.get(core)?.push({ trackId, mimeType });
    },
    open(core, epoch, timestampOffset) {
      controller(core).open({ epoch, buffers: buffers.get(core), timestampOffset });
    },
    append: (core, operation, trackId, bytes) =>
      controller(core).append(operation, trackId, bytes),
    remove: (core, operation, trackId, start, end) =>
      controller(core).remove(operation, trackId, start, end),
    changeType: (core, trackId, mimeType) =>
      controller(core).changeType(trackId, mimeType),
    reset: (core, epoch, position) => controller(core).reset(epoch, position),
    setTimeline: (core, duration, start, end) =>
      controller(core).setTimeline(duration, start, end),
    setCurrentTime: (core, position) => controller(core).setCurrentTime(position),
    setPlaybackRate: (core, rate) => controller(core).setPlaybackRate(rate),
    setPreservesPitch: (core, preserves) => controller(core).setPreservesPitch(preserves),
    setVolume: (core, volume) => controller(core).setVolume(volume),
    endOfStream: (core) => controller(core).endOfStream(),
    destroyController(core) {
      controllers.get(core)?.close();
      controllers.delete(core);
      buffers.delete(core);
    },
  };
}

export function offerMediaOutput(module, element, api = globalThis) {
  if (!element || typeof element.addEventListener !== "function") {
    throw new TypeError("video must be a media element");
  }
  module.LuxMediaOutputs ??= createMediaOutputs(module, api);
  const host = element.getRootNode?.()?.host;
  const canvas = host?.videoElement === element ? host.canvasElement : undefined;
  offerFrameOutput(module, api, canvas, element);
  const options = {
    element,
    mediaSource: "auto",
    airplayAlternateSource: true,
    alternateSourceUrl: "",
    preferredOutputPath: outputPath.auto,
  };
  module.LuxMediaOutputs.offer(options);
  return options;
}

const outputPath = Object.freeze({ auto: 0, mse: 1, webcodecs: 2 });

const preferenceKeys = Object.freeze({
  "engine.output_path": (options, value) => {
    options.preferredOutputPath = outputPath[value];
  },
  "engine.mse.managed_media_source": (options, value) => {
    options.mediaSource = value;
  },
  "engine.mse.airplay_alternate_source.enabled": (options, value) => {
    options.airplayAlternateSource = value === true;
  },
});

export function applyMediaOutputSetting(options, key, value) {
  preferenceKeys[key]?.(options, value);
}

export function resolveSourceUrl(source, base) {
  if (typeof source !== "string" || source.trim() === "") {
    return source;
  }
  try {
    new URL(source);
    return source;
  } catch {
    try {
      return new URL(source, base).href;
    } catch {
      return source;
    }
  }
}

export function alternateSourceFor(source, base) {
  try {
    const url = new URL(source, base);
    return /\.m3u8$/i.test(url.pathname) ? url.href : "";
  } catch {
    return "";
  }
}
