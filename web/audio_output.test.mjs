import assert from "node:assert/strict";
import { test } from "node:test";
import { AudioOutput, AudioOutputState } from "./audio_output.mjs";
import { createFrameOutputs, FrameOutputOperation } from "./webcodecs_decoder.mjs";

class Port {
  messages = [];

  postMessage(message, transfer = []) {
    this.messages.push(structuredClone(message, { transfer }));
  }

  receive(data) {
    this.onmessage?.({ data });
  }

  close() {
    this.closed = true;
  }
}

let Processor;
globalThis.AudioWorkletProcessor = class {
  port = new Port();
};
globalThis.registerProcessor = (name, processor) => {
  assert.equal(name, "lux-audio-output");
  Processor = processor;
};
globalThis.sampleRate = 1000;
globalThis.currentTime = 0;
await import("./audio_output.worklet.mjs");

function render(processor, frames) {
  const output = [new Float32Array(frames), new Float32Array(frames)];
  assert.equal(processor.process([], [output]), true);
  return output.map((channel) => [...channel]);
}

function worklet(epoch = 1) {
  const processor = new Processor({ processorOptions: { channelCount: 2, epoch } });
  processor.port.receive({ type: "resume" });
  return processor;
}

function supply(processor, samples, epoch = 1) {
  processor.port.receive({ type: "samples", epoch, samples: Float32Array.from(samples) });
}

const tick = () => new Promise(setImmediate);

test("the worklet refills below 100 ms and waits for a single outstanding demand", () => {
  const processor = worklet();
  assert.deepEqual(render(processor, 1), [[0], [0]]);
  assert.equal(processor.port.messages[0].framesWanted, 200);
  assert.equal(processor.port.messages[0].framesQueued, 0);
  assert.equal(processor.port.messages[0].contextTime, 0.001);
  assert.equal(processor.port.messages[0].underrunFrames, 1);
  render(processor, 1);
  assert.equal(processor.port.messages.length, 1);
  supply(processor, Array.from({ length: 400 }, (_, index) => index + 1));
  render(processor, 100);
  assert.equal(processor.port.messages.length, 1);
  assert.deepEqual(render(processor, 1), [[201], [202]]);
  assert.equal(processor.port.messages[1].framesWanted, 101);
  assert.equal(processor.port.messages[1].framesQueued, 99);
  supply(processor, [401, 402, 403, 404]);
  const [left, right] = render(processor, 102);
  assert.deepEqual(left.slice(-5), [397, 399, 401, 403, 0]);
  assert.deepEqual(right.slice(-5), [398, 400, 402, 404, 0]);
  assert.equal(processor.port.messages[2].underrunFrames, 3);
});

test("discard clears queued audio and replaces an outstanding demand", () => {
  const processor = worklet();
  render(processor, 1);
  supply(processor, [1, 2, 3, 4]);
  assert.deepEqual(render(processor, 1), [[1], [2]]);
  processor.port.receive({ type: "discard", epoch: 2 });
  supply(processor, [9, 9], 1);
  assert.deepEqual(render(processor, 1), [[0], [0]]);
  supply(processor, [9, 9], 1);
  supply(processor, [], 2);
  assert.deepEqual(render(processor, 1), [[0], [0]]);
  assert.deepEqual(processor.port.messages.slice(-2).map(
    ({ epoch, framesQueued, underrunFrames }) => [epoch, framesQueued, underrunFrames],
  ), [[2, 0, 1], [2, 0, 2]]);
  supply(processor, [5, 6], 2);
  assert.deepEqual(render(processor, 1), [[5], [6]]);
});

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((allow, deny) => {
    resolve = allow;
    reject = deny;
  });
  return { promise, resolve, reject };
}

function fakeBrowser() {
  const contexts = [];
  const nodes = [];
  const userActivation = { hasBeenActive: false };
  const api = {
    navigator: { userActivation },
    VideoDecoder: class {},
    EncodedVideoChunk: class {},
    AudioContext: class {
      currentTime = 2;
      baseLatency = 0.012;
      destination = {};
      load = deferred();
      start = deferred();
      resumeCalls = 0;
      audioWorklet = {
        addModule: (url) => {
          this.worklet = url;
          return this.load.promise;
        },
      };

      constructor(options) {
        this.options = options;
        contexts.push(this);
      }

      resume() {
        this.resumeCalls += 1;
        return this.start.promise;
      }

      async close() {
        this.closed = true;
      }
    },
    AudioWorkletNode: class {
      port = new Port();

      constructor(context, name, options) {
        this.context = context;
        this.name = name;
        this.options = options;
        nodes.push(this);
      }

      connect(destination) {
        this.destination = destination;
      }

      disconnect() {
        this.destination = null;
      }
    },
  };
  return { api, contexts, nodes, userActivation };
}

const demand = (epoch) => ({
  type: "demand", epoch, framesWanted: 2, framesQueued: 1, contextTime: 1.5, underrunFrames: 0,
});

test("activation denies synchronously and resume starts before the worklet loads", async () => {
  const { api, contexts, nodes, userActivation } = fakeBrowser();
  const events = [];
  const audio = new AudioOutput({ api, onState: (...args) => events.push(args) });
  assert.equal(audio.open(48_000, 2, 7), true);
  assert.equal(audio.resume(), true);
  assert.equal(contexts[0].resumeCalls, 0);
  assert.deepEqual(events, []);
  userActivation.hasBeenActive = true;
  assert.equal(audio.resume(), false);
  assert.equal(contexts[0].resumeCalls, 1);
  assert.equal(contexts[0].options.sampleRate, 48_000);
  assert.match(contexts[0].worklet.pathname, /\/audio_output\.worklet\.mjs$/);
  audio.discard(8);
  contexts[0].start.resolve();
  await tick();
  assert.deepEqual(events, []);
  contexts[0].load.resolve();
  await tick();
  assert.deepEqual(events, [[AudioOutputState.running, ""]]);
  assert.equal(nodes[0].name, "lux-audio-output");
  assert.deepEqual(nodes[0].options.processorOptions, { channelCount: 2, epoch: 8 });
  assert.equal(nodes[0].destination, contexts[0].destination);
  assert.equal(audio.contextTime, 2);
  audio.resume();
  assert.equal(contexts[0].resumeCalls, 1);
  audio.close();
  assert.equal(contexts[0].closed, true);
  assert.equal(nodes[0].port.closed, true);
  assert.equal(nodes[0].destination, null);
});

test("a refused resume can retry and stale setup or resume cannot notify after reopening", async () => {
  const { api, contexts, nodes } = fakeBrowser();
  delete api.navigator.userActivation;
  const events = [];
  const audio = new AudioOutput({ api, onState: (state) => events.push(state) });
  audio.open(48_000, 1, 1);
  audio.resume();
  contexts[0].start.reject(new Error("denied"));
  await tick();
  assert.deepEqual(events, [AudioOutputState.notAllowed]);
  contexts[0].start = deferred();
  audio.resume();
  audio.close();
  audio.open(48_000, 1, 2);
  audio.resume();
  contexts[0].load.resolve();
  contexts[0].start.resolve();
  contexts[1].load.resolve();
  contexts[1].start.resolve();
  await tick();
  assert.deepEqual(events, [AudioOutputState.notAllowed, AudioOutputState.running]);
  assert.equal(nodes.length, 1);
  assert.equal(nodes[0].context, contexts[1]);
  audio.close();
});

test("a pause during worklet startup holds the initial resume", async () => {
  const { api, contexts, nodes, userActivation } = fakeBrowser();
  userActivation.hasBeenActive = true;
  const audio = new AudioOutput({ api, onState() {} });
  audio.open(1000, 2, 1);
  audio.resume();
  audio.pause();
  contexts[0].load.resolve();
  contexts[0].start.resolve();
  await tick();
  assert.deepEqual(nodes[0].port.messages, []);
  audio.resume();
  assert.deepEqual(nodes[0].port.messages, [{ type: "resume" }]);
  assert.equal(contexts[0].resumeCalls, 1);
  audio.close();
});

test("worklet installation failure is reported even with a pending resume", async () => {
  const { api, contexts, userActivation } = fakeBrowser();
  userActivation.hasBeenActive = true;
  const events = [];
  const audio = new AudioOutput({ api, onState: (...args) => events.push(args) });
  audio.open(48_000, 1, 1);
  audio.resume();
  contexts[0].load.reject(new Error("module unavailable"));
  await tick();
  assert.equal(events[0][0], AudioOutputState.failed);
  assert.match(events[0][1], /module unavailable/);
  contexts[0].start.reject(new Error("late resume rejection"));
  audio.resume();
  await tick();
  assert.equal(events.length, 1);
  audio.close();
});

test("frame output copies PCM, forwards latency, and acknowledges empty demands", async () => {
  const { api, contexts, nodes, userActivation } = fakeBrowser();
  userActivation.hasBeenActive = true;
  const calls = [];
  const memory = new Uint8Array(new ArrayBuffer(128));
  const floats = new Float32Array(memory.buffer, 8, 4);
  floats.set([1, 2, 3, 4]);
  const module = {
    HEAPU8: memory,
    lengthBytesUTF8: (message) => message.length,
    _malloc: () => 64,
    stringToUTF8() {},
    _free() {},
    _lux_web_audio_state: (...args) => calls.push(args),
    _lux_web_audio_demand: (...args) => {
      calls.push(args);
      if (args[1] === 1) assert.equal(invoke("writeAudio", 9, 1, 8, 4), true);
    },
  };
  const output = createFrameOutputs(module, api);
  const invoke = (name, ...args) => output.invoke(FrameOutputOperation[name], ...args);
  const id = invoke("claim");
  assert.equal(invoke("createAudio", id, 9), true);
  assert.equal(invoke("openAudio", 9, 48_000, 2, 1), true);
  assert.equal(invoke("resumeAudio", 9), false);
  contexts[0].load.resolve();
  contexts[0].start.resolve();
  await tick();
  assert.deepEqual(calls.shift(), [9, AudioOutputState.running, 64]);
  assert.deepEqual(nodes[0].port.messages.shift(), { type: "resume" });
  assert.equal(output.audioContextTime(9), 2);
  nodes[0].port.receive(demand(1));
  assert.deepEqual(calls.shift(), [9, 1, 2, 1, 1.5, 0.012, 0]);
  assert.deepEqual(nodes[0].port.messages.shift().samples, floats);
  assert.equal(invoke("hasPendingAudioFrames", 9), true);
  assert.equal(memory.byteLength, 128);
  invoke("discardAudio", 9, 2);
  assert.deepEqual(nodes[0].port.messages.shift(), { type: "discard", epoch: 2 });
  assert.equal(invoke("hasPendingAudioFrames", 9), false);
  nodes[0].port.receive(demand(1));
  assert.deepEqual(calls, []);
  assert.equal(invoke("writeAudio", 9, 1, 8, 4), true);
  assert.deepEqual(nodes[0].port.messages, []);
  contexts[0].outputLatency = 0.02;
  nodes[0].port.receive(demand(2));
  assert.deepEqual(calls.shift(), [9, 2, 2, 1, 1.5, 0.012, 0.02]);
  assert.deepEqual(nodes[0].port.messages.shift().samples, new Float32Array());
  invoke("destroyAudio", 9);
  assert.equal(contexts[0].closed, true);
  assert.equal(output.audioContextTime(9), 0);
});

test("pausing preserves queued PCM and resume renders the remaining tail once", async () => {
  const { api, contexts, nodes, userActivation } = fakeBrowser();
  userActivation.hasBeenActive = true;
  let demandCount = 0;
  const audio = new AudioOutput({
    api,
    onState() {},
    onDemand({ epoch }) {
      if (++demandCount === 1) {
        assert.equal(audio.write(epoch, Float32Array.of(1, 2, 3, 4, 5, 6)), true);
      }
    },
  });
  audio.open(1000, 2, 1);
  audio.resume();
  contexts[0].load.resolve();
  contexts[0].start.resolve();
  await tick();
  const browserPort = nodes[0].port;
  const processor = new Processor(nodes[0].options);
  const deliverAudio = () => {
    for (const message of browserPort.messages.splice(0)) processor.port.receive(message);
  };
  const deliverDemands = () => {
    for (const message of processor.port.messages.splice(0)) browserPort.receive(message);
  };

  deliverAudio();
  render(processor, 1);
  deliverDemands();
  deliverAudio();
  assert.equal(audio.hasPendingFrames, true);
  assert.deepEqual(render(processor, 1), [[1], [2]]);
  audio.pause();
  deliverAudio();
  deliverDemands();
  deliverAudio();
  assert.deepEqual(render(processor, 200), [Array(200).fill(0), Array(200).fill(0)]);
  assert.deepEqual(processor.port.messages, []);
  assert.equal(demandCount, 1);
  assert.equal(audio.hasPendingFrames, true);

  audio.resume();
  deliverAudio();
  assert.deepEqual(render(processor, 3), [[3, 5, 0], [4, 6, 0]]);
  assert.equal(processor.port.messages[0].underrunFrames, 2);
  deliverDemands();
  deliverAudio();
  assert.equal(audio.hasPendingFrames, false);
  assert.equal(demandCount, 2);
  assert.deepEqual(render(processor, 1), [[0], [0]]);
  audio.close();
});
