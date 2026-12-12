import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import {
  createEvidenceRecorder,
  evidenceBound,
  evidenceMediaEvents,
  formatEvidenceHeader,
  formatEvidenceRecord,
  staleFrame,
} from "./evidence.mjs";

const golden = readFileSync(
  fileURLToPath(new URL("../tools/evidence/testdata/golden_log.jsonl", import.meta.url)),
  "utf8",
)
  .trim()
  .split("\n");

function goldenLine(kind, containing = "") {
  const line = golden.find((entry) => entry.includes(`"kind":"${kind}"`) && entry.includes(containing));
  assert.ok(line, `${kind} ${containing}`);
  return line;
}

class FakeVideo extends EventTarget {
  constructor() {
    super();
    this.currentTime = 0;
    this.videoWidth = 192;
    this.videoHeight = 128;
    this.callbacks = new Map();
    this.nextCallback = 1;
    this.cancelled = [];
    this.listeners = 0;
  }

  addEventListener(type, listener, options) {
    this.listeners += 1;
    super.addEventListener(type, listener, options);
  }

  removeEventListener(type, listener, options) {
    this.listeners -= 1;
    super.removeEventListener(type, listener, options);
  }

  requestVideoFrameCallback(callback) {
    const id = this.nextCallback;
    this.nextCallback += 1;
    this.callbacks.set(id, callback);
    return id;
  }

  cancelVideoFrameCallback(id) {
    this.cancelled.push(id);
    this.callbacks.delete(id);
  }

  emit(type) {
    this.dispatchEvent(new Event(type));
  }

  present(metadata, now = 0) {
    const pending = [...this.callbacks.entries()];
    this.callbacks.clear();
    for (const [, callback] of pending) {
      callback(now, metadata);
    }
  }
}

function clockAt(values) {
  let index = 0;
  return () => values[Math.min(index++, values.length - 1)];
}

const stampWord = (stream, frame) => ((0x80000000 | (stream << 24) | frame) >>> 0);

test("formats the records of the web producer as the golden log formats them", () => {
  assert.equal(formatEvidenceHeader("umbra"), golden[0]);
  assert.equal(formatEvidenceHeader(), '{"schema":1,"kind":"header","producer":"web"}');
  assert.equal(
    formatEvidenceRecord({
      t: 10000,
      kind: "video_presented",
      ticket: 1,
      track: 1,
      pts_us: 0,
      clock_us: 120,
      duration_us: 33333,
      stream: 2,
      frame: 0,
    }),
    goldenLine("video_presented", '"frame":0'),
  );
  assert.equal(
    formatEvidenceRecord({ t: 2000, kind: "media_event", event: "loadstart", current_time_us: 0 }),
    goldenLine("media_event", "loadstart"),
  );
  assert.equal(
    formatEvidenceRecord({
      t: 200000000,
      kind: "seek",
      ticket: 2,
      mode: "accurate",
      target_us: 5000000,
      resolved_us: 5000000,
    }),
    goldenLine("seek"),
  );
  assert.equal(formatEvidenceRecord({ t: 265000000, kind: "lost", count: 3 }), goldenLine("lost"));
});

test("writes presented_frames last and leaves out what is unknown", () => {
  assert.equal(
    formatEvidenceRecord({
      t: 5,
      kind: "video_presented",
      ticket: 0,
      pts_us: 40000,
      stream: undefined,
      frame: null,
      presented_frames: 7,
    }),
    '{"t":5,"kind":"video_presented","pts_us":40000,"presented_frames":7}',
  );
  assert.throws(() => formatEvidenceRecord({ t: 1, kind: "clock" }), RangeError);
});

test("records a frame with its stamp, display time, media time and frame counter", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, {
    now: () => 0,
    readStamp: () => stampWord(3, 25),
  });
  video.present({ mediaTime: 1, expectedDisplayTime: 2500.5, presentedFrames: 26 });
  assert.deepEqual(recorder.lines(), [
    '{"schema":1,"kind":"header","producer":"web"}',
    '{"t":2500500000,"kind":"video_presented","ticket":1,"pts_us":1000000,"stream":3,"frame":25,"presented_frames":26}',
  ]);
  recorder.stop();
});

test("writes a frame without a readable stamp with no stream or frame", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  video.present({ mediaTime: 0.04, expectedDisplayTime: 10, presentedFrames: 1 });
  assert.deepEqual(recorder.lines().slice(1), [
    '{"t":10000000,"kind":"video_presented","ticket":1,"pts_us":40000,"presented_frames":1}',
  ]);
  recorder.stop();
});

test("writes no record for a frame whose stamp was read from a newer frame", () => {
  const video = new FakeVideo();
  const reads = [staleFrame, stampWord(3, 26)];
  const recorder = createEvidenceRecorder(video, {
    now: () => 0,
    readStamp: () => reads.shift(),
  });
  video.present({ mediaTime: 1, expectedDisplayTime: 10, presentedFrames: 26 });
  video.present({ mediaTime: 1.04, expectedDisplayTime: 50, presentedFrames: 27 });
  assert.deepEqual(recorder.lines().slice(1), [
    '{"t":50000000,"kind":"video_presented","ticket":1,"pts_us":1040000,"stream":3,"frame":26,"presented_frames":27}',
  ]);
  assert.equal(video.callbacks.size, 1);
  recorder.stop();
});

test("falls back to the callback time when the browser gives no display time", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  video.present({ mediaTime: 0, presentedFrames: 1 }, 12.25);
  assert.match(recorder.lines()[1], /^\{"t":12250000,/);
  recorder.stop();
});

test("asks for the next frame after each one", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  for (let frame = 0; frame < 3; frame += 1) {
    assert.equal(video.callbacks.size, 1);
    video.present({ mediaTime: frame / 25, expectedDisplayTime: frame, presentedFrames: frame + 1 });
  }
  assert.equal(recorder.lines().length, 4);
  recorder.stop();
});

test("records the element events with currentTime and a seek with a new ticket", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, {
    now: clockAt([1, 2, 3, 4, 5, 6]),
    readStamp: () => null,
  });
  video.emit("play");
  video.currentTime = 1.03;
  video.emit("seeking");
  video.emit("seeked");
  video.present({ mediaTime: 1.03, expectedDisplayTime: 9, presentedFrames: 4 });
  assert.deepEqual(recorder.lines().slice(1), [
    '{"t":1000000,"kind":"media_event","event":"play","current_time_us":0}',
    '{"t":2000000,"kind":"seek","ticket":2,"mode":"accurate","target_us":1030000}',
    '{"t":2000000,"kind":"media_event","event":"seeking","current_time_us":1030000}',
    '{"t":3000000,"kind":"media_event","event":"seeked","current_time_us":1030000}',
    '{"t":9000000,"kind":"video_presented","ticket":2,"pts_us":1030000,"presented_frames":4}',
  ]);
  recorder.stop();
});

test("each seek starts a ticket and frames carry the ticket current when they were seen", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  video.present({ mediaTime: 0, expectedDisplayTime: 1, presentedFrames: 1 });
  video.emit("seeking");
  video.present({ mediaTime: 0.5, expectedDisplayTime: 2, presentedFrames: 2 });
  video.emit("seeking");
  video.present({ mediaTime: 0.9, expectedDisplayTime: 3, presentedFrames: 3 });
  const tickets = recorder
    .lines()
    .map((line) => JSON.parse(line))
    .filter((record) => record.kind === "video_presented")
    .map((record) => record.ticket);
  assert.deepEqual(tickets, [1, 2, 3]);
  recorder.stop();
});

test("uses the callback clock and current seek ticket for negative frame metadata times", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 12, readStamp: () => stampWord(1, 25) });
  video.currentTime = 1;
  video.emit("seeking");
  video.present({
    mediaTime: 1, expectedDisplayTime: -500, presentationTime: -501, presentedFrames: 26,
  }, 14);
  const frame = JSON.parse(recorder.lines().at(-1));
  assert.equal(frame.t, 14000000);
  assert.equal(frame.ticket, 2);
  assert.equal(frame.frame, 25);
  recorder.stop();
});

test("a frame composited before a seek keeps the ticket it was composited under", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, {
    now: clockAt([100, 200]),
    readStamp: () => null,
  });
  video.emit("seeking");
  video.present({ mediaTime: 0.52, expectedDisplayTime: 210, presentationTime: 90, presentedFrames: 13 });
  video.present({ mediaTime: 0.2, expectedDisplayTime: 230, presentationTime: 150, presentedFrames: 14 });
  video.emit("seeking");
  video.present({ mediaTime: 0.24, expectedDisplayTime: 260, presentationTime: 160, presentedFrames: 15 });
  video.present({ mediaTime: 0.28, expectedDisplayTime: 280, presentedFrames: 16 });
  const tickets = recorder
    .lines()
    .slice(1)
    .map((line) => JSON.parse(line))
    .filter((record) => record.kind === "video_presented")
    .map((record) => record.ticket);
  assert.deepEqual(tickets, [1, 2, 2, 3]);
  recorder.stop();
});

test("returns the header once and each record once", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  video.emit("play");
  assert.equal(recorder.lines().length, 2);
  assert.deepEqual(recorder.lines(), []);
  video.emit("pause");
  assert.equal(recorder.lines().length, 1);
  recorder.stop();
});

test("counts the records that the bound refused in one lost record", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, {
    bound: 3,
    now: clockAt([1, 2, 3, 4, 5, 6, 7, 8]),
    readStamp: () => null,
  });
  for (let index = 0; index < 5; index += 1) {
    video.emit("timeupdate");
  }
  const lines = recorder.lines();
  assert.equal(lines.length, 1 + 3 + 1);
  assert.equal(lines.at(-1), '{"t":6000000,"kind":"lost","count":2}');
  video.emit("timeupdate");
  assert.equal(recorder.lines().length, 1);
  recorder.stop();
});

test("keeps the default bound at 4096 records between reads", () => {
  assert.equal(evidenceBound, 4096);
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  for (let index = 0; index < evidenceBound + 10; index += 1) {
    video.emit("timeupdate");
  }
  const lines = recorder.lines();
  assert.equal(lines.length, 1 + evidenceBound + 1);
  assert.equal(JSON.parse(lines.at(-1)).count, 10);
  recorder.stop();
});

test("adds no listener and no callback until it is created, and stop removes them all", () => {
  const video = new FakeVideo();
  assert.equal(video.listeners, 0);
  assert.equal(video.callbacks.size, 0);
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  assert.equal(video.listeners, evidenceMediaEvents.length + 1);
  assert.equal(video.callbacks.size, 1);
  video.present({ mediaTime: 0, expectedDisplayTime: 1, presentedFrames: 1 });
  assert.equal(video.callbacks.size, 1);
  recorder.stop();
  assert.equal(video.listeners, 0);
  assert.equal(video.callbacks.size, 0);
  assert.equal(video.cancelled.length, 1);
  recorder.stop();
  assert.equal(video.cancelled.length, 1);
});

test("ignores events and frames that arrive after stop", () => {
  const video = new FakeVideo();
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  const frame = [...video.callbacks.values()][0];
  recorder.stop();
  video.emit("play");
  frame(0, { mediaTime: 0, expectedDisplayTime: 1, presentedFrames: 1 });
  assert.equal(video.callbacks.size, 0);
  assert.deepEqual(recorder.lines(), ['{"schema":1,"kind":"header","producer":"web"}']);
});

test("works on an element without requestVideoFrameCallback and records only events", () => {
  const video = new EventTarget();
  video.currentTime = 0;
  const recorder = createEvidenceRecorder(video, { now: () => 0, readStamp: () => null });
  video.dispatchEvent(new Event("play"));
  assert.equal(recorder.lines().length, 2);
  recorder.stop();
});

test("the default reader draws the top-left quarter and reads the stamp from its pixels", async () => {
  const { createCanvasStampReader } = await import("./evidence.mjs");
  const word = stampWord(2, 9);
  const size = 128;
  const draws = [];
  const createCanvas = () => ({
    getContext(kind, settings) {
      assert.equal(kind, "2d");
      assert.deepEqual(settings, { willReadFrequently: true });
      return {
        drawImage(...args) {
          draws.push(args);
        },
        getImageData() {
          const data = new Uint8ClampedArray(size * size * 4);
          for (let y = 0; y < size; y += 1) {
            for (let x = 0; x < size; x += 1) {
              const cell = Math.floor(y / 16) * 8 + Math.floor(x / 16);
              const light =
                cell < 32 ? (word >>> (31 - cell)) & 1 : 1 - ((word >>> (63 - cell)) & 1);
              const offset = (y * size + x) * 4;
              data.fill(light ? 255 : 0, offset, offset + 3);
              data[offset + 3] = 255;
            }
          }
          return { data };
        },
      };
    },
  });
  const read = createCanvasStampReader({ createCanvas });
  assert.equal(read({ videoWidth: 192, videoHeight: 128 }), word);
  assert.deepEqual(draws[0].slice(1), [0, 0, 96, 64, 0, 0, size, size]);
  assert.equal(read({ videoWidth: 63, videoHeight: 128 }), null);
  assert.equal(read({ videoWidth: 0, videoHeight: 0 }), null);
  assert.equal(draws.length, 1);
});

test("the default reader refuses a frame that is not the one the callback describes", async () => {
  const { createCanvasStampReader } = await import("./evidence.mjs");
  const word = stampWord(2, 9);
  const size = 128;
  const draws = [];
  const createCanvas = () => ({
    getContext() {
      return {
        drawImage(...args) {
          draws.push(args);
        },
        getImageData() {
          const data = new Uint8ClampedArray(size * size * 4);
          for (let y = 0; y < size; y += 1) {
            for (let x = 0; x < size; x += 1) {
              const cell = Math.floor(y / 16) * 8 + Math.floor(x / 16);
              const light =
                cell < 32 ? (word >>> (31 - cell)) & 1 : 1 - ((word >>> (63 - cell)) & 1);
              data.fill(light ? 255 : 0, (y * size + x) * 4, (y * size + x) * 4 + 3);
              data[(y * size + x) * 4 + 3] = 255;
            }
          }
          return { data };
        },
      };
    },
  });
  const closed = [];
  const capture = (timestamp) => () => ({ timestamp, close: () => closed.push(timestamp) });
  const video = { videoWidth: 192, videoHeight: 128 };
  const matching = createCanvasStampReader({ createCanvas, captureFrame: capture(1000000) });
  assert.equal(matching(video, { mediaTime: 1 }), word);
  assert.equal(draws.length, 1);
  assert.equal(draws[0][0].timestamp, 1000000);
  assert.deepEqual(closed, [1000000]);
  const late = createCanvasStampReader({ createCanvas, captureFrame: capture(1040000) });
  assert.equal(late(video, { mediaTime: 1 }), staleFrame);
  assert.equal(draws.length, 1);
  assert.deepEqual(closed, [1000000, 1040000]);
  const withoutCapture = createCanvasStampReader({ createCanvas, captureFrame: () => null });
  assert.equal(withoutCapture(video, { mediaTime: 1 }), word);
  assert.equal(draws[1][0], video);
  assert.equal(withoutCapture(video), word);
  assert.equal(draws[2][0], video);
  const drawVideo = createCanvasStampReader({
    createCanvas, captureFrame: capture(1000000), drawVideoElement: true,
  });
  assert.equal(drawVideo(video, { mediaTime: 1 }), word);
  assert.equal(drawVideo(video, { mediaTime: 1.04 }), staleFrame);
  assert.equal(draws.length, 4);
  assert.equal(draws[3][0], video);
  assert.deepEqual(closed, [1000000, 1040000, 1000000, 1000000]);
});
