import { AudioOutput } from "./audio_output.mjs";
import { CanvasPresenter } from "./canvas_presenter.mjs";

export const CodecSupport = Object.freeze({
  unsupported: 0,
  supported: 1,
  unknown: 2,
});

export const CodecFault = Object.freeze({
  notSupported: 0,
  decode: 1,
  reclaimed: 2,
  internal: 3,
});

export const FrameOutputOperation = Object.freeze({
  claim: 0,
  release: 1,
  closeFrame: 2,
  openFrames: 3,
  createCodec: 4,
  flush: 5,
  reset: 6,
  decodeQueueSize: 7,
  destroyCodec: 8,
  supportsCodec: 9,
  createCanvas: 10,
  startCanvas: 11,
  drawCanvas: 12,
  clearCanvas: 13,
  stopCanvas: 14,
  destroyCanvas: 15,
  createAudio: 16,
  openAudio: 17,
  resumeAudio: 18,
  discardAudio: 19,
  closeAudio: 20,
  destroyAudio: 21,
  writeAudio: 22,
  pauseAudio: 23,
  hasPendingAudioFrames: 24,
});

export const DecodeStatus = Object.freeze({
  ok: 0,
  invalidArgument: 1,
  failedPrecondition: 2,
  internal: 3,
});

export const StreamKind = Object.freeze({
  video: 0,
  audio: 1,
});

const hardwarePreferences = ["no-preference", "prefer-hardware", "prefer-software"];
const maximumFrameIdentifier = 0xffffffff;

function closeQuietly(resource) {
  try {
    resource?.close();
  } catch {
    return;
  }
}

export function kindName(kind) {
  return kind === StreamKind.video ? "video" : kind === StreamKind.audio ? "audio" : null;
}

export function mapCodecFault(error) {
  switch (error?.name) {
    case "NotSupportedError":
      return CodecFault.notSupported;
    case "EncodingError":
      return CodecFault.decode;
    case "QuotaExceededError":
      return CodecFault.reclaimed;
    default:
      return CodecFault.internal;
  }
}

export function mapDecodeStatus(error) {
  switch (error?.name) {
    case "DataError":
    case "TypeError":
      return DecodeStatus.invalidArgument;
    case "InvalidStateError":
      return DecodeStatus.failedPrecondition;
    default:
      return DecodeStatus.internal;
  }
}

export class FrameRegistry {
  #frames = new Map();
  #next = 1;

  add(frame) {
    while (this.#next === 0 || this.#frames.has(this.#next)) {
      this.#next = this.#next >= maximumFrameIdentifier ? 1 : this.#next + 1;
    }
    const id = this.#next;
    this.#frames.set(id, frame);
    this.#next = id >= maximumFrameIdentifier ? 1 : id + 1;
    return id;
  }

  get(id) {
    return this.#frames.get(id) ?? null;
  }

  close(id) {
    const frame = this.#frames.get(id);
    if (frame === undefined) {
      return false;
    }
    this.#frames.delete(id);
    closeQuietly(frame);
    return true;
  }

  closeAll() {
    for (const id of [...this.#frames.keys()]) {
      this.close(id);
    }
  }

  get openCount() {
    return this.#frames.size;
  }
}

export class CodecSupportRegistry {
  #api;
  #known = new Map();
  #session = null;

  constructor(api = globalThis) {
    this.#api = api;
  }

  attachSession(session) {
    this.#session = session;
  }

  record(kind, codec, supported) {
    const key = `${kind}:${codec}`;
    const previous = this.#known.get(key);
    this.#known.set(key, previous === true || supported === true);
  }

  lookup(kind, codec) {
    const name = kindName(kind);
    if (name === null || typeof codec !== "string" || codec === "") {
      return CodecSupport.unknown;
    }
    const decoder = name === "video" ? this.#api.VideoDecoder : this.#api.AudioDecoder;
    if (typeof decoder?.isConfigSupported !== "function") {
      return CodecSupport.unsupported;
    }
    const recorded = this.#known.get(`${name}:${codec}`);
    const cached = this.#session?.KnownWebCodecs?.(name, codec);
    if (recorded === true || cached === true) {
      return CodecSupport.supported;
    }
    return recorded === false || cached === false ? CodecSupport.unsupported : CodecSupport.unknown;
  }
}

function chunkConstructor(api, kind) {
  return kind === StreamKind.video ? api.EncodedVideoChunk : api.EncodedAudioChunk;
}

function decoderConstructor(api, kind) {
  return kind === StreamKind.video ? api.VideoDecoder : api.AudioDecoder;
}

export function hasWebCodecs(api) {
  return (typeof api.VideoDecoder === "function" && typeof api.EncodedVideoChunk === "function")
    || (typeof api.AudioDecoder === "function" && typeof api.EncodedAudioChunk === "function");
}

function buildConfiguration(kind, input) {
  if (typeof input?.codec !== "string" || input.codec === "") {
    return null;
  }
  const config = { codec: input.codec };
  if (input.description?.byteLength > 0) {
    config.description = input.description;
  }
  if (kind === StreamKind.video) {
    if (input.codedWidth > 0 && input.codedHeight > 0) {
      config.codedWidth = input.codedWidth;
      config.codedHeight = input.codedHeight;
    }
    if (input.displayWidth > 0 && input.displayHeight > 0
        && (input.displayWidth !== input.codedWidth || input.displayHeight !== input.codedHeight)) {
      config.displayAspectWidth = input.displayWidth;
      config.displayAspectHeight = input.displayHeight;
    }
    const preference = hardwarePreferences[input.hardwareAcceleration ?? 0];
    if (preference === undefined) {
      return null;
    }
    config.hardwareAcceleration = preference;
    return config;
  }
  if (!(input.sampleRate > 0) || !(input.channelCount > 0)) {
    return null;
  }
  config.sampleRate = input.sampleRate;
  config.numberOfChannels = input.channelCount;
  return config;
}

export class CodecController {
  #kind;
  #api;
  #sink;
  #registry;
  #support;
  #memory;
  #closed = false;
  #configuration = 0;
  #state = "unconfigured";
  #decoder = null;
  #held = [];
  #flushRequested = false;

  constructor({ kind, sink, registry, support, memory = null, api = globalThis }) {
    if (kindName(kind) === null) {
      throw new TypeError("Unknown codec kind");
    }
    this.#kind = kind;
    this.#sink = sink;
    this.#registry = registry;
    this.#support = support;
    this.#memory = memory;
    this.#api = api;
  }

  get state() {
    return this.#state;
  }

  get decodeQueueSize() {
    return this.#held.length + (this.#decoder?.decodeQueueSize ?? 0);
  }

  configure(input) {
    const Decoder = decoderConstructor(this.#api, this.#kind);
    const config = buildConfiguration(this.#kind, input);
    if (this.#closed || typeof Decoder?.isConfigSupported !== "function" || config === null) {
      return 0;
    }
    this.#discard();
    const number = this.#configuration;
    this.#state = "probing";
    new Promise((resolve) => resolve(Decoder.isConfigSupported(config))).then(
      (result) => this.#probed(number, Decoder, config, result),
      (error) => this.#probeFailed(number, error),
    );
    return number;
  }

  decode({ timestampUs, durationUs = null, key, data }) {
    if (this.#closed || (this.#state !== "probing" && this.#state !== "configured")) {
      return DecodeStatus.failedPrecondition;
    }
    const Chunk = chunkConstructor(this.#api, this.#kind);
    let chunk;
    try {
      const init = { type: key ? "key" : "delta", timestamp: timestampUs, data };
      if (durationUs !== null) {
        init.duration = durationUs;
      }
      chunk = new Chunk(init);
    } catch (error) {
      return mapDecodeStatus(error);
    }
    if (this.#state === "probing") {
      this.#held.push(chunk);
      return DecodeStatus.ok;
    }
    try {
      this.#decoder.decode(chunk);
    } catch (error) {
      return mapDecodeStatus(error);
    }
    return DecodeStatus.ok;
  }

  flush() {
    if (this.#closed) {
      return;
    }
    if (this.#state === "probing") {
      this.#flushRequested = true;
      return;
    }
    if (this.#state === "configured") {
      this.#startFlush(this.#configuration);
    }
  }

  reset() {
    if (!this.#closed) {
      this.#discard();
      this.#state = "unconfigured";
    }
  }

  close() {
    if (this.#closed) {
      return;
    }
    this.#discard();
    this.#closed = true;
    this.#state = "closed";
    this.#sink = null;
  }

  #discard() {
    const decoder = this.#decoder;
    this.#decoder = null;
    this.#held = [];
    this.#flushRequested = false;
    this.#configuration++;
    closeQuietly(decoder);
  }

  #current(number) {
    return !this.#closed && number === this.#configuration;
  }

  #defer(number, deliver, discard = null) {
    queueMicrotask(() => {
      if (!this.#current(number) || this.#sink === null) {
        discard?.();
        return;
      }
      deliver(this.#sink);
    });
  }

  #fail(number, fault, message) {
    if (!this.#current(number) || this.#state === "failed") {
      return;
    }
    this.#state = "failed";
    this.#discard();
    this.#defer(this.#configuration, (sink) => sink.fault(number, fault, String(message ?? "")));
  }

  #probed(number, Decoder, config, result) {
    if (!this.#current(number) || this.#state !== "probing") {
      return;
    }
    this.#support?.record(kindName(this.#kind), config.codec, result?.supported === true);
    if (result?.supported !== true) {
      this.#fail(number, CodecFault.notSupported, `${config.codec} is not supported`);
      return;
    }
    let decoder;
    try {
      decoder = new Decoder({
        output: (output) => this.#output(number, output),
        error: (error) => this.#fail(number, mapCodecFault(error), error?.message),
      });
      decoder.addEventListener("dequeue", () => this.#dequeued(number));
      decoder.configure(result.config ?? config);
    } catch (error) {
      closeQuietly(decoder);
      this.#fail(number, mapCodecFault(error), error?.message);
      return;
    }
    this.#decoder = decoder;
    this.#state = "configured";
    this.#defer(number, (sink) => sink.configured(number));
    const held = this.#held;
    this.#held = [];
    for (const chunk of held) {
      try {
        decoder.decode(chunk);
      } catch (error) {
        this.#fail(number, mapCodecFault(error), error?.message);
        return;
      }
    }
    if (this.#flushRequested) {
      this.#flushRequested = false;
      this.#startFlush(number);
    }
  }

  #probeFailed(number, error) {
    if (this.#current(number) && this.#state === "probing") {
      const fault = error?.name === "TypeError" ? CodecFault.notSupported : mapCodecFault(error);
      this.#fail(number, fault, error?.message);
    }
  }

  #startFlush(number) {
    this.#state = "flushing";
    const decoder = this.#decoder;
    let flushing;
    try {
      flushing = Promise.resolve(decoder.flush());
    } catch (error) {
      this.#fail(number, mapCodecFault(error), error?.message);
      return;
    }
    flushing.then(
      () => {
        if (this.#current(number) && this.#state === "flushing") {
          this.#state = "configured";
          this.#defer(number, (sink) => sink.flushed(number));
        }
      },
      (error) => this.#fail(number, mapCodecFault(error), error?.message),
    );
  }

  #dequeued(number) {
    if (this.#current(number)) {
      this.#defer(number, (sink) => sink.dequeue(number, this.decodeQueueSize));
    }
  }

  #output(number, output) {
    if (!this.#current(number) || this.#state === "failed" || this.#state === "probing") {
      closeQuietly(output);
      return;
    }
    if (this.#kind === StreamKind.video) {
      this.#videoOutput(number, output);
    } else {
      this.#audioOutput(number, output);
    }
  }

  #videoOutput(number, frame) {
    const id = this.#registry.add(frame);
    const info = {
      frame: id,
      timestampUs: frame.timestamp,
      durationUs: frame.duration ?? null,
      codedWidth: frame.codedWidth,
      codedHeight: frame.codedHeight,
      displayWidth: frame.displayWidth,
      displayHeight: frame.displayHeight,
    };
    this.#defer(
      number,
      (sink) => sink.videoFrame(number, info),
      () => this.#registry.close(id),
    );
  }

  #audioOutput(number, data) {
    const frames = data.numberOfFrames;
    const channels = data.numberOfChannels;
    if (!(frames > 0) || !(channels > 0) || this.#memory === null) {
      closeQuietly(data);
      return;
    }
    let allocation = null;
    try {
      allocation = this.#memory.allocateFloats(frames * channels);
      if (allocation === null || allocation.pointer === 0) {
        throw new Error("out of memory");
      }
      for (let plane = 0; plane < channels; plane++) {
        data.copyTo(allocation.floats.subarray(plane * frames, (plane + 1) * frames),
          { planeIndex: plane, format: "f32-planar" });
      }
    } catch (error) {
      if (allocation?.pointer) {
        this.#memory.release(allocation.pointer);
      }
      closeQuietly(data);
      this.#fail(number, CodecFault.internal, error?.message);
      return;
    }
    const info = {
      timestampUs: data.timestamp,
      frameCount: frames,
      sampleRate: data.sampleRate,
      channelCount: channels,
      pointer: allocation.pointer,
      planes: allocation.floats,
    };
    closeQuietly(data);
    const release = () => this.#memory.release(allocation.pointer);
    this.#defer(number, (sink) => {
      try {
        sink.audioData(number, info);
      } finally {
        release();
      }
    }, release);
  }
}

function withString(module, value, call) {
  const size = module.lengthBytesUTF8(value) + 1;
  const pointer = module._malloc(size);
  if (pointer === 0) {
    return call(0);
  }
  try {
    module.stringToUTF8(value, pointer, size);
    return call(pointer);
  } finally {
    module._free(pointer);
  }
}

const CodecEvent = Object.freeze({
  configured: 0,
  videoFrame: 1,
  audioData: 2,
  dequeue: 3,
  flushed: 4,
  fault: 5,
});

const CanvasEvent = Object.freeze({
  tick: 0,
  contextRestored: 1,
});

function createCodecSink(module, core) {
  const event = module._lux_web_codec_event;
  return {
    configured: (configuration) => event(core, CodecEvent.configured, configuration, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    videoFrame: (configuration, frame) => event(
      core, CodecEvent.videoFrame, configuration, frame.frame, frame.timestampUs,
      frame.durationUs === null ? 0 : 1, frame.durationUs ?? 0,
      frame.codedWidth, frame.codedHeight, frame.displayWidth, frame.displayHeight, 0),
    audioData: (configuration, data) => event(
      core, CodecEvent.audioData, configuration, data.timestampUs, data.frameCount,
      data.sampleRate, data.channelCount, 0, 0, 0, 0, data.pointer),
    dequeue: (configuration, size) => event(core, CodecEvent.dequeue, configuration, size, 0, 0, 0, 0, 0, 0, 0, 0),
    flushed: (configuration) => event(core, CodecEvent.flushed, configuration, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    fault: (configuration, fault, message) => withString(
      module, message,
      (pointer) => event(core, CodecEvent.fault, configuration, fault, 0, 0, 0, 0, 0, 0, 0, pointer)),
  };
}

export function moduleMemory(module) {
  return {
    allocateFloats(count) {
      const bytes = count * Float32Array.BYTES_PER_ELEMENT;
      if (!Number.isSafeInteger(bytes) || bytes <= 0 || bytes > 0x7fffffff) {
        return null;
      }
      const pointer = module._malloc(bytes);
      if (pointer === 0) {
        return null;
      }
      return { pointer, floats: new Float32Array(module.HEAPU8.buffer, pointer, count) };
    },
    release(pointer) {
      module._free(pointer);
    },
  };
}

export function createFrameOutputs(module, api = globalThis) {
  let nextOutput = 1;
  let pending = null;
  const outputs = new Map();
  const controllers = new Map();
  const presenters = new Map();
  const audioOutputs = new Map();
  const support = new CodecSupportRegistry(api);
  const memory = moduleMemory(module);
  const canUseAudio = typeof api.AudioContext === "function" && typeof api.AudioWorkletNode === "function";

  const canUseCanvas = (canvas) => typeof canvas?.getContext === "function"
    && typeof canvas.getBoundingClientRect === "function"
    && typeof canvas.addEventListener === "function"
    && typeof canvas.removeEventListener === "function"
    && typeof api.requestAnimationFrame === "function"
    && typeof api.cancelAnimationFrame === "function";

  const output = (id) => {
    const entry = outputs.get(id);
    if (!entry) {
      throw new Error("Unknown frame output");
    }
    return entry;
  };
  const controller = (core) => {
    const entry = controllers.get(core);
    if (!entry) {
      throw new Error("Unknown codec controller");
    }
    return entry;
  };

  const frameOutputs = {
    support,
    attachSession(session) {
      support.attachSession(session);
    },
    offerCanvas(canvas, video) {
      pending = { canvas, video };
    },
    discardCanvas() {
      pending = null;
    },
    claim() {
      const { canvas, video } = pending ?? {};
      pending = null;
      if (!hasWebCodecs(api)) {
        return 0;
      }
      const id = nextOutput++;
      outputs.set(id, { frames: new FrameRegistry(), canvas, video });
      return id;
    },
    release(id) {
      outputs.get(id)?.frames.closeAll();
      outputs.delete(id);
    },
    supportsCodec: (id, kind, codec) => {
      const { canvas } = output(id);
      if (kind === StreamKind.video && !canUseCanvas(canvas)) return CodecSupport.unsupported;
      if (kind === StreamKind.audio && !canUseAudio) return CodecSupport.unsupported;
      return support.lookup(kind, codec);
    },
    closeFrame(id, frame) {
      outputs.get(id)?.frames.close(frame >>> 0);
    },
    openFrames: (id) => outputs.get(id)?.frames.openCount ?? 0,
    createCodec(id, kind, core) {
      controllers.set(core, new CodecController({
        kind,
        sink: createCodecSink(module, core),
        registry: output(id).frames,
        support,
        memory,
        api,
      }));
    },
    configure(core, configuration) {
      return controller(core).configure(configuration);
    },
    configureRaw: (core, codec, description, descriptionSize, codedWidth, codedHeight,
      displayWidth, displayHeight, sampleRate, channelCount, hardwareAcceleration) => controller(core)
      .configure({
        codec: module.UTF8ToString(codec),
        description: module.HEAPU8.slice(description, description + descriptionSize),
        codedWidth,
        codedHeight,
        displayWidth,
        displayHeight,
        sampleRate,
        channelCount,
        hardwareAcceleration,
      }),
    decode: (core, chunk) => controller(core).decode(chunk),
    decodeRaw: (core, timestampUs, durationUs, key, data, size) => controller(core).decode({
      timestampUs,
      durationUs: Number.isNaN(durationUs) ? null : durationUs,
      key: key !== 0,
      data: module.HEAPU8.subarray(data, data + size),
    }),
    flush: (core) => controller(core).flush(),
    reset: (core) => controller(core).reset(),
    decodeQueueSize: (core) => controller(core).decodeQueueSize,
    closeCodec: (core) => controller(core).close(),
    destroyCodec(core) {
      controllers.get(core)?.close();
      controllers.delete(core);
    },
    createCanvas(id, core) {
      const entry = outputs.get(id);
      const canvas = entry?.canvas;
      const event = module._lux_web_canvas_event;
      if (!canUseCanvas(canvas) || typeof event !== "function" || presenters.has(core)) {
        return false;
      }
      presenters.set(core, new CanvasPresenter({
        canvas,
        video: entry.video,
        frameRegistry: entry.frames,
        onTick: (timestamp, interval) => event(core, CanvasEvent.tick, timestamp, interval),
        onRestored: () => event(core, CanvasEvent.contextRestored, 0, 0),
        requestAnimationFrame: api.requestAnimationFrame?.bind(api),
        cancelAnimationFrame: api.cancelAnimationFrame?.bind(api),
        ResizeObserver: api.ResizeObserver,
        devicePixelRatio: () => api.devicePixelRatio ?? 1,
      }));
      return true;
    },
    startCanvas: (core) => presenters.get(core)?.start() ?? false,
    drawCanvas: (core, frame, width, height) => presenters.get(core)?.draw(frame, width, height) ?? false,
    clearCanvas: (core) => presenters.get(core)?.clear(),
    stopCanvas: (core) => presenters.get(core)?.stop(),
    createAudio(id, core) {
      const demand = module._lux_web_audio_demand;
      const state = module._lux_web_audio_state;
      if (!outputs.has(id) || audioOutputs.has(core)
          || !canUseAudio
          || typeof demand !== "function" || typeof state !== "function") return false;
      audioOutputs.set(core, new AudioOutput({
        api,
        onDemand: ({ epoch, framesWanted, framesQueued, contextTime, baseLatency, outputLatency }) =>
          demand(core, epoch, framesWanted, framesQueued, contextTime, baseLatency, outputLatency),
        onState: (value, message) => withString(module, message, (pointer) => state(core, value, pointer)),
      }));
      return true;
    },
    openAudio: (core, rate, channels, epoch) => audioOutputs.get(core)?.open(rate, channels, epoch) ?? false,
    resumeAudio: (core) => audioOutputs.get(core)?.resume() ?? false,
    pauseAudio: (core) => audioOutputs.get(core)?.pause(),
    hasPendingAudioFrames: (core) => audioOutputs.get(core)?.hasPendingFrames ?? false,
    discardAudio: (core, epoch) => audioOutputs.get(core)?.discard(epoch),
    closeAudio: (core) => audioOutputs.get(core)?.close(),
    destroyAudio(core) {
      const audio = audioOutputs.get(core);
      audioOutputs.delete(core);
      audio?.close();
    },
    audioContextTime: (core) => audioOutputs.get(core)?.contextTime ?? 0,
    writeAudio(core, epoch, data, length) {
      const audio = audioOutputs.get(core);
      return audio?.write(epoch, new Float32Array(module.HEAPU8.buffer, data, length)) ?? false;
    },
    destroyCanvas(core) {
      const presenter = presenters.get(core);
      presenters.delete(core);
      presenter?.stop();
    },
  };
  const operations = {
    [FrameOutputOperation.claim]: () => frameOutputs.claim(),
    [FrameOutputOperation.release]: (a) => frameOutputs.release(a),
    [FrameOutputOperation.closeFrame]: (a, b) => frameOutputs.closeFrame(a, b),
    [FrameOutputOperation.openFrames]: (a) => frameOutputs.openFrames(a),
    [FrameOutputOperation.createCodec]: (a, b, c) => frameOutputs.createCodec(a, b, c),
    [FrameOutputOperation.flush]: (a) => frameOutputs.flush(a),
    [FrameOutputOperation.reset]: (a) => frameOutputs.reset(a),
    [FrameOutputOperation.decodeQueueSize]: (a) => frameOutputs.decodeQueueSize(a),
    [FrameOutputOperation.destroyCodec]: (a) => frameOutputs.destroyCodec(a),
    [FrameOutputOperation.supportsCodec]: (a, b, c) => frameOutputs.supportsCodec(a, b, module.UTF8ToString(c)),
    [FrameOutputOperation.createCanvas]: (a, b) => frameOutputs.createCanvas(a >>> 0, b >>> 0),
    [FrameOutputOperation.startCanvas]: (a) => frameOutputs.startCanvas(a >>> 0),
    [FrameOutputOperation.drawCanvas]: (a, b, c, d) => frameOutputs.drawCanvas(a >>> 0, b >>> 0, c, d),
    [FrameOutputOperation.clearCanvas]: (a) => frameOutputs.clearCanvas(a >>> 0),
    [FrameOutputOperation.stopCanvas]: (a) => frameOutputs.stopCanvas(a >>> 0),
    [FrameOutputOperation.destroyCanvas]: (a) => frameOutputs.destroyCanvas(a >>> 0),
    [FrameOutputOperation.createAudio]: (a, b) => frameOutputs.createAudio(a >>> 0, b >>> 0),
    [FrameOutputOperation.openAudio]: (a, b, c, d) => frameOutputs.openAudio(a >>> 0, b, c, d >>> 0),
    [FrameOutputOperation.resumeAudio]: (a) => frameOutputs.resumeAudio(a >>> 0),
    [FrameOutputOperation.pauseAudio]: (a) => frameOutputs.pauseAudio(a >>> 0),
    [FrameOutputOperation.hasPendingAudioFrames]: (a) => frameOutputs.hasPendingAudioFrames(a >>> 0),
    [FrameOutputOperation.discardAudio]: (a, b) => frameOutputs.discardAudio(a >>> 0, b >>> 0),
    [FrameOutputOperation.closeAudio]: (a) => frameOutputs.closeAudio(a >>> 0),
    [FrameOutputOperation.destroyAudio]: (a) => frameOutputs.destroyAudio(a >>> 0),
    [FrameOutputOperation.writeAudio]: (a, b, c, d) => frameOutputs.writeAudio(a >>> 0, b >>> 0, c >>> 0, d >>> 0),
  };
  frameOutputs.invoke = (operation, a, b, c, d) => operations[operation]?.(a, b, c, d) ?? 0;
  return frameOutputs;
}

export function offerFrameOutput(module, api = globalThis, canvas, video) {
  module.LuxFrameOutputs ??= createFrameOutputs(module, api);
  if (canvas !== undefined) module.LuxFrameOutputs.offerCanvas(canvas, video);
  return module.LuxFrameOutputs;
}
