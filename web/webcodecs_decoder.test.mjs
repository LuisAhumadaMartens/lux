import assert from "node:assert/strict";
import { offerMediaOutput } from "./media_output.mjs";
import { test } from "node:test";
import {
  CodecController,
  CodecFault,
  CodecSupport,
  CodecSupportRegistry,
  DecodeStatus,
  FrameOutputOperation,
  FrameRegistry,
  StreamKind,
  createFrameOutputs,
  mapCodecFault,
  mapDecodeStatus,
  offerFrameOutput,
} from "./webcodecs_decoder.mjs";

const settle = async () => {
  for (let turn = 0; turn < 6; turn++) {
    await Promise.resolve();
  }
};

class FakeFrame {
  closes = 0;

  constructor(timestamp, duration = 33333) {
    this.timestamp = timestamp;
    this.duration = duration;
    this.codedWidth = 1920;
    this.codedHeight = 1088;
    this.displayWidth = 1920;
    this.displayHeight = 1080;
  }

  close() {
    this.closes++;
  }
}

class FakeAudioData {
  closes = 0;

  constructor({ timestamp = 0, frames = 4, channels = 2, sampleRate = 48000, fail = false } = {}) {
    this.timestamp = timestamp;
    this.numberOfFrames = frames;
    this.numberOfChannels = channels;
    this.sampleRate = sampleRate;
    this.fail = fail;
    this.copies = [];
  }

  copyTo(destination, options) {
    if (this.fail) {
      throw new DOMException("detached", "InvalidStateError");
    }
    this.copies.push(options);
    destination.fill((options.planeIndex + 1) * 10);
  }

  close() {
    this.closes++;
  }
}

function fakeCodec(kind) {
  const created = [];
  const probes = [];
  const state = { supported: true, probeError: null, probeResolvers: [], deferProbe: false };

  class Decoder {
    static isConfigSupported(config) {
      probes.push(config);
      if (state.probeError) {
        return Promise.reject(state.probeError);
      }
      if (state.deferProbe) {
        return new Promise((resolve) => state.probeResolvers.push(resolve));
      }
      return Promise.resolve({ supported: state.supported, config });
    }

    constructor(init) {
      this.init = init;
      this.configured = null;
      this.decoded = [];
      this.closed = false;
      this.flushes = 0;
      this.decodeQueueSize = 0;
      this.listeners = [];
      this.decodeError = null;
      this.configureError = null;
      this.flushResult = null;
      this.synchronousOutput = null;
      created.push(this);
    }

    addEventListener(type, listener) {
      this.listeners.push([type, listener]);
    }

    dequeue() {
      this.listeners.filter(([type]) => type === "dequeue").forEach(([, listener]) => listener());
    }

    configure(config) {
      if (this.configureError) {
        throw this.configureError;
      }
      this.configured = config;
    }

    decode(chunk) {
      if (this.decodeError) {
        throw this.decodeError;
      }
      this.decoded.push(chunk);
      this.decodeQueueSize++;
      if (this.synchronousOutput) {
        this.init.output(this.synchronousOutput(chunk));
      }
    }

    flush() {
      this.flushes++;
      return this.flushResult ?? Promise.resolve();
    }

    close() {
      if (this.closed) {
        throw new DOMException("closed", "InvalidStateError");
      }
      this.closed = true;
    }
  }

  class Chunk {
    constructor(init) {
      if (init.timestamp < 0) {
        throw new TypeError("negative timestamp");
      }
      Object.assign(this, init);
    }
  }

  const api = kind === StreamKind.video
    ? { VideoDecoder: Decoder, EncodedVideoChunk: Chunk }
    : { AudioDecoder: Decoder, EncodedAudioChunk: Chunk };
  return { api, created, probes, state, Decoder };
}

function offerTestCanvas(outputs, api) {
  api.requestAnimationFrame = () => 1;
  api.cancelAnimationFrame = () => {};
  const canvas = new EventTarget();
  canvas.getContext = () => null;
  canvas.getBoundingClientRect = () => ({ width: 320, height: 180 });
  outputs.offerCanvas(canvas);
}

function recordingSink() {
  const events = [];
  return {
    events,
    configured: (configuration) => events.push(["configured", configuration]),
    videoFrame: (configuration, frame) => events.push(["videoFrame", configuration, frame]),
    audioData: (configuration, data) => events.push([
      "audioData", configuration, { ...data, planes: Array.from(data.planes) }]),
    dequeue: (configuration, size) => events.push(["dequeue", configuration, size]),
    flushed: (configuration) => events.push(["flushed", configuration]),
    fault: (configuration, fault, message) => events.push(["fault", configuration, fault, message]),
  };
}

function fakeMemory() {
  const live = new Map();
  let next = 64;
  return {
    live,
    allocateFloats(count) {
      const pointer = next;
      next += count * 4;
      const floats = new Float32Array(count);
      live.set(pointer, floats);
      return { pointer, floats };
    },
    release(pointer) {
      live.delete(pointer);
    },
  };
}

function videoRig(overrides = {}) {
  const codec = fakeCodec(StreamKind.video);
  const registry = new FrameRegistry();
  const sink = recordingSink();
  const controller = new CodecController({
    kind: StreamKind.video,
    sink,
    registry,
    support: null,
    api: codec.api,
    ...overrides,
  });
  return { ...codec, registry, sink, controller };
}

const h264 = {
  codec: "avc1.64001f",
  description: new Uint8Array([1, 2, 3]),
  codedWidth: 1920,
  codedHeight: 1088,
  displayWidth: 1920,
  displayHeight: 1080,
  hardwareAcceleration: 0,
};

const keyChunk = (timestampUs, extra = {}) => ({
  timestampUs,
  durationUs: 33333,
  key: true,
  data: new Uint8Array([timestampUs & 0xff]),
  ...extra,
});

test("configure probes before it constructs a decoder and numbers each configuration", async () => {
  const rig = videoRig();
  const first = rig.controller.configure(h264);
  assert.equal(first, 1);
  assert.equal(rig.controller.state, "probing");
  assert.equal(rig.created.length, 0);
  await settle();
  assert.equal(rig.probes.length, 1);
  assert.equal(rig.created.length, 1);
  assert.equal(rig.controller.state, "configured");
  assert.deepEqual(rig.created[0].configured, {
    codec: "avc1.64001f",
    description: h264.description,
    codedWidth: 1920,
    codedHeight: 1088,
    displayAspectWidth: 1920,
    displayAspectHeight: 1080,
    hardwareAcceleration: "no-preference",
  });
  assert.deepEqual(rig.sink.events, [["configured", 1]]);
  assert.equal(rig.controller.configure(h264), 2);
});

test("configuration carries the display aspect and each hardware preference", async () => {
  const rig = videoRig();
  rig.controller.configure({ ...h264, displayWidth: 1440, hardwareAcceleration: 1 });
  rig.controller.configure({ ...h264, displayWidth: 1440, hardwareAcceleration: 2 });
  await settle();
  assert.deepEqual(rig.probes.map((config) => config.hardwareAcceleration), [
    "prefer-hardware", "prefer-software"]);
  assert.equal(rig.probes[0].displayAspectWidth, 1440);
  assert.equal(rig.probes[0].displayAspectHeight, 1080);
  assert.equal(rig.created.length, 1);
});

test("a configuration without a codec, or with an unknown preference, is refused with number zero", () => {
  const rig = videoRig();
  assert.equal(rig.controller.configure({ ...h264, codec: "" }), 0);
  assert.equal(rig.controller.configure({ ...h264, hardwareAcceleration: 7 }), 0);
  assert.equal(rig.probes.length, 0);
  const audio = fakeCodec(StreamKind.audio);
  const controller = new CodecController({
    kind: StreamKind.audio, sink: recordingSink(), registry: new FrameRegistry(), api: audio.api,
  });
  assert.equal(controller.configure({ codec: "opus", sampleRate: 0, channelCount: 2 }), 0);
  assert.equal(controller.configure({ codec: "opus", sampleRate: 48000, channelCount: 0 }), 0);
});

test("an unsupported probe reports kNotSupported and never constructs a decoder", async () => {
  const rig = videoRig();
  rig.state.supported = false;
  const number = rig.controller.configure(h264);
  await settle();
  assert.equal(rig.created.length, 0);
  assert.equal(rig.controller.state, "failed");
  assert.deepEqual(rig.sink.events, [
    ["fault", number, CodecFault.notSupported, "avc1.64001f is not supported"]]);
});

test("a probe that rejects maps its error", async () => {
  const rig = videoRig();
  rig.state.probeError = new TypeError("bad configuration");
  rig.controller.configure(h264);
  await settle();
  assert.equal(rig.sink.events[0][2], CodecFault.notSupported);
  const other = videoRig();
  other.state.probeError = new DOMException("quota", "QuotaExceededError");
  other.controller.configure(h264);
  await settle();
  assert.equal(other.sink.events[0][2], CodecFault.reclaimed);
});

test("a decoder that throws while it is configured is a fault of the current configuration", async () => {
  const rig = videoRig();
  const configure = rig.Decoder.prototype.configure;
  rig.Decoder.prototype.configure = () => {
    throw new DOMException("no", "NotSupportedError");
  };
  const number = rig.controller.configure(h264);
  await settle();
  rig.Decoder.prototype.configure = configure;
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.notSupported, "no"]]);
  assert.equal(rig.created[0].closed, true);
});

test("chunks are held while the probe runs and decoded in order once it answers", async () => {
  const rig = videoRig();
  rig.state.deferProbe = true;
  rig.controller.configure(h264);
  assert.equal(rig.controller.decode(keyChunk(1000)), DecodeStatus.ok);
  assert.equal(rig.controller.decode(keyChunk(2000, { key: false })), DecodeStatus.ok);
  assert.equal(rig.controller.decodeQueueSize, 2);
  assert.equal(rig.created.length, 0);
  rig.state.probeResolvers[0]({ supported: true });
  await settle();
  assert.deepEqual(rig.created[0].decoded.map((chunk) => [chunk.timestamp, chunk.type]), [
    [1000, "key"], [2000, "delta"]]);
  assert.equal(rig.created[0].decoded[0].duration, 33333);
  assert.equal(rig.controller.state, "configured");
});

test("a reset during a probe drops the held chunks and the late answer", async () => {
  const rig = videoRig();
  rig.state.deferProbe = true;
  rig.controller.configure(h264);
  rig.controller.decode(keyChunk(1000));
  rig.controller.decode(keyChunk(2000));
  rig.controller.reset();
  assert.equal(rig.controller.state, "unconfigured");
  assert.equal(rig.controller.decodeQueueSize, 0);
  rig.state.probeResolvers[0]({ supported: true });
  await settle();
  assert.equal(rig.created.length, 0);
  assert.deepEqual(rig.sink.events, []);
  assert.equal(rig.controller.decode(keyChunk(3000)), DecodeStatus.failedPrecondition);
});

test("a second configure during a probe supersedes the first", async () => {
  const rig = videoRig();
  rig.state.deferProbe = true;
  const first = rig.controller.configure(h264);
  rig.controller.decode(keyChunk(1000));
  const second = rig.controller.configure({ ...h264, codec: "avc1.640028" });
  assert.equal(second, first + 1);
  rig.state.probeResolvers[0]({ supported: true });
  rig.state.probeResolvers[1]({ supported: true });
  await settle();
  assert.equal(rig.created.length, 1);
  assert.equal(rig.created[0].configured.codec, "avc1.640028");
  assert.equal(rig.created[0].decoded.length, 0);
  assert.deepEqual(rig.sink.events, [["configured", second]]);
});

test("outputs of an old configuration are closed and never reported", async () => {
  const rig = videoRig();
  const first = rig.controller.configure(h264);
  await settle();
  const old = rig.created[0];
  rig.controller.reset();
  assert.equal(old.closed, true);
  const second = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  const frame = new FakeFrame(1000);
  old.init.output(frame);
  await settle();
  assert.equal(frame.closes, 1);
  assert.equal(rig.registry.openCount, 0);
  assert.deepEqual(rig.sink.events, []);
  assert.notEqual(first, second);
});

test("an output delivered after the old configuration was replaced is closed in the same turn", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  const decoder = rig.created[0];
  const fresh = new FakeFrame(1000);
  decoder.init.output(fresh);
  assert.equal(rig.registry.openCount, 1);
  rig.controller.reset();
  await settle();
  assert.equal(rig.registry.openCount, 0);
  assert.equal(fresh.closes, 1);
  assert.equal(rig.sink.events.some(([name]) => name === "videoFrame"), false);
});

test("outputs after close are closed and the sink is silent", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  const decoder = rig.created[0];
  rig.sink.events.length = 0;
  rig.controller.close();
  const late = new FakeFrame(1000);
  decoder.init.output(late);
  assert.equal(late.closes, 1);
  assert.equal(rig.controller.state, "closed");
  assert.equal(rig.controller.configure(h264), 0);
  assert.equal(rig.controller.decode(keyChunk(1)), DecodeStatus.failedPrecondition);
  await settle();
  assert.deepEqual(rig.sink.events, []);
});

test("a current video output is registered by identifier and reported with its geometry", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  const frame = new FakeFrame(41667);
  rig.created[0].init.output(frame);
  assert.equal(rig.registry.openCount, 1);
  await settle();
  const [[name, configuration, info]] = rig.sink.events;
  assert.equal(name, "videoFrame");
  assert.equal(configuration, number);
  assert.equal(info.timestampUs, 41667);
  assert.equal(info.durationUs, 33333);
  assert.equal(info.codedHeight, 1088);
  assert.equal(info.displayHeight, 1080);
  assert.equal(rig.registry.get(info.frame), frame);
  assert.equal(rig.registry.close(info.frame), true);
  assert.equal(rig.registry.close(info.frame), false);
  assert.equal(frame.closes, 1);
  assert.equal(rig.registry.openCount, 0);
});

test("an output without a duration reports none", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  const frame = new FakeFrame(0);
  frame.duration = null;
  rig.created[0].init.output(frame);
  await settle();
  assert.equal(rig.sink.events[0][2].durationUs, null);
});

test("no callback runs synchronously inside a call from the module", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  rig.created[0].synchronousOutput = (chunk) => new FakeFrame(chunk.timestamp);
  assert.equal(rig.controller.decode(keyChunk(1000)), DecodeStatus.ok);
  assert.deepEqual(rig.sink.events, []);
  rig.created[0].dequeue();
  rig.controller.flush();
  assert.deepEqual(rig.sink.events, []);
  await settle();
  assert.deepEqual(rig.sink.events.map(([name]) => name).sort(), ["dequeue", "flushed", "videoFrame"]);
});

test("a fault raised by the browser is deferred and carries its number", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  rig.created[0].init.error(new DOMException("bad data", "EncodingError"));
  assert.deepEqual(rig.sink.events, []);
  await settle();
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.decode, "bad data"]]);
  assert.equal(rig.controller.state, "failed");
  assert.equal(rig.created[0].closed, true);
  rig.created[0].init.error(new Error("again"));
  await settle();
  assert.equal(rig.sink.events.length, 1);
});

test("a fault of an old configuration is dropped", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  const old = rig.created[0];
  rig.controller.reset();
  rig.sink.events.length = 0;
  old.init.error(new DOMException("late", "EncodingError"));
  await settle();
  assert.deepEqual(rig.sink.events, []);
});

test("a fault discards already queued output and dequeue callbacks", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  const frame = new FakeFrame(1000);
  const decoder = rig.created[0];
  decoder.init.output(frame);
  decoder.dequeue();
  decoder.init.error(new DOMException("failed", "EncodingError"));
  await settle();
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.decode, "failed"]]);
  assert.equal(frame.closes, 1);
  assert.equal(rig.registry.openCount, 0);
});

test("a rejected held chunk faults before configuration is reported", async () => {
  const rig = videoRig();
  rig.Decoder.prototype.decode = () => { throw new DOMException("failed", "EncodingError"); };
  const number = rig.controller.configure(h264);
  assert.equal(rig.controller.decode(keyChunk(1000)), DecodeStatus.ok);
  await settle();
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.decode, "failed"]]);
});

test("a failed controller recovers through reset and configure", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  rig.created[0].init.error(new Error("boom"));
  await settle();
  rig.controller.reset();
  const number = rig.controller.configure(h264);
  await settle();
  assert.equal(rig.controller.state, "configured");
  assert.deepEqual(rig.sink.events.at(-1), ["configured", number]);
});

test("the fault mapping follows the error name", () => {
  assert.equal(mapCodecFault({ name: "NotSupportedError" }), CodecFault.notSupported);
  assert.equal(mapCodecFault({ name: "EncodingError" }), CodecFault.decode);
  assert.equal(mapCodecFault({ name: "QuotaExceededError" }), CodecFault.reclaimed);
  assert.equal(mapCodecFault({ name: "AbortError" }), CodecFault.internal);
  assert.equal(mapCodecFault(undefined), CodecFault.internal);
  assert.equal(mapDecodeStatus({ name: "DataError" }), DecodeStatus.invalidArgument);
  assert.equal(mapDecodeStatus({ name: "TypeError" }), DecodeStatus.invalidArgument);
  assert.equal(mapDecodeStatus({ name: "InvalidStateError" }), DecodeStatus.failedPrecondition);
  assert.equal(mapDecodeStatus(null), DecodeStatus.internal);
});

test("decode reports what the browser rejected", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  assert.equal(rig.controller.decode(keyChunk(-1)), DecodeStatus.invalidArgument);
  rig.created[0].decodeError = new DOMException("key frame required", "DataError");
  assert.equal(rig.controller.decode(keyChunk(1, { key: false })), DecodeStatus.invalidArgument);
  rig.created[0].decodeError = new DOMException("closed", "InvalidStateError");
  assert.equal(rig.controller.decode(keyChunk(1)), DecodeStatus.failedPrecondition);
  rig.created[0].decodeError = new Error("other");
  assert.equal(rig.controller.decode(keyChunk(1)), DecodeStatus.internal);
});

test("a chunk without a duration is built without one", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  rig.controller.decode({ timestampUs: 5, durationUs: null, key: true, data: new Uint8Array(1) });
  assert.equal("duration" in rig.created[0].decoded[0], false);
});

test("dequeue is forwarded with the queue size including held chunks", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  rig.controller.decode(keyChunk(1));
  rig.controller.decode(keyChunk(2));
  rig.created[0].decodeQueueSize = 1;
  rig.created[0].dequeue();
  await settle();
  assert.deepEqual(rig.sink.events, [["dequeue", number, 1]]);
});

test("flush resolution is reported once and the controller returns to configured", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  let resolve;
  rig.created[0].flushResult = new Promise((done) => {
    resolve = done;
  });
  rig.controller.flush();
  assert.equal(rig.controller.state, "flushing");
  assert.equal(rig.controller.decode(keyChunk(1)), DecodeStatus.failedPrecondition);
  resolve();
  await settle();
  assert.deepEqual(rig.sink.events, [["flushed", number]]);
  assert.equal(rig.controller.state, "configured");
});

test("a reset during a flush never reports it", async () => {
  const rig = videoRig();
  rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  let resolve;
  rig.created[0].flushResult = new Promise((done) => {
    resolve = done;
  });
  rig.controller.flush();
  rig.controller.reset();
  resolve();
  await settle();
  assert.deepEqual(rig.sink.events, []);
});

test("a flush that rejects is a fault", async () => {
  const rig = videoRig();
  const number = rig.controller.configure(h264);
  await settle();
  rig.sink.events.length = 0;
  rig.created[0].flushResult = Promise.reject(new DOMException("aborted", "EncodingError"));
  rig.controller.flush();
  await settle();
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.decode, "aborted"]]);
});

test("a flush requested during the probe starts after the held chunks are decoded", async () => {
  const rig = videoRig();
  rig.state.deferProbe = true;
  const number = rig.controller.configure(h264);
  rig.controller.decode(keyChunk(1000));
  rig.controller.flush();
  rig.state.probeResolvers[0]({ supported: true });
  await settle();
  assert.equal(rig.created[0].decoded.length, 1);
  assert.equal(rig.created[0].flushes, 1);
  assert.deepEqual(rig.sink.events, [["configured", number], ["flushed", number]]);
});

test("a flush with nothing configured does nothing", async () => {
  const rig = videoRig();
  rig.controller.flush();
  await settle();
  assert.deepEqual(rig.sink.events, []);
});

test("the probe result is recorded for later synchronous answers", async () => {
  const support = new CodecSupportRegistry(fakeCodec(StreamKind.video).api);
  const rig = videoRig({ support });
  rig.controller.configure(h264);
  await settle();
  assert.equal(support.lookup(StreamKind.video, "avc1.64001f"), CodecSupport.supported);
});

function audioRig(overrides = {}) {
  const codec = fakeCodec(StreamKind.audio);
  const registry = new FrameRegistry();
  const sink = recordingSink();
  const memory = fakeMemory();
  const controller = new CodecController({
    kind: StreamKind.audio, sink, registry, memory, support: null, api: codec.api, ...overrides,
  });
  return { ...codec, registry, sink, memory, controller };
}

const opus = { codec: "opus", description: new Uint8Array(0), sampleRate: 48000, channelCount: 2 };

test("an audio configuration carries the rate and channel count and no empty description", async () => {
  const rig = audioRig();
  rig.controller.configure(opus);
  await settle();
  assert.deepEqual(rig.created[0].configured, { codec: "opus", sampleRate: 48000, numberOfChannels: 2 });
});

test("audio is copied as float planes into module memory, closed at once and released after delivery", async () => {
  const rig = audioRig();
  const number = rig.controller.configure(opus);
  await settle();
  rig.sink.events.length = 0;
  const data = new FakeAudioData({ timestamp: 1000, frames: 3, channels: 2 });
  rig.created[0].init.output(data);
  assert.equal(data.closes, 1);
  assert.deepEqual(data.copies, [
    { planeIndex: 0, format: "f32-planar" }, { planeIndex: 1, format: "f32-planar" }]);
  assert.equal(rig.memory.live.size, 1);
  await settle();
  const [[name, configuration, info]] = rig.sink.events;
  assert.equal(name, "audioData");
  assert.equal(configuration, number);
  assert.deepEqual(info.planes, [10, 10, 10, 20, 20, 20]);
  assert.equal(info.frameCount, 3);
  assert.equal(info.sampleRate, 48000);
  assert.equal(info.channelCount, 2);
  assert.equal(info.timestampUs, 1000);
  assert.equal(rig.memory.live.size, 0);
});

test("audio of an old configuration is closed and its memory released without a report", async () => {
  const rig = audioRig();
  rig.controller.configure(opus);
  await settle();
  rig.sink.events.length = 0;
  const data = new FakeAudioData();
  rig.created[0].init.output(data);
  rig.controller.reset();
  await settle();
  assert.equal(rig.memory.live.size, 0);
  assert.deepEqual(rig.sink.events, []);
  const stale = new FakeAudioData();
  rig.created[0].init.output(stale);
  assert.equal(stale.closes, 1);
  assert.equal(rig.memory.live.size, 0);
});

test("an audio copy that fails closes the data, releases memory and faults", async () => {
  const rig = audioRig();
  const number = rig.controller.configure(opus);
  await settle();
  rig.sink.events.length = 0;
  const data = new FakeAudioData({ fail: true });
  rig.created[0].init.output(data);
  assert.equal(data.closes, 1);
  assert.equal(rig.memory.live.size, 0);
  await settle();
  assert.deepEqual(rig.sink.events, [["fault", number, CodecFault.internal, "detached"]]);
});

test("an empty audio output is closed and dropped", async () => {
  const rig = audioRig();
  rig.controller.configure(opus);
  await settle();
  rig.sink.events.length = 0;
  const data = new FakeAudioData({ frames: 0 });
  rig.created[0].init.output(data);
  await settle();
  assert.equal(data.closes, 1);
  assert.deepEqual(rig.sink.events, []);
});

test("an allocation failure closes the audio data and faults", async () => {
  const rig = audioRig({ memory: { allocateFloats: () => null, release() {} } });
  rig.controller.configure(opus);
  await settle();
  rig.sink.events.length = 0;
  const data = new FakeAudioData();
  rig.created[0].init.output(data);
  await settle();
  assert.equal(data.closes, 1);
  assert.equal(rig.sink.events[0][0], "fault");
});

test("the frame registry names frames uniquely and skips identifiers in use", () => {
  const registry = new FrameRegistry();
  const frames = [new FakeFrame(0), new FakeFrame(1), new FakeFrame(2)];
  const ids = frames.map((frame) => registry.add(frame));
  assert.deepEqual(ids, [1, 2, 3]);
  registry.close(2);
  assert.equal(registry.openCount, 2);
  assert.equal(registry.add(new FakeFrame(3)), 4);
  assert.equal(registry.get(2), null);
  registry.closeAll();
  assert.equal(registry.openCount, 0);
  assert.deepEqual(frames.map((frame) => frame.closes), [1, 1, 1]);
});

test("closing a frame whose close throws still removes it", () => {
  const registry = new FrameRegistry();
  const frame = new FakeFrame(0);
  frame.close = () => {
    throw new Error("already closed");
  };
  const id = registry.add(frame);
  assert.equal(registry.close(id), true);
  assert.equal(registry.openCount, 0);
});

test("codec support answers unknown until a probe was recorded and unsupported without WebCodecs", () => {
  const { api } = fakeCodec(StreamKind.video);
  const support = new CodecSupportRegistry(api);
  assert.equal(support.lookup(StreamKind.video, "vp09.00.10.08"), CodecSupport.unknown);
  assert.equal(support.lookup(StreamKind.video, ""), CodecSupport.unknown);
  assert.equal(support.lookup(7, "vp09.00.10.08"), CodecSupport.unknown);
  assert.equal(support.lookup(StreamKind.audio, "opus"), CodecSupport.unsupported);
  support.record("video", "vp09.00.10.08", false);
  assert.equal(support.lookup(StreamKind.video, "vp09.00.10.08"), CodecSupport.unsupported);
  support.record("video", "vp09.00.10.08", true);
  support.record("video", "vp09.00.10.08", false);
  assert.equal(support.lookup(StreamKind.video, "vp09.00.10.08"), CodecSupport.supported);
});

test("codec support falls back to the capability session cache", () => {
  const { api } = fakeCodec(StreamKind.video);
  const support = new CodecSupportRegistry(api);
  const known = new Map([["video:av01.0.04M.08", true], ["video:hev1.1.6.L93.B0", false]]);
  support.attachSession({ KnownWebCodecs: (type, codec) => known.get(`${type}:${codec}`) });
  support.record("video", "av01.0.04M.08", false);
  assert.equal(support.lookup(StreamKind.video, "av01.0.04M.08"), CodecSupport.supported);
  assert.equal(support.lookup(StreamKind.video, "hev1.1.6.L93.B0"), CodecSupport.unsupported);
  assert.equal(support.lookup(StreamKind.video, "avc1.64001f"), CodecSupport.unknown);
  support.record("video", "avc1.64001f", true);
  assert.equal(support.lookup(StreamKind.video, "avc1.64001f"), CodecSupport.supported);
});

function fakeModule() {
  const calls = [];
  const heap = new Uint8Array(4096);
  let next = 128;
  const record = (name) => (...args) => {
    calls.push([name, ...args]);
  };
  return {
    calls,
    HEAPU8: heap,
    lengthBytesUTF8: (value) => Buffer.byteLength(value),
    stringToUTF8(value, pointer) {
      heap.set(Buffer.from(`${value}\0`), pointer);
    },
    UTF8ToString: (pointer) => Buffer.from(heap.subarray(pointer, heap.indexOf(0, pointer))).toString(),
    _malloc(size) {
      const pointer = next;
      next += Math.ceil(size / 8) * 8;
      return pointer;
    },
    _free: record("free"),
    _lux_web_codec_event(core, event, configuration, a, b, c, d, e, f, g, h, payload) {
      switch (event) {
        case 0:
          calls.push(["configured", core, configuration]);
          break;
        case 1:
          calls.push(["video_frame", core, configuration, a, b, c, d, e, f, g, h]);
          break;
        case 2:
          calls.push(["audio_data", core, configuration, a, b, c, d, payload]);
          break;
        case 3:
          calls.push(["dequeue", core, configuration, a]);
          break;
        case 4:
          calls.push(["flushed", core, configuration]);
          break;
        default:
          calls.push(["fault", core, configuration, a,
            Buffer.from(heap.subarray(payload, heap.indexOf(0, payload))).toString()]);
      }
    },
  };
}

test("claim needs WebCodecs and each claim has its own frame registry", async () => {
  const bare = createFrameOutputs(fakeModule(), {});
  assert.equal(bare.claim(), 0);
  const codec = fakeCodec(StreamKind.video);
  const outputs = createFrameOutputs(fakeModule(), codec.api);
  offerTestCanvas(outputs, codec.api);
  const first = outputs.claim();
  offerTestCanvas(outputs, codec.api);
  const second = outputs.claim();
  assert.notEqual(first, 0);
  assert.notEqual(first, second);
  assert.equal(outputs.supportsCodec(first, StreamKind.video, "avc1.64001f"), CodecSupport.unknown);
  assert.throws(() => outputs.supportsCodec(99, StreamKind.video, "avc1.64001f"), /Unknown frame output/);
  outputs.createCodec(first, StreamKind.video, 4096);
  outputs.configure(4096, h264);
  await settle();
  assert.equal(outputs.supportsCodec(second, StreamKind.video, "avc1.64001f"), CodecSupport.supported);
  codec.created[0].init.output(new FakeFrame(0));
  assert.equal(outputs.openFrames(first), 1);
  assert.equal(outputs.openFrames(second), 0);
});

test("closing a frame by identifier lowers the open count, and release closes what is left", async () => {
  const codec = fakeCodec(StreamKind.video);
  const module = fakeModule();
  const outputs = createFrameOutputs(module, codec.api);
  const id = outputs.claim();
  outputs.createCodec(id, StreamKind.video, 8);
  outputs.configure(8, h264);
  await settle();
  const frames = [new FakeFrame(0), new FakeFrame(1), new FakeFrame(2)];
  frames.forEach((frame) => codec.created[0].init.output(frame));
  await settle();
  const identifiers = module.calls.filter(([name]) => name === "video_frame").map((call) => call[3]);
  assert.equal(identifiers.length, 3);
  assert.equal(outputs.openFrames(id), 3);
  outputs.closeFrame(id, identifiers[0]);
  outputs.closeFrame(id, identifiers[0]);
  assert.equal(outputs.openFrames(id), 2);
  assert.deepEqual(frames.map((frame) => frame.closes), [1, 0, 0]);
  outputs.destroyCodec(8);
  outputs.release(id);
  assert.deepEqual(frames.map((frame) => frame.closes), [1, 1, 1]);
  assert.equal(outputs.openFrames(id), 0);
  outputs.closeFrame(id, 1);
});

test("the module bridge forwards every callback with its core and configuration", async () => {
  const codec = fakeCodec(StreamKind.video);
  const module = fakeModule();
  const outputs = createFrameOutputs(module, codec.api);
  const id = outputs.claim();
  outputs.createCodec(id, StreamKind.video, 24);
  const number = outputs.configure(24, h264);
  await settle();
  codec.created[0].init.output(new FakeFrame(7000, 100));
  codec.created[0].dequeue();
  await settle();
  codec.created[0].init.error(new DOMException("broken é", "EncodingError"));
  await settle();
  const names = module.calls.filter(([name]) => name !== "free").map(([name]) => name);
  assert.deepEqual(names, ["configured", "video_frame", "dequeue", "fault"]);
  assert.deepEqual(module.calls[0], ["configured", 24, number]);
  const frame = module.calls.find(([name]) => name === "video_frame");
  assert.deepEqual(frame.slice(1, 3), [24, number]);
  assert.deepEqual(frame.slice(4, 11), [7000, 1, 100, 1920, 1088, 1920, 1080]);
  assert.deepEqual(module.calls.find(([name]) => name === "fault"), [
    "fault", 24, number, CodecFault.decode, "broken é"]);
  assert.equal(module.calls.filter(([name]) => name === "free").length, 1);
});

test("the module bridge passes audio planes by pointer and frees them after the call", async () => {
  const codec = fakeCodec(StreamKind.audio);
  const module = fakeModule();
  const outputs = createFrameOutputs(module, codec.api);
  const id = outputs.claim();
  outputs.createCodec(id, StreamKind.audio, 40);
  outputs.configure(40, opus);
  await settle();
  module.calls.length = 0;
  codec.created[0].init.output(new FakeAudioData({ timestamp: 9, frames: 2, channels: 1 }));
  await settle();
  const names = module.calls.map(([name]) => name);
  assert.deepEqual(names, ["audio_data", "free"]);
  assert.deepEqual(module.calls[0].slice(1, 7), [40, 1, 9, 2, 48000, 1]);
  assert.equal(module.calls[1][1], module.calls[0][7]);
});

test("destroying a codec controller silences it and the controller map forgets it", async () => {
  const codec = fakeCodec(StreamKind.video);
  const module = fakeModule();
  const outputs = createFrameOutputs(module, codec.api);
  const id = outputs.claim();
  outputs.createCodec(id, StreamKind.video, 56);
  outputs.configure(56, h264);
  await settle();
  module.calls.length = 0;
  outputs.destroyCodec(56);
  assert.equal(codec.created[0].closed, true);
  codec.created[0].init.output(new FakeFrame(1));
  await settle();
  assert.deepEqual(module.calls, []);
  assert.throws(() => outputs.decode(56, keyChunk(1)), /Unknown codec controller/);
  outputs.destroyCodec(56);
  assert.equal(outputs.openFrames(id), 0);
});

test("offerFrameOutput creates the registry once per module", () => {
  const module = fakeModule();
  const first = offerFrameOutput(module, fakeCodec(StreamKind.video).api);
  assert.equal(offerFrameOutput(module, {}), first);
  assert.equal(module.LuxFrameOutputs, first);
});

test("an unknown stream kind is refused", () => {
  assert.throws(() => new CodecController({ kind: 5, sink: null, registry: null }), TypeError);
});

function place(module, bytes) {
  const pointer = module._malloc(bytes.length + 1);
  module.HEAPU8.set(bytes, pointer);
  module.HEAPU8[pointer + bytes.length] = 0;
  return pointer;
}

test("the trampoline reaches every operation the module bridge uses", async () => {
  const codec = fakeCodec(StreamKind.video);
  const module = fakeModule();
  const outputs = createFrameOutputs(module, codec.api);
  offerTestCanvas(outputs, codec.api);
  const output = outputs.invoke(FrameOutputOperation.claim);
  assert.ok(output > 0);
  const name = place(module, Buffer.from("avc1.64001f"));
  assert.equal(
    outputs.invoke(FrameOutputOperation.supportsCodec, output, StreamKind.video, name),
    CodecSupport.unknown);
  assert.equal(outputs.invoke(FrameOutputOperation.createCodec, output, StreamKind.video, 72), 0);
  const description = place(module, new Uint8Array([9, 8, 7]));
  assert.equal(outputs.configureRaw(72, name, description, 3, 1920, 1088, 1920, 1080, 0, 0, 0), 1);
  await settle();
  assert.deepEqual(Array.from(codec.probes[0].description), [9, 8, 7]);
  assert.equal(
    outputs.invoke(FrameOutputOperation.supportsCodec, output, StreamKind.video, name),
    CodecSupport.supported);
  const payload = place(module, new Uint8Array([1, 2, 3]));
  assert.equal(outputs.decodeRaw(72, 1000, 33333, 1, payload, 3), DecodeStatus.ok);
  assert.equal(outputs.decodeRaw(72, 2000, Number.NaN, 0, payload, 2), DecodeStatus.ok);
  const [first, second] = codec.created[0].decoded;
  assert.deepEqual([first.type, first.timestamp, first.duration], ["key", 1000, 33333]);
  assert.deepEqual(Array.from(first.data), [1, 2, 3]);
  assert.deepEqual([second.type, second.timestamp, "duration" in second], ["delta", 2000, false]);
  assert.equal(second.data.length, 2);
  assert.equal(outputs.invoke(FrameOutputOperation.decodeQueueSize, 72), 2);
  outputs.invoke(FrameOutputOperation.flush, 72);
  await settle();
  assert.equal(codec.created[0].flushes, 1);
  outputs.invoke(FrameOutputOperation.reset, 72);
  assert.equal(codec.created[0].closed, true);
  assert.equal(outputs.invoke(FrameOutputOperation.openFrames, output), 0);
  outputs.invoke(FrameOutputOperation.closeFrame, output, 0xffffffff);
  outputs.invoke(FrameOutputOperation.destroyCodec, 72);
  outputs.invoke(FrameOutputOperation.release, output);
  assert.equal(outputs.invoke(99, 1, 2, 3), 0);
});

test("the canvas trampoline draws from its claimed frame registry and stops callbacks", async () => {
  const codec = fakeCodec(StreamKind.video);
  const module = fakeModule();
  const callbacks = new Map();
  const ticks = [];
  const draws = [];
  let nextCallback = 1;
  module._lux_web_canvas_event = (...args) => ticks.push(args);
  codec.api.requestAnimationFrame = (callback) => {
    const id = nextCallback++;
    callbacks.set(id, callback);
    return id;
  };
  codec.api.cancelAnimationFrame = (id) => callbacks.delete(id);

  const context = {
    clearRect() {},
    fillRect() {},
    drawImage: (...args) => draws.push(args),
  };
  const canvas = new EventTarget();
  Object.assign(canvas, {
    hidden: true,
    clientWidth: 640,
    clientHeight: 360,
    width: 640,
    height: 360,
    getBoundingClientRect: () => ({ width: 640, height: 360 }),
    getContext: (type) => type === "2d" ? context : null,
  });

  const video = new EventTarget();
  video.hidden = false;
  video.getRootNode = () => ({ host: { videoElement: video, canvasElement: canvas } });
  offerMediaOutput(module, video, codec.api);
  const outputs = module.LuxFrameOutputs;
  assert.equal(offerFrameOutput(module, codec.api), outputs);
  const op = FrameOutputOperation;
  const core = 172;
  const output = outputs.invoke(op.claim);
  const noCanvas = outputs.invoke(op.claim);
  offerFrameOutput(module, codec.api, {});
  const invalidCanvas = outputs.invoke(op.claim);
  assert.equal(outputs.supportsCodec(noCanvas, StreamKind.video, "avc1.64001f"), CodecSupport.unsupported);
  assert.equal(outputs.invoke(op.createCanvas, noCanvas, core), false);
  assert.equal(outputs.invoke(op.createCanvas, invalidCanvas, core), false);
  assert.equal(outputs.invoke(op.createCanvas, output, core), true);
  assert.equal(outputs.invoke(op.startCanvas, core), true);
  assert.equal(canvas.hidden, false);
  assert.equal(video.hidden, true);
  assert.equal(outputs.invoke(op.drawCanvas, core, 1, 1920, 1080), false);

  outputs.invoke(op.createCodec, output, StreamKind.video, 73);
  outputs.configure(73, h264);
  await settle();
  const frame = new FakeFrame(0);
  codec.created[0].init.output(frame);
  await settle();
  const id = module.calls.find(([name]) => name === "video_frame")[3];
  assert.equal(outputs.invoke(op.drawCanvas, core, id, 1920, 1080), true);
  assert.equal(draws[0][0], frame);
  assert.equal(frame.closes, 0);

  const [callbackId, callback] = callbacks.entries().next().value;
  callbacks.delete(callbackId);
  callback(10);
  assert.equal(ticks.length, 1);
  assert.deepEqual(ticks[0].slice(0, 3), [core, 0, 10]);
  outputs.invoke(op.clearCanvas, core);
  outputs.invoke(op.stopCanvas, core);
  assert.equal(callbacks.size, 0);
  assert.equal(canvas.hidden, true);
  assert.equal(video.hidden, false);
  assert.equal(outputs.invoke(op.startCanvas, core), true);
  outputs.invoke(op.destroyCanvas, core);
  assert.equal(callbacks.size, 0);
  assert.equal(canvas.hidden, true);
  assert.equal(video.hidden, false);
  assert.equal(outputs.invoke(op.startCanvas, core), false);

  outputs.invoke(op.destroyCodec, 73);
  outputs.invoke(op.release, output);
  outputs.invoke(op.release, noCanvas);
  outputs.invoke(op.release, invalidCanvas);
  assert.equal(frame.closes, 1);
});
