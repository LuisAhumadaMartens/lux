import assert from "node:assert/strict";
import { test } from "node:test";
import { SourceBufferQueue } from "./source_buffer_queue.mjs";

class FakeSourceBuffer extends EventTarget {
  updating = false;
  calls = [];
  ranges = [];
  quotaFailures = 0;
  timestampOffset = 0;

  get buffered() {
    return {
      length: this.ranges.length,
      start: (index) => this.ranges[index][0],
      end: (index) => this.ranges[index][1],
    };
  }

  appendBuffer(bytes) {
    this.calls.push(["append", bytes]);
    if (this.quotaFailures > 0) {
      this.quotaFailures--;
      throw new DOMException("full", "QuotaExceededError");
    }
    this.updating = true;
  }

  remove(start, end) {
    this.calls.push(["remove", start, end]);
    this.updating = true;
  }

  changeType(type) {
    this.calls.push(["changeType", type]);
  }

  finish(event) {
    this.updating = false;
    if (event) this.dispatchEvent(new Event(event));
    this.dispatchEvent(new Event("updateend"));
  }
}

const tick = () => new Promise((resolve) => setImmediate(resolve));
const makeQueue = (buffer) => new SourceBufferQueue(buffer, {
  currentTime: () => 30,
  backBufferSeconds: 10,
});

test("serialises updates and synchronous configuration changes", async () => {
  const buffer = new FakeSourceBuffer();
  const queue = makeQueue(buffer);
  const bytes = new Uint8Array([1]);
  const first = queue.append(bytes);
  const type = queue.changeType("video/mp4");
  const offset = queue.setTimestampOffset(5);
  const removal = queue.remove(0, 3);
  await tick();
  assert.deepEqual(buffer.calls, [["append", bytes]]);
  buffer.finish();
  await tick();
  assert.equal(buffer.timestampOffset, 5);
  assert.deepEqual(buffer.calls, [["append", bytes], ["changeType", "video/mp4"], ["remove", 0, 3]]);
  buffer.finish();
  await Promise.all([first, type, offset, removal]);
});

test("evicts only behind the back-buffer goal and retries a quota failure", async () => {
  const buffer = new FakeSourceBuffer();
  buffer.ranges = [[2, 10], [12, 45]];
  buffer.quotaFailures = 1;
  const bytes = new Uint8Array([2]);
  const result = makeQueue(buffer).append(bytes);
  await tick();
  assert.deepEqual(buffer.calls, [["append", bytes], ["remove", 2, 20]]);
  buffer.finish();
  await tick();
  assert.deepEqual(buffer.calls.at(-1), ["append", bytes]);
  buffer.finish();
  await result;
});

test("reports quota failures when eviction is impossible or retry fails", async () => {
  const buffer = new FakeSourceBuffer();
  buffer.ranges = [[21, 40]];
  buffer.quotaFailures = 1;
  await assert.rejects(makeQueue(buffer).append(new Uint8Array()), { name: "QuotaExceededError" });
  assert.equal(buffer.calls.length, 1);
  buffer.ranges = [[0, 5]];
  buffer.quotaFailures = 2;
  const result = makeQueue(buffer).append(new Uint8Array());
  await tick();
  assert.deepEqual(buffer.calls.at(-1), ["remove", 0, 5]);
  buffer.finish();
  await assert.rejects(result, { name: "QuotaExceededError" });
});

test("waits for updateend after errors and continues the queue", async () => {
  for (const event of ["error", "abort"]) {
    const buffer = new FakeSourceBuffer();
    const queue = makeQueue(buffer);
    const failed = queue.append(new Uint8Array());
    const rejected = assert.rejects(failed, /SourceBuffer update/);
    const next = queue.changeType("video/mp4");
    await tick();
    buffer.dispatchEvent(new Event(event));
    await tick();
    assert.equal(buffer.calls.length, 1);
    buffer.finish();
    await rejected;
    await next;
    assert.deepEqual(buffer.calls.at(-1), ["changeType", "video/mp4"]);
  }
});

test("disposal rejects active and queued operations without aborting the buffer", async () => {
  const buffer = new FakeSourceBuffer();
  const queue = makeQueue(buffer);
  const active = assert.rejects(queue.append(new Uint8Array()), /disposed/);
  const pending = assert.rejects(queue.changeType("video/mp4"), /disposed/);
  await tick();
  queue.dispose();
  queue.dispose();
  await Promise.all([active, pending]);
  buffer.finish();
  await assert.rejects(queue.remove(0, 1), /disposed/);
  assert.equal(buffer.calls.length, 1);
});

test("disposal after eviction prevents a quota retry", async () => {
  const buffer = new FakeSourceBuffer();
  buffer.ranges = [[0, 30]];
  buffer.quotaFailures = 1;
  const queue = makeQueue(buffer);
  const result = assert.rejects(queue.append(new Uint8Array()), /disposed/);
  await tick();
  assert.equal(buffer.calls.at(-1)[0], "remove");
  buffer.finish();
  queue.dispose();
  await result;
  assert.equal(buffer.calls.length, 2);
});

test("an eviction failure reaches the append caller without retrying", async () => {
  const buffer = new FakeSourceBuffer();
  buffer.ranges = [[0, 30]];
  buffer.quotaFailures = 1;
  const result = assert.rejects(makeQueue(buffer).append(new Uint8Array()), /update failed/);
  await tick();
  buffer.finish("error");
  await result;
  assert.equal(buffer.calls.length, 2);
});

test("rejects invalid configuration and external updates", async () => {
  const buffer = new FakeSourceBuffer();
  assert.throws(() => new SourceBufferQueue(buffer, {
    currentTime: () => 0, backBufferSeconds: -1,
  }), TypeError);
  buffer.updating = true;
  await assert.rejects(makeQueue(buffer).append(new Uint8Array()), /outside the queue/);
});

test("can pass quota failures through without evicting", async () => {
  const buffer = new FakeSourceBuffer();
  buffer.ranges = [[0, 50]];
  buffer.quotaFailures = 1;
  const queue = new SourceBufferQueue(buffer, {
    currentTime: () => 40,
    backBufferSeconds: 5,
    evictOnQuota: false,
  });
  await assert.rejects(queue.append(new Uint8Array([1])), { name: "QuotaExceededError" });
  assert.deepEqual(buffer.calls.map((call) => call[0]), ["append"]);
});
