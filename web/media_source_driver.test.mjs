import assert from "node:assert/strict";
import { test } from "node:test";
import {
  ElementErrorKind,
  MediaSourceController,
  OperationOutcome,
  selectMediaSourceClass,
} from "./media_source_driver.mjs";

const tick = () => new Promise((resolve) => setImmediate(resolve));

class FakeSourceBuffer extends EventTarget {
  updating = false;
  mode = "";
  timestampOffset = 0;
  calls = [];
  ranges = [];
  quotaFailures = 0;
  aborts = 0;
  removing = false;

  get buffered() {
    return {
      length: this.ranges.length,
      start: (index) => this.ranges[index][0],
      end: (index) => this.ranges[index][1],
    };
  }

  reopen() {
    if (this.parent?.readyState === "ended") {
      this.parent.readyState = "open";
      this.parent.dispatchEvent(new Event("sourceopen"));
    }
  }

  appendBuffer(bytes) {
    this.calls.push(["append", bytes]);
    this.reopen();
    if (this.parent && Number.isNaN(this.parent.durationValue)) {
      this.parent.durationValue = Infinity;
    }
    if (this.quotaFailures > 0) {
      this.quotaFailures--;
      throw new DOMException("full", "QuotaExceededError");
    }
    this.updating = true;
  }

  remove(start, end) {
    this.calls.push(["remove", start, end]);
    this.reopen();
    this.updating = true;
    this.removing = true;
  }

  changeType(type) {
    this.calls.push(["changeType", type]);
  }

  abort() {
    this.aborts++;
    if (this.removing) {
      throw new DOMException("removing", "InvalidStateError");
    }
    if (this.updating) {
      this.updating = false;
      this.dispatchEvent(new Event("abort"));
      this.dispatchEvent(new Event("updateend"));
    }
  }

  finish() {
    this.updating = false;
    this.removing = false;
    this.dispatchEvent(new Event("updateend"));
  }
}

class CountedTarget extends EventTarget {
  active = 0;

  addEventListener(...args) {
    this.active++;
    super.addEventListener(...args);
  }

  removeEventListener(...args) {
    this.active--;
    super.removeEventListener(...args);
  }
}

class FakeMediaSource extends EventTarget {
  static supported = new Set(["video/mp4; codecs=\"avc1.64001f\"", "audio/mp4; codecs=\"mp4a.40.2\""]);
  static isTypeSupported(type) {
    return FakeMediaSource.supported.has(type);
  }

  readyState = "closed";
  buffers = [];
  endCalls = 0;
  endFailure = null;
  addFailure = null;
  durationValue = NaN;
  durationWrites = [];
  removesOnShorterDuration = false;
  liveRange = null;
  liveRangeCalls = [];

  set duration(value) {
    if (this.removesOnShorterDuration && value < this.durationValue) {
      for (const buffer of this.buffers) {
        buffer.updating = true;
        buffer.removing = true;
      }
    }
    this.durationValue = value;
    this.durationWrites.push(value);
  }

  get duration() {
    return this.durationValue;
  }

  setLiveSeekableRange(start, end) {
    this.liveRangeCalls.push(["set", start, end]);
    this.liveRange = [start, end];
  }

  clearLiveSeekableRange() {
    this.liveRangeCalls.push(["clear"]);
    this.liveRange = null;
  }

  addSourceBuffer(type) {
    if (this.addFailure) {
      throw this.addFailure;
    }
    const buffer = new FakeSourceBuffer();
    buffer.type = type;
    buffer.parent = this;
    this.buffers.push(buffer);
    return buffer;
  }

  endOfStream() {
    if (this.endFailure) {
      throw this.endFailure;
    }
    this.endCalls++;
    this.readyState = "ended";
  }

  open() {
    this.readyState = "open";
    this.dispatchEvent(new Event("sourceopen"));
  }
}

class FakeManagedMediaSource extends FakeMediaSource {
  streaming = true;
}

class FakeSource {
  constructor(type, src) {
    this.type = type;
    this.src = src;
    this.removed = false;
  }
  remove() {
    this.removed = true;
  }
}

class FakeElement extends EventTarget {
  src = "";
  currentTime = 0;
  paused = true;
  seeking = false;
  ended = false;
  readyState = 0;
  playbackRate = 1;
  volume = 1;
  preservesPitch = true;
  disableRemotePlayback = false;
  error = null;
  playCalls = 0;
  playResult = Promise.resolve();
  loads = 0;
  children = [];
  quality = { totalVideoFrames: 10, droppedVideoFrames: 1, corruptedVideoFrames: 0 };
  ownerDocument = {
    createElement: () => new FakeSource("", ""),
  };

  pause() {
    this.paused = true;
  }

  play() {
    this.playCalls++;
    this.paused = false;
    return this.playResult;
  }

  removeAttribute(name) {
    if (name === "src") this.src = "";
  }

  load() {
    this.loads++;
  }

  append(...nodes) {
    this.children.push(...nodes);
  }

  getVideoPlaybackQuality() {
    return this.quality;
  }
}

function makeEnvironment({ managed = false, standard = true, options = {} } = {}) {
  const element = new FakeElement();
  const sources = [];
  const events = [];
  const revoked = [];
  const intervals = [];
  const observers = [];
  const queries = [];
  const document = new CountedTarget();
  document.visibilityState = "visible";
  class FakeResizeObserver {
    observed = [];
    disconnected = false;

    constructor(callback) {
      this.callback = callback;
      observers.push(this);
    }

    observe(target, options) {
      if (options?.box && !FakeResizeObserver.supportsBox) {
        throw new TypeError("unsupported box");
      }
      this.observed.push([target, options]);
    }

    disconnect() {
      this.disconnected = true;
    }
  }
  FakeResizeObserver.supportsBox = true;
  const sink = {
    operation: (operation, trackId, outcome, ranges) =>
      events.push(["operation", operation, trackId, outcome, ranges]),
    element: (snapshot) => events.push(["element", snapshot]),
    buffered: (trackId, ranges, ...trimmed) =>
      events.push(["buffered", trackId, ranges, ...trimmed]),
    streaming: (value) => events.push(["streaming", value]),
    error: (kind, message) => events.push(["error", kind, message]),
  };
  const api = {
    MediaSource: standard ? class extends FakeMediaSource {
      constructor() {
        super();
        sources.push(this);
      }
    } : undefined,
    ManagedMediaSource: managed ? class extends FakeManagedMediaSource {
      constructor() {
        super();
        sources.push(this);
      }
    } : undefined,
    SourceBuffer: class { changeType() {} },
    URL: {
      createObjectURL: () => "blob:fake",
      revokeObjectURL: (url) => revoked.push(url),
    },
    performance: { now: () => 5000 },
    document,
    devicePixelRatio: 1,
    ResizeObserver: FakeResizeObserver,
    matchMedia: (query) => {
      const target = new CountedTarget();
      target.media = query;
      queries.push(target);
      return target;
    },
    setInterval: (callback, delay) => {
      intervals.push({ callback, delay });
      return intervals.length;
    },
    clearInterval: (handle) => {
      intervals[handle - 1].cleared = true;
    },
  };
  if (standard) api.MediaSource.isTypeSupported = FakeMediaSource.isTypeSupported;
  if (managed) api.ManagedMediaSource.isTypeSupported = FakeMediaSource.isTypeSupported;
  const controller = new MediaSourceController({ element, sink, api, options });
  return {
    element, sources, events, revoked, intervals, api, controller, observers, queries, document,
    FakeResizeObserver,
  };
}

const specs = {
  epoch: 1,
  timestampOffset: -10,
  buffers: [
    { trackId: 1, mimeType: "video/mp4; codecs=\"avc1.64001f\"" },
    { trackId: 2, mimeType: "audio/mp4; codecs=\"mp4a.40.2\"" },
  ],
};

const opened = (environment) => {
  environment.controller.open(specs);
  environment.sources[0].open();
  return environment.sources[0];
};

test("selects the media source implementation from the preference", () => {
  const both = { MediaSource: class {}, ManagedMediaSource: class {} };
  assert.equal(selectMediaSourceClass(both, "auto").managed, false);
  assert.equal(selectMediaSourceClass(both, "never").managed, false);
  assert.equal(selectMediaSourceClass(both, "always").managed, true);
  assert.equal(selectMediaSourceClass({ ManagedMediaSource: class {} }, "never").managed, true);
  assert.equal(selectMediaSourceClass({ MediaSource: class {} }, "always").managed, false);
  assert.equal(selectMediaSourceClass({}, "auto"), null);
  assert.throws(() => selectMediaSourceClass(both, "sometimes"), TypeError);
});

test("reports type support and changeType availability", () => {
  const environment = makeEnvironment();
  assert.equal(environment.controller.isTypeSupported("video/mp4; codecs=\"avc1.64001f\""), true);
  assert.equal(environment.controller.isTypeSupported("video/webm"), false);
  assert.equal(environment.controller.supportsChangeType(), true);
  delete environment.api.SourceBuffer;
  assert.equal(environment.controller.supportsChangeType(), false);
  const none = makeEnvironment({ standard: false });
  assert.equal(none.controller.isTypeSupported("video/mp4; codecs=\"avc1.64001f\""), false);
});

test("attaches the media source and creates one buffer per track", () => {
  const environment = makeEnvironment();
  environment.controller.open(specs);
  assert.equal(environment.element.src, "blob:fake");
  assert.equal(environment.element.disableRemotePlayback, false);
  assert.equal(environment.sources[0].buffers.length, 0);
  environment.sources[0].open();
  const [video, audio] = environment.sources[0].buffers;
  assert.equal(video.type, specs.buffers[0].mimeType);
  assert.equal(audio.type, specs.buffers[1].mimeType);
  assert.equal(video.mode, "segments");
  assert.equal(video.timestampOffset, -10);
  assert.equal(environment.intervals.length, 1);
  assert.equal(environment.intervals[0].delay, 100);
  assert.throws(() => environment.controller.open(specs), /already open/);
});

test("appends queued before sourceopen run once the buffers exist", async () => {
  const environment = makeEnvironment();
  environment.controller.open(specs);
  const bytes = new Uint8Array([1, 2, 3]);
  environment.controller.append(1, 1, bytes);
  const source = environment.sources[0];
  source.open();
  await tick();
  const video = source.buffers[0];
  assert.deepEqual(video.calls, [["append", bytes]]);
  video.ranges = [[0, 2]];
  video.finish();
  await tick();
  const operation = environment.events.find(([name]) => name === "operation");
  assert.deepEqual(operation, ["operation", 1, 1, OperationOutcome.done, [[0, 2]]]);
});

test("serialises operations per track and reports each outcome in order", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.append(1, 1, new Uint8Array([1]));
  environment.controller.remove(2, 1, 0, 5);
  await tick();
  assert.equal(video.calls.length, 1);
  video.ranges = [[0, 4]];
  video.finish();
  await tick();
  assert.equal(video.calls.length, 2);
  assert.deepEqual(video.calls[1], ["remove", 0, 5]);
  video.ranges = [[5, 6]];
  video.finish();
  await tick();
  const operations = environment.events.filter(([name]) => name === "operation");
  assert.deepEqual(operations.map((entry) => entry.slice(1, 4)), [
    [1, 1, OperationOutcome.done],
    [2, 1, OperationOutcome.done],
  ]);
  assert.deepEqual(operations[1][4], [[5, 6]]);
});

test("reports quota failures to the player instead of evicting", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  video.ranges = [[0, 50]];
  video.quotaFailures = 1;
  environment.element.currentTime = 40;
  environment.controller.append(7, 1, new Uint8Array([1]));
  await tick();
  assert.deepEqual(video.calls.map((call) => call[0]), ["append"]);
  const operation = environment.events.find(([name]) => name === "operation");
  assert.deepEqual(operation, ["operation", 7, 1, OperationOutcome.quotaExceeded, [[0, 50]]]);
});

test("reports a failed append when the buffer errors", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.append(3, 1, new Uint8Array([1]));
  await tick();
  video.dispatchEvent(new Event("error"));
  video.finish();
  await tick();
  const operation = environment.events.find(([name]) => name === "operation");
  assert.equal(operation[3], OperationOutcome.failed);
});

test("reset aborts in-flight work, empties the buffers and ignores stale results", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.append(1, 1, new Uint8Array([1]));
  await tick();
  assert.equal(video.updating, true);
  environment.events.length = 0;
  environment.controller.reset(2, 30);
  await tick();
  assert.equal(video.aborts, 1);
  assert.notEqual(environment.element.currentTime, 30);
  assert.equal(environment.events.some(([name]) => name === "operation"), false);
  assert.deepEqual(video.calls.at(-1), ["remove", 0, Infinity]);
  video.finish();
  source.buffers[1].finish();
  await tick();
  assert.equal(environment.element.currentTime, 30);
  assert.deepEqual(
    environment.events.filter(([name]) => name === "buffered"),
    [["buffered", 1, []], ["buffered", 2, []]],
  );
  const snapshot = environment.events.filter(([name]) => name === "element").at(-1)[1];
  assert.equal(snapshot.epoch, 2);
  environment.controller.append(5, 1, new Uint8Array([2]));
  await tick();
  video.ranges = [[30, 32]];
  video.finish();
  await tick();
  const operation = environment.events.find(([name]) => name === "operation");
  assert.deepEqual(operation, ["operation", 5, 1, OperationOutcome.done, [[30, 32]]]);
});

test("reset moves the playhead only after every buffer is emptied", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  environment.element.currentTime = 12;
  environment.controller.reset(2, 5);
  await tick();
  assert.equal(environment.element.currentTime, 12);
  video.finish();
  await tick();
  assert.equal(environment.element.currentTime, 12);
  audio.finish();
  await tick();
  assert.equal(environment.element.currentTime, 5);
});

test("reset does not move the playhead when a newer reset has replaced it", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  environment.element.currentTime = 12;
  environment.controller.reset(2, 5);
  environment.controller.reset(3, 8);
  await tick();
  video.finish();
  audio.finish();
  await tick();
  video.finish();
  audio.finish();
  await tick();
  assert.equal(environment.element.currentTime, 8);
});

test("reset without a position keeps the playhead", async () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.element.currentTime = 12;
  environment.controller.reset(2, null);
  assert.equal(environment.element.currentTime, 12);
});

test("end of stream waits for every buffer to settle", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const [video, audio] = source.buffers;
  environment.controller.append(1, 1, new Uint8Array([1]));
  environment.controller.append(2, 2, new Uint8Array([1]));
  await tick();
  environment.controller.endOfStream();
  assert.equal(source.endCalls, 0);
  video.finish();
  await tick();
  assert.equal(source.endCalls, 0);
  audio.finish();
  await tick();
  assert.equal(source.endCalls, 1);
});

test("end of stream with idle buffers ends immediately and reports failures", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.endOfStream();
  assert.equal(source.endCalls, 1);
  const failing = makeEnvironment();
  const failingSource = opened(failing);
  failingSource.endFailure = new DOMException("bad", "InvalidStateError");
  failing.controller.endOfStream();
  assert.equal(failing.events.some(([name]) => name === "error"), false);
  await tick();
  assert.deepEqual(failing.events.find(([name]) => name === "error").slice(1, 2), [ElementErrorKind.decode]);
});

test("a removal to the end of the buffer is followed by the replacement", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.append(1, 1, new Uint8Array([1]));
  environment.controller.remove(2, 1, 3, Number.POSITIVE_INFINITY);
  const replacement = new Uint8Array([2]);
  environment.controller.append(3, 1, replacement);
  await tick();
  video.ranges = [[0, 5]];
  video.finish();
  await tick();
  assert.deepEqual(video.calls[1], ["remove", 3, Number.POSITIVE_INFINITY]);
  assert.equal(video.calls.length, 2);
  video.ranges = [[0, 3]];
  video.finish();
  await tick();
  assert.deepEqual(video.calls[2], ["append", replacement]);
  video.ranges = [[0, 4]];
  video.finish();
  await tick();
  const operations = environment.events.filter(([name]) => name === "operation");
  assert.deepEqual(operations.map((entry) => [entry[1], entry[3], entry[4]]), [
    [1, OperationOutcome.done, [[0, 5]]],
    [2, OperationOutcome.done, [[0, 3]]],
    [3, OperationOutcome.done, [[0, 4]]],
  ]);
});

test("a removal reopens an ended media source and the end can be requested again", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.endOfStream();
  assert.equal(source.endCalls, 1);
  assert.equal(source.readyState, "ended");
  environment.controller.remove(1, 1, 3, Number.POSITIVE_INFINITY);
  await tick();
  assert.equal(source.readyState, "open");
  video.ranges = [[0, 3]];
  video.finish();
  await tick();
  assert.equal(source.endCalls, 1);
  assert.equal(source.readyState, "open");
  environment.controller.append(2, 1, new Uint8Array([1]));
  await tick();
  video.finish();
  await tick();
  environment.controller.endOfStream();
  assert.equal(source.endCalls, 2);
  assert.equal(source.readyState, "ended");
  assert.equal(environment.events.some(([name]) => name === "error"), false);
});

test("an end requested for a source that already ended is not kept for a reopening", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.endOfStream();
  environment.controller.endOfStream();
  assert.equal(source.endCalls, 1);
  environment.controller.remove(1, 1, 3, Number.POSITIVE_INFINITY);
  video.finish();
  await tick();
  assert.equal(source.endCalls, 1);
  assert.equal(source.readyState, "open");
});

test("changeType is queued behind appends", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  environment.controller.append(1, 1, new Uint8Array([1]));
  environment.controller.changeType(1, "video/mp4; codecs=\"hvc1.1.6.L93.B0\"");
  await tick();
  assert.deepEqual(video.calls.map((call) => call[0]), ["append"]);
  video.finish();
  await tick();
  assert.deepEqual(video.calls.at(-1), ["changeType", "video/mp4; codecs=\"hvc1.1.6.L93.B0\""]);
});

const lowerCaseOpus = "audio/mp4; codecs=\"opus\"";
const sampleEntryOpus = "audio/mp4; codecs=\"Opus\"";

for (const { label, accepted, used } of [
  { label: "only the sample entry name", accepted: [sampleEntryOpus], used: sampleEntryOpus },
  { label: "only the lower case name", accepted: [lowerCaseOpus], used: lowerCaseOpus },
  { label: "both names", accepted: [lowerCaseOpus, sampleEntryOpus], used: lowerCaseOpus },
]) {
  test(`Opus is spelled as a browser with ${label} accepts it`, async () => {
    const environment = makeEnvironment();
    environment.api.MediaSource.isTypeSupported = (type) => accepted.includes(type);
    assert.equal(environment.controller.isTypeSupported(lowerCaseOpus), true);
    environment.controller.open({ ...specs, buffers: [{ trackId: 2, mimeType: lowerCaseOpus }] });
    environment.sources[0].open();
    const [audio] = environment.sources[0].buffers;
    assert.equal(audio.type, used);
    environment.controller.changeType(2, lowerCaseOpus);
    await tick();
    assert.deepEqual(audio.calls.at(-1), ["changeType", used]);
  });
}

test("Opus stays unsupported when the browser accepts neither name", () => {
  const environment = makeEnvironment();
  assert.equal(environment.controller.isTypeSupported(lowerCaseOpus), false);
  assert.equal(environment.controller.isTypeSupported(sampleEntryOpus), false);
});

test("a buffer that cannot be added reports an unsupported error", async () => {
  const environment = makeEnvironment();
  environment.controller.open(specs);
  environment.sources[0].addFailure = new DOMException("nope", "NotSupportedError");
  environment.sources[0].open();
  await tick();
  const error = environment.events.find(([name]) => name === "error");
  assert.equal(error[1], ElementErrorKind.notSupported);
});

test("opening without any media source reports an unsupported error", async () => {
  const environment = makeEnvironment({ standard: false });
  environment.controller.open(specs);
  assert.deepEqual(environment.events, []);
  await tick();
  assert.equal(environment.events[0][0], "error");
  assert.equal(environment.events[0][1], ElementErrorKind.notSupported);
});

test("playback rate pauses at zero, clamps and starts the element", async () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.controller.setPlaybackRate(2);
  assert.equal(environment.element.playbackRate, 2);
  assert.equal(environment.element.paused, false);
  environment.controller.setPlaybackRate(100);
  assert.equal(environment.element.playbackRate, 16);
  environment.controller.setPlaybackRate(0.01);
  assert.equal(environment.element.playbackRate, 0.0625);
  environment.controller.setPlaybackRate(0);
  assert.equal(environment.element.paused, true);
  environment.controller.setVolume(0.25);
  environment.controller.setPreservesPitch(false);
  environment.controller.setCurrentTime(9);
  assert.equal(environment.element.volume, 0.25);
  assert.equal(environment.element.preservesPitch, false);
  assert.equal(environment.element.currentTime, 9);
});

test("a blocked play call is reported as not allowed and aborts are ignored", async () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.element.playResult = Promise.reject(new DOMException("blocked", "NotAllowedError"));
  environment.controller.setPlaybackRate(1);
  await tick();
  const error = environment.events.find(([name]) => name === "error");
  assert.equal(error[1], ElementErrorKind.playbackNotAllowed);
  environment.events.length = 0;
  environment.element.playResult = Promise.reject(new DOMException("interrupted", "AbortError"));
  environment.controller.setPlaybackRate(1);
  await tick();
  assert.equal(environment.events.some(([name]) => name === "error"), false);
  environment.element.playResult = Promise.reject(new DOMException("nope", "NotSupportedError"));
  environment.controller.setPlaybackRate(1);
  await tick();
  assert.equal(environment.events.find(([name]) => name === "error")[1], ElementErrorKind.notSupported);
});

test("element events produce snapshots with the frame counters and clock", () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.events.length = 0;
  environment.element.paused = false;
  environment.element.readyState = 4;
  environment.element.currentTime = 3.5;
  environment.element.dispatchEvent(new Event("timeupdate"));
  const snapshot = environment.events.find(([name]) => name === "element")[1];
  assert.deepEqual(snapshot, {
    epoch: 1,
    observedAt: 5,
    currentTime: 3.5,
    readyState: 4,
    advancing: true,
    seeking: false,
    ended: false,
    totalVideoFrames: 10,
    droppedVideoFrames: 1,
    corruptedVideoFrames: 0,
    displayWidth: 0,
    displayHeight: 0,
    videoHeight: 0,
  });
  environment.element.seeking = true;
  environment.element.dispatchEvent(new Event("seeking"));
  assert.equal(environment.events.filter(([name]) => name === "element").at(-1)[1].advancing, false);
  environment.element.seeking = false;
  environment.element.readyState = 2;
  environment.element.dispatchEvent(new Event("waiting"));
  assert.equal(environment.events.filter(([name]) => name === "element").at(-1)[1].advancing, false);
  environment.element.readyState = 4;
  environment.element.ended = true;
  environment.element.dispatchEvent(new Event("ended"));
  const last = environment.events.filter(([name]) => name === "element").at(-1)[1];
  assert.equal(last.ended, true);
  assert.equal(last.advancing, false);
});

test("the snapshot timer only fires while the element is advancing", () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.events.length = 0;
  environment.intervals[0].callback();
  assert.equal(environment.events.length, 0);
  environment.element.paused = false;
  environment.intervals[0].callback();
  assert.equal(environment.events.length, 1);
  environment.element.seeking = true;
  environment.intervals[0].callback();
  assert.equal(environment.events.length, 1);
});

test("a missing quality API reports zero frames", () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.element.getVideoPlaybackQuality = undefined;
  environment.events.length = 0;
  environment.element.dispatchEvent(new Event("progress"));
  const snapshot = environment.events.find(([name]) => name === "element")[1];
  assert.equal(snapshot.totalVideoFrames, 0);
});

test("element errors map to player error kinds", async () => {
  const cases = [[3, ElementErrorKind.decode], [4, ElementErrorKind.notSupported],
    [2, ElementErrorKind.sourceClosed], [undefined, ElementErrorKind.sourceClosed]];
  for (const [code, kind] of cases) {
    const environment = makeEnvironment();
    opened(environment);
    environment.element.error = code === undefined ? null : { code, message: "failure" };
    environment.element.dispatchEvent(new Event("error"));
    await tick();
    const error = environment.events.find(([name]) => name === "error");
    assert.equal(error[1], kind);
  }
});

test("the media source closing under the player is an error", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.dispatchEvent(new Event("sourceclose"));
  await tick();
  assert.equal(environment.events.find(([name]) => name === "error")[1], ElementErrorKind.sourceClosed);
});

test("a decode failure closing the source is left to the element's error event", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.element.error = { code: 3, message: "damaged picture" };
  source.dispatchEvent(new Event("sourceclose"));
  await tick();
  assert.deepEqual(environment.events.filter(([name]) => name === "error"), []);
  environment.element.dispatchEvent(new Event("error"));
  await tick();
  assert.deepEqual(
    environment.events.filter(([name]) => name === "error").map((entry) => entry[1]),
    [ElementErrorKind.decode],
  );
});

test("an append refused after a decode failure is left to the element's error event", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.append(1, 7, new Uint8Array([1]));
  await tick();
  environment.element.error = { code: 3, message: "damaged picture" };
  source.buffers[0].dispatchEvent(new Event("error"));
  source.buffers[0].finish();
  await tick();
  assert.deepEqual(environment.events.filter(([name]) => name === "operation"), []);
  assert.deepEqual(environment.events.filter(([name]) => name === "error"), []);
});

test("managed media source disables remote playback and follows streaming state", () => {
  const environment = makeEnvironment({ managed: true, standard: false });
  const source = opened(environment);
  assert.equal(environment.controller.managed, true);
  assert.equal(environment.element.disableRemotePlayback, true);
  assert.deepEqual(environment.events.find(([name]) => name === "streaming"), ["streaming", true]);
  source.dispatchEvent(new Event("endstreaming"));
  source.dispatchEvent(new Event("startstreaming"));
  assert.deepEqual(
    environment.events.filter(([name]) => name === "streaming").map((entry) => entry[1]),
    [true, false, true],
  );
  source.buffers[0].ranges = [[1, 2]];
  source.buffers[0].dispatchEvent(new Event("bufferedchange"));
  assert.deepEqual(environment.events.find(([name]) => name === "buffered"), ["buffered", 1, [[1, 2]]]);
});

test("managed media source with an alternate source lists both sources", () => {
  const environment = makeEnvironment({
    managed: true,
    standard: false,
    options: { alternateSourceUrl: "https://cdn.example/master.m3u8" },
  });
  opened(environment);
  assert.equal(environment.element.disableRemotePlayback, false);
  assert.equal(environment.element.src, "");
  const [primary, alternate] = environment.element.children;
  assert.equal(primary.src, "blob:fake");
  assert.equal(alternate.src, "https://cdn.example/master.m3u8");
  assert.equal(alternate.type, "application/x-mpegURL");
  environment.controller.close();
  assert.equal(primary.removed, true);
  assert.equal(alternate.removed, true);
});

test("the alternate source can be disabled", () => {
  const environment = makeEnvironment({
    managed: true,
    standard: false,
    options: {
      alternateSourceUrl: "https://cdn.example/master.m3u8",
      airplayAlternateSource: false,
    },
  });
  opened(environment);
  assert.equal(environment.element.children.length, 0);
  assert.equal(environment.element.disableRemotePlayback, true);
});

test("configure changes the preference used by the next open", () => {
  const environment = makeEnvironment({ managed: true, standard: true });
  environment.controller.configure({ mediaSource: "always" });
  opened(environment);
  assert.equal(environment.controller.managed, true);
});

test("close releases listeners, the object URL and the timer", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.append(1, 1, new Uint8Array([1]));
  await tick();
  environment.controller.close();
  environment.controller.close();
  assert.deepEqual(environment.revoked, ["blob:fake"]);
  assert.equal(environment.intervals[0].cleared, true);
  assert.equal(environment.element.src, "");
  assert.equal(environment.element.loads, 1);
  environment.events.length = 0;
  environment.element.dispatchEvent(new Event("timeupdate"));
  source.dispatchEvent(new Event("sourceclose"));
  source.buffers[0].finish();
  await tick();
  assert.deepEqual(environment.events, []);
});

test("a media element is required", () => {
  assert.throws(() => new MediaSourceController({ element: null, sink: {} }), TypeError);
});

test("commands never call back into the player before they return", async () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.events.length = 0;
  environment.controller.setCurrentTime(4);
  environment.controller.setPlaybackRate(0);
  environment.controller.reset(2, 1);
  assert.deepEqual(environment.events, []);
  await tick();
  const [video, audio] = environment.sources[0].buffers;
  video.finish();
  audio.finish();
  await tick();
  assert.equal(environment.events.filter(([name]) => name === "element").length, 3);
});

test("a deferred error is dropped when the controller closes first", async () => {
  const environment = makeEnvironment({ standard: false });
  environment.controller.open(specs);
  environment.controller.close();
  await tick();
  assert.deepEqual(environment.events, []);
});

const elementEvents = (environment) =>
  environment.events.filter(([name]) => name === "element").map(([, snapshot]) => snapshot);

const settleAll = async (source) => {
  for (const buffer of source.buffers) {
    if (buffer.updating) buffer.finish();
  }
  await tick();
};

test("a finite duration is set before the first append", async () => {
  const environment = makeEnvironment();
  environment.controller.open(specs);
  environment.controller.setTimeline(120, null, null);
  environment.controller.append(1, 1, new Uint8Array([1]));
  const source = environment.sources[0];
  source.open();
  await tick();
  assert.deepEqual(source.durationWrites, [120]);
  assert.equal(source.buffers[0].calls.length, 1);
});

test("a duration change waits for the buffers to go idle", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.append(1, 1, new Uint8Array([1]));
  await tick();
  environment.controller.setTimeline(90, null, null);
  await tick();
  assert.deepEqual(source.durationWrites, []);
  source.buffers[0].ranges = [[0, 2]];
  source.buffers[0].finish();
  await tick();
  assert.deepEqual(source.durationWrites, [90]);
});

const openedWithDurationRemoval = async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.removesOnShorterDuration = true;
  environment.controller.append(1, 1, new Uint8Array([1]));
  environment.controller.append(2, 2, new Uint8Array([1]));
  await tick();
  for (const buffer of source.buffers) {
    buffer.ranges = [[0, 2]];
    buffer.finish();
  }
  await tick();
  environment.events.length = 0;
  environment.controller.setTimeline(2, null, null);
  assert.deepEqual(source.durationWrites, [2]);
  assert.deepEqual(source.buffers.map(({ updating }) => updating), [true, true]);
  return { environment, source };
};

test("end of stream follows the removal a browser starts when the duration shortens", async () => {
  const { environment, source } = await openedWithDurationRemoval();
  const [video, audio] = source.buffers;
  environment.controller.endOfStream();
  await tick();
  assert.equal(source.endCalls, 0);
  video.finish();
  await tick();
  assert.equal(source.endCalls, 0);
  audio.finish();
  await tick();
  assert.equal(source.endCalls, 1);
  assert.equal(environment.events.some(([name]) => name === "error"), false);
});

test("an append issued during a duration removal waits for it", async () => {
  const { environment, source } = await openedWithDurationRemoval();
  const video = source.buffers[0];
  const appends = () => video.calls.filter(([name]) => name === "append").length;
  environment.controller.append(3, 1, new Uint8Array([2]));
  await tick();
  assert.equal(appends(), 1);
  video.finish();
  await tick();
  assert.equal(appends(), 2);
  video.finish();
  await tick();
  assert.deepEqual(
    environment.events.filter(([name]) => name === "operation").map((event) => event.slice(1, 4)),
    [[3, 1, OperationOutcome.done]],
  );
  assert.equal(environment.events.some(([name]) => name === "error"), false);
});

test("a reset during a duration removal empties the buffers after it", async () => {
  const { environment, source } = await openedWithDurationRemoval();
  environment.controller.reset(2, null);
  await tick();
  assert.equal(source.buffers[0].calls.filter(([name]) => name === "remove").length, 0);
  await settleAll(source);
  assert.deepEqual(source.buffers[0].calls.at(-1), ["remove", 0, Infinity]);
  await settleAll(source);
  assert.equal(environment.events.some(([name]) => name === "error"), false);
});

test("a failed duration removal is a decode error", async () => {
  const { environment, source } = await openedWithDurationRemoval();
  source.buffers[0].dispatchEvent(new Event("error"));
  await settleAll(source);
  assert.deepEqual(
    environment.events.filter(([name]) => name === "error").map((event) => event[1]),
    [ElementErrorKind.decode],
  );
});

test("a failed duration removal after a decode failure is left to the element", async () => {
  const { environment, source } = await openedWithDurationRemoval();
  environment.element.error = { code: 3, message: "damaged picture" };
  source.buffers[0].dispatchEvent(new Event("error"));
  await settleAll(source);
  assert.equal(environment.events.some(([name]) => name === "error"), false);
});

test("a duration removal started by a positioned reset can still fail", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.removesOnShorterDuration = true;
  environment.controller.setTimeline(90, null, null);
  environment.controller.reset(2, 1);
  environment.controller.setTimeline(2, null, null);
  await tick();
  await settleAll(source);
  assert.deepEqual(source.durationWrites, [90, 2]);
  assert.deepEqual(source.buffers.map(({ updating }) => updating), [true, true]);
  source.buffers[0].dispatchEvent(new Event("error"));
  await settleAll(source);
  assert.deepEqual(
    environment.events.filter(([name]) => name === "error").map((event) => event[1]),
    [ElementErrorKind.decode],
  );
});

test("a shorter duration removes the media beyond it first", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  const video = source.buffers[0];
  video.ranges = [[0, 100]];
  environment.controller.setTimeline(60, null, null);
  await tick();
  assert.deepEqual(video.calls.at(-1), ["remove", 60, Infinity]);
  assert.deepEqual(source.durationWrites, []);
  video.ranges = [[0, 60]];
  video.finish();
  await tick();
  assert.deepEqual(source.durationWrites, [60]);
});

test("a trim reports where it cut even after a longer duration arrives", async () => {
  const environment = makeEnvironment({ managed: true, standard: false });
  const source = opened(environment);
  const video = source.buffers[0];
  video.ranges = [[0, 100]];
  environment.events.length = 0;
  environment.controller.setTimeline(60, null, null);
  environment.controller.setTimeline(100, null, null);
  await tick();
  video.ranges = [[0, 60]];
  video.dispatchEvent(new Event("bufferedchange"));
  video.finish();
  await tick();
  assert.deepEqual(
    environment.events.filter(([name]) => name === "buffered"),
    [["buffered", 1, [[0, 60]], 60]],
  );
  assert.equal(source.durationWrites.at(-1), 100);
});

test("a codec change survives a reset that replaces the one it waited for", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  const next = "video/mp4; codecs=\"hvc1.1.6.L93.B0\"";
  environment.controller.reset(2, 5);
  environment.controller.changeType(1, next);
  environment.controller.reset(3, 8);
  environment.controller.append(7, 1, new Uint8Array([9]));
  await tick();
  await settleAll(source);
  await settleAll(source);
  const issued = video.calls.map(([name]) => name).filter((name) => name !== "remove");
  assert.deepEqual(issued, ["changeType", "append"]);
  assert.deepEqual(video.calls.find(([name]) => name === "changeType"), ["changeType", next]);
});

test("codec changes issued during a reset keep their place between appends", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  environment.controller.reset(2, 5);
  environment.controller.append(7, 1, new Uint8Array([1]));
  environment.controller.changeType(1, "video/mp4; codecs=\"hvc1.1.6.L93.B0\"");
  environment.controller.append(8, 1, new Uint8Array([2]));
  for (let round = 0; round < 4; round++) await settleAll(source);
  const issued = video.calls.map(([name]) => name).filter((name) => name !== "remove");
  assert.deepEqual(issued, ["append", "changeType", "append"]);
});

test("a live range uses an infinite duration and a finite duration clears it", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.setTimeline(Infinity, 10, 40);
  await tick();
  assert.deepEqual(source.durationWrites, [Infinity]);
  assert.deepEqual(source.liveRangeCalls, [["set", 10, 40]]);
  environment.controller.setTimeline(Infinity, 20, 50);
  await tick();
  assert.deepEqual(source.liveRangeCalls, [["set", 10, 40], ["set", 20, 50]]);
  environment.controller.setTimeline(300, null, null);
  await tick();
  assert.deepEqual(source.liveRangeCalls.at(-1), ["clear"]);
  assert.equal(source.durationWrites.at(-1), 300);
});

test("a timeline with neither a duration nor a range changes nothing", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.controller.setTimeline(NaN, null, null);
  await tick();
  assert.deepEqual(source.durationWrites, []);
  assert.deepEqual(source.liveRangeCalls, []);
});

test("reset assigns the position after the removals and stamps the new epoch only then", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  await tick();
  environment.events.length = 0;
  environment.element.currentTime = 69;
  environment.controller.reset(2, 5);
  await tick();
  environment.element.dispatchEvent(new Event("timeupdate"));
  assert.equal(environment.element.currentTime, 69);
  assert.deepEqual(elementEvents(environment).filter((snapshot) => snapshot.epoch === 2), []);
  video.finish();
  audio.finish();
  await tick();
  assert.equal(environment.element.currentTime, 5);
  const stamped = elementEvents(environment).filter((snapshot) => snapshot.epoch === 2);
  assert.ok(stamped.length >= 1);
  assert.equal(stamped[0].currentTime, 5);
});

test("a reset without a position adopts the epoch at once", async () => {
  const environment = makeEnvironment();
  opened(environment);
  environment.events.length = 0;
  environment.element.currentTime = 12;
  environment.controller.reset(2, null);
  await tick();
  const snapshot = elementEvents(environment).at(-1);
  assert.equal(snapshot.epoch, 2);
  assert.equal(snapshot.currentTime, 12);
});

test("a seek the element could not take is assigned again once the target is seekable", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  const element = environment.element;
  let seekable = [];
  let position = 69;
  Object.defineProperty(element, "seekable", {
    get: () => ({
      length: seekable.length,
      start: (index) => seekable[index][0],
      end: (index) => seekable[index][1],
    }),
  });
  Object.defineProperty(element, "currentTime", {
    get: () => position,
    set: (value) => {
      if (seekable.length > 0) position = value;
    },
  });
  environment.controller.reset(2, 5);
  await tick();
  video.finish();
  audio.finish();
  await tick();
  assert.equal(position, 69);
  seekable = [[0, 100]];
  environment.controller.append(3, 1, new Uint8Array([1]));
  await tick();
  video.ranges = [[0, 2]];
  video.finish();
  await tick();
  assert.equal(position, 5);
});

test("a seek the element clamped is assigned again when it reports seeked", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const element = environment.element;
  let seekable = [[0, 3]];
  let position = 69;
  Object.defineProperty(element, "seekable", {
    get: () => ({
      length: seekable.length,
      start: (index) => seekable[index][0],
      end: (index) => seekable[index][1],
    }),
  });
  Object.defineProperty(element, "currentTime", {
    get: () => position,
    set: (value) => {
      position = Math.min(value, seekable[0][1]);
      element.seeking = true;
    },
  });
  environment.controller.reset(2, 5);
  await tick();
  await settleAll(source);
  assert.equal(position, 3);
  seekable = [[0, 100]];
  element.seeking = false;
  element.dispatchEvent(new Event("seeked"));
  assert.equal(position, 5);
});

const seekingElement = (environment, {
  position = 69, seekable = [[0, 100]], starts = true, announces = true,
} = {}) => {
  const element = environment.element;
  const assignments = [];
  let current = position;
  Object.defineProperty(element, "seekable", {
    get: () => ({
      length: seekable.length,
      start: (index) => seekable[index][0],
      end: (index) => seekable[index][1],
    }),
  });
  Object.defineProperty(element, "currentTime", {
    get: () => current,
    set: (value) => {
      current = value;
      assignments.push(value);
      if (!starts) return;
      element.seeking = true;
      if (announces) queueMicrotask(() => element.dispatchEvent(new Event("seeking")));
    },
  });
  Object.defineProperty(assignments, "advance", {
    value: (value) => {
      current = value;
    },
  });
  return assignments;
};

const removals = (buffer) => buffer.calls.filter(([name]) => name === "remove").length;

test("reset seeks ahead and empties the buffers once the element announces the seek", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  video.ranges = [[60, 72]];
  audio.ranges = [[60, 71]];
  const assignments = seekingElement(environment, { announces: false });
  await tick();
  environment.events.length = 0;
  environment.controller.reset(2, 5);
  assert.deepEqual(assignments, []);
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 0);
  assert.equal(removals(audio), 0);
  environment.element.dispatchEvent(new Event("pause"));
  environment.element.dispatchEvent(new Event("timeupdate"));
  await tick();
  assert.equal(removals(video), 0);
  assert.equal(removals(audio), 0);
  environment.element.dispatchEvent(new Event("seeking"));
  assert.equal(removals(video), 0);
  await tick();
  assert.equal(removals(video), 1);
  assert.equal(removals(audio), 1);
  const early = elementEvents(environment);
  assert.ok(early.length >= 1);
  assert.deepEqual(early.filter((snapshot) => snapshot.epoch === 2), []);
  video.ranges = [];
  video.finish();
  await tick();
  assert.deepEqual(elementEvents(environment).filter((snapshot) => snapshot.epoch === 2), []);
  audio.ranges = [];
  audio.finish();
  await tick();
  assert.deepEqual(assignments, [5]);
  const stamped = elementEvents(environment).filter((snapshot) => snapshot.epoch === 2);
  assert.ok(stamped.length >= 1);
  assert.equal(stamped[0].currentTime, 5);
  assert.equal(stamped[0].seeking, true);
  assert.deepEqual(
    environment.events.filter(([name]) => name === "buffered"),
    [["buffered", 1, []], ["buffered", 2, []]],
  );
});

test("a seek ahead that the element ends early and plays on from is not assigned again", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  video.ranges = [[60, 72]];
  audio.ranges = [[60, 71]];
  const assignments = seekingElement(environment);
  await tick();
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 1);
  environment.element.seeking = false;
  assignments.advance(5.004);
  environment.element.dispatchEvent(new Event("seeked"));
  video.ranges = [];
  video.finish();
  audio.ranges = [];
  audio.finish();
  await tick();
  await tick();
  assert.deepEqual(assignments, [5]);
  const stamped = elementEvents(environment).filter((snapshot) => snapshot.epoch === 2);
  assert.ok(stamped.length >= 1);
  assert.equal(stamped[0].seeking, false);
});

test("reset empties the buffers first when one track still holds the destination", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  video.ranges = [[60, 72]];
  audio.ranges = [[0, 10]];
  const assignments = seekingElement(environment);
  await tick();
  environment.events.length = 0;
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, []);
  assert.equal(removals(video), 1);
  video.ranges = [];
  video.finish();
  await tick();
  assert.deepEqual(assignments, []);
  audio.ranges = [];
  audio.finish();
  await tick();
  assert.deepEqual(assignments, [5]);
  const stamped = elementEvents(environment).filter((snapshot) => snapshot.epoch === 2);
  assert.equal(stamped[0].currentTime, 5);
});

test("a destination within half a second of buffered media counts as held", async () => {
  for (const [ranges, position, ahead] of [
    [[[5.4, 9]], 5, false],
    [[[0, 4.6]], 5, false],
    [[[5.6, 9]], 5, true],
    [[[0, 4.4]], 5, true],
    [[[0, 4.4], [5.6, 9]], 5, true],
  ]) {
    const environment = makeEnvironment();
    const source = opened(environment);
    source.durationValue = 100;
    source.buffers[0].ranges = ranges;
    const assignments = seekingElement(environment);
    environment.controller.reset(2, position);
    await tick();
    assert.deepEqual(assignments, ahead ? [position] : [], JSON.stringify(ranges));
    await settleAll(source);
    assert.deepEqual(assignments, [position], JSON.stringify(ranges));
  }
});

test("reset judges the destination only after an in-flight append has drained", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  const assignments = seekingElement(environment);
  environment.controller.append(1, 1, new Uint8Array([1]));
  await tick();
  assert.equal(video.updating, true);
  video.addEventListener("abort", () => {
    video.ranges = [[4, 6]];
  });
  environment.controller.reset(2, 5);
  assert.deepEqual(assignments, []);
  await tick();
  assert.equal(video.aborts, 1);
  assert.deepEqual(assignments, []);
  assert.equal(removals(video), 1);
  video.ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [5]);
});

test("a reset replaced while it drains never moves the playhead", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  source.buffers[0].ranges = [[60, 72]];
  const assignments = seekingElement(environment);
  await tick();
  environment.events.length = 0;
  environment.controller.reset(2, 5);
  environment.controller.reset(3, 8);
  await tick();
  assert.deepEqual(assignments, [8]);
  source.buffers[0].ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [8]);
  const epochs = new Set(elementEvents(environment).map((snapshot) => snapshot.epoch));
  assert.equal(epochs.has(2), false);
  assert.equal(elementEvents(environment).at(-1).epoch, 3);
});

test("a reset replaced after it sought ahead is never stamped", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  video.ranges = [[60, 72]];
  const assignments = seekingElement(environment);
  await tick();
  environment.events.length = 0;
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  environment.controller.reset(3, 62);
  await tick();
  assert.deepEqual(assignments, [5]);
  video.finish();
  audio.finish();
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 2);
  video.ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [5, 62]);
  const epochs = new Set(elementEvents(environment).map((snapshot) => snapshot.epoch));
  assert.equal(epochs.has(2), false);
  const last = elementEvents(environment).at(-1);
  assert.equal(last.epoch, 3);
  assert.equal(last.currentTime, 62);
});

test("a reset replaced before the element announced its seek empties nothing of its own", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  video.ranges = [[60, 72]];
  const assignments = seekingElement(environment, { announces: false });
  await tick();
  environment.events.length = 0;
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 0);
  environment.controller.reset(3, 62);
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 1);
  assert.equal(removals(audio), 1);
  environment.element.dispatchEvent(new Event("seeking"));
  await tick();
  assert.equal(removals(video), 1);
  video.ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [5, 62]);
  assert.equal(removals(video), 1);
  const epochs = new Set(elementEvents(environment).map((snapshot) => snapshot.epoch));
  assert.equal(epochs.has(2), false);
  assert.equal(elementEvents(environment).at(-1).epoch, 3);
});

test("a seek ahead that ends without being announced is assigned again after the removals", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  video.ranges = [[60, 72]];
  const assignments = seekingElement(environment, { announces: false });
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  assert.equal(removals(video), 0);
  environment.element.seeking = false;
  environment.element.dispatchEvent(new Event("timeupdate"));
  await tick();
  assert.equal(removals(video), 1);
  video.ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [5, 5]);
  assert.equal(elementEvents(environment).at(-1).epoch, 2);
});

test("the snapshot timer notices a seek ahead that ended without any event", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  video.ranges = [[60, 72]];
  const assignments = seekingElement(environment, { announces: false });
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  environment.intervals[0].callback();
  await tick();
  assert.equal(removals(video), 0);
  environment.element.seeking = false;
  environment.intervals[0].callback();
  await tick();
  assert.equal(removals(video), 1);
  video.ranges = [];
  await settleAll(source);
  assert.deepEqual(assignments, [5, 5]);
});

test("closing while a reset waits for the seek to be announced empties nothing", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video] = source.buffers;
  video.ranges = [[60, 72]];
  const assignments = seekingElement(environment, { announces: false });
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  environment.controller.close();
  environment.element.dispatchEvent(new Event("seeking"));
  await tick();
  assert.equal(removals(video), 0);
  assert.deepEqual(assignments, [5]);
});

test("a seek ahead that the element does not start is assigned again after the removals", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  source.buffers[0].ranges = [[60, 72]];
  const assignments = seekingElement(environment, { starts: false });
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, [5]);
  await settleAll(source);
  assert.deepEqual(assignments, [5, 5]);
});

test("a destination outside the seekable range waits for the removals", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  source.buffers[0].ranges = [[60, 72]];
  const assignments = seekingElement(environment, { seekable: [[60, 72]] });
  environment.controller.reset(2, 5);
  await tick();
  assert.deepEqual(assignments, []);
  await settleAll(source);
  assert.deepEqual(assignments, [5]);
});

test("appends issued during a reset run after it", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  source.durationValue = 100;
  const [video, audio] = source.buffers;
  environment.controller.reset(2, 5);
  environment.controller.append(7, 1, new Uint8Array([9]));
  await tick();
  assert.equal(video.calls.filter(([name]) => name === "append").length, 0);
  await settleAll(source);
  await settleAll(source);
  assert.equal(video.calls.filter(([name]) => name === "append").length, 1);
  assert.equal(audio.calls.filter(([name]) => name === "append").length, 0);
});

test("a reset before the media source has a duration needs no removal", async () => {
  const environment = makeEnvironment();
  const source = opened(environment);
  environment.events.length = 0;
  environment.element.currentTime = 12;
  environment.controller.reset(2, 5);
  await tick();
  assert.equal(source.buffers[0].calls.filter(([name]) => name === "remove").length, 0);
  assert.equal(environment.element.currentTime, 5);
  assert.equal(elementEvents(environment).at(-1).epoch, 2);
});

const lastElement = (environment) => environment.events.filter(([name]) => name === "element").at(-1)?.[1];

const resize = (environment, width, height, { device = true, index = 0 } = {}) => {
  const entry = device
    ? { devicePixelContentBoxSize: [{ inlineSize: width, blockSize: height }] }
    : { contentRect: { width, height } };
  environment.observers[index].callback([entry]);
};

test("the display box is observed in device pixels and reported with the video height", () => {
  const environment = makeEnvironment();
  opened(environment);
  assert.equal(environment.observers.length, 1);
  assert.deepEqual(environment.observers[0].observed, [[environment.element, { box: "device-pixel-content-box" }]]);
  environment.element.videoHeight = 1080;
  resize(environment, 1280, 720);
  assert.deepEqual(
    [lastElement(environment).displayWidth, lastElement(environment).displayHeight, lastElement(environment).videoHeight],
    [1280, 720, 1080],
  );
  resize(environment, 640, 360);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [640, 360]);
});

test("a vertical writing mode reports physical device pixel dimensions", () => {
  const environment = makeEnvironment();
  environment.api.getComputedStyle = () => ({ writingMode: "vertical-rl" });
  opened(environment);
  resize(environment, 360, 640);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [640, 360]);
});

test("a browser without device pixel boxes gets the content rectangle times the pixel ratio", () => {
  const environment = makeEnvironment();
  environment.FakeResizeObserver.supportsBox = false;
  environment.api.devicePixelRatio = 1.5;
  opened(environment);
  assert.deepEqual(environment.observers[0].observed, [[environment.element, undefined]]);
  resize(environment, 641, 361, { device: false });
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [962, 542]);
});

test("the initial layout size is reported before the observer fires", () => {
  const environment = makeEnvironment();
  environment.element.clientWidth = 800;
  environment.element.clientHeight = 450;
  environment.api.devicePixelRatio = 2;
  opened(environment);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [1600, 900]);
});

test("a change of the device pixel ratio rescales a content rectangle and watches the new ratio", () => {
  const environment = makeEnvironment();
  environment.FakeResizeObserver.supportsBox = false;
  opened(environment);
  resize(environment, 400, 300, { device: false });
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [400, 300]);
  assert.equal(environment.queries.length, 1);
  assert.equal(environment.queries[0].media, "(resolution: 1dppx)");
  environment.api.devicePixelRatio = 2;
  environment.queries[0].dispatchEvent(new Event("change"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [800, 600]);
  assert.equal(environment.queries[0].active, 0);
  assert.equal(environment.queries.length, 2);
  assert.equal(environment.queries[1].media, "(resolution: 2dppx)");
  assert.equal(environment.queries[1].active, 1);
});

test("the box is unknown while the document is hidden and returns when it is visible again", () => {
  const environment = makeEnvironment();
  opened(environment);
  resize(environment, 640, 360);
  environment.document.visibilityState = "hidden";
  environment.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  resize(environment, 320, 180);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  environment.document.visibilityState = "visible";
  environment.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [320, 180]);
});

test("an empty box is unknown and a half empty box is not reported", () => {
  const environment = makeEnvironment();
  opened(environment);
  resize(environment, 640, 360);
  resize(environment, 0, 0);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  resize(environment, 640, 360);
  resize(environment, 640, 0);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  resize(environment, 0.2, 0.2, { device: false });
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
});

test("a snapshot is sent only when the box changes and only after the source opened", () => {
  const environment = makeEnvironment();
  environment.controller.open(specs);
  resize(environment, 640, 360);
  assert.equal(environment.events.filter(([name]) => name === "element").length, 0);
  environment.sources[0].open();
  assert.equal(lastElement(environment).displayWidth, 640);
  environment.events.length = 0;
  resize(environment, 640, 360);
  assert.equal(environment.events.length, 0);
  resize(environment, 641, 360);
  assert.equal(environment.events.length, 1);
});

test("picture in picture reports its window size times the pixel ratio and follows its resizes", () => {
  const environment = makeEnvironment();
  environment.api.devicePixelRatio = 2;
  opened(environment);
  resize(environment, 1000, 600);
  const pipWindow = new CountedTarget();
  pipWindow.width = 320;
  pipWindow.height = 180;
  const enter = new Event("enterpictureinpicture");
  enter.pictureInPictureWindow = pipWindow;
  environment.element.dispatchEvent(enter);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [640, 360]);
  assert.equal(pipWindow.active, 1);
  pipWindow.width = 400;
  pipWindow.height = 225;
  pipWindow.dispatchEvent(new Event("resize"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [800, 450]);
  environment.element.dispatchEvent(new Event("leavepictureinpicture"));
  assert.equal(pipWindow.active, 0);
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [1000, 600]);
  pipWindow.width = 100;
  pipWindow.dispatchEvent(new Event("resize"));
  assert.equal(lastElement(environment).displayWidth, 1000);
});

test("the display box is unknown while the page is hidden even in picture in picture", () => {
  const environment = makeEnvironment();
  opened(environment);
  const pipWindow = new CountedTarget();
  pipWindow.width = 320;
  pipWindow.height = 180;
  const enter = new Event("enterpictureinpicture");
  enter.pictureInPictureWindow = pipWindow;
  environment.element.dispatchEvent(enter);
  environment.document.visibilityState = "hidden";
  environment.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  pipWindow.width = 400;
  pipWindow.dispatchEvent(new Event("resize"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
  environment.document.visibilityState = "visible";
  environment.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [400, 180]);
});

test("closing releases the observers and every display listener", () => {
  const environment = makeEnvironment();
  opened(environment);
  const pipWindow = new CountedTarget();
  pipWindow.width = 320;
  pipWindow.height = 180;
  const enter = new Event("enterpictureinpicture");
  enter.pictureInPictureWindow = pipWindow;
  environment.element.dispatchEvent(enter);
  assert.equal(environment.document.active, 1);
  assert.equal(environment.queries[0].active, 1);
  environment.controller.close();
  assert.equal(environment.observers[0].disconnected, true);
  assert.equal(environment.document.active, 0);
  assert.equal(environment.queries[0].active, 0);
  assert.equal(pipWindow.active, 0);
  environment.events.length = 0;
  resize(environment, 10, 10);
  assert.equal(environment.events.length, 0);
});

test("a page without a resize observer or media queries reports an unknown box", () => {
  const environment = makeEnvironment();
  delete environment.api.ResizeObserver;
  delete environment.api.matchMedia;
  opened(environment);
  environment.element.dispatchEvent(new Event("timeupdate"));
  assert.deepEqual([lastElement(environment).displayWidth, lastElement(environment).displayHeight], [0, 0]);
});
