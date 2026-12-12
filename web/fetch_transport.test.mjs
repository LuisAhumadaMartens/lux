import assert from "node:assert/strict";
import test from "node:test";

import "./fetch_transport.mjs";

const { createFetchTransport } = globalThis.LuxFetchTransport;

function recorder() {
  const events = [];
  let endedResolve;
  const ended = new Promise(resolve => { endedResolve = resolve; });
  return {
    events,
    ended,
    callbacks: {
      response: value => events.push(["response", value]),
      chunk: (value, time) => events.push(["chunk", Array.from(value), time]),
      complete: value => events.push(["complete", value]),
      error: (code, detail) => events.push(["error", code, detail]),
      ended: () => endedResolve()
    }
  };
}

function response({ status = 200, url = "https://cdn.example/final", headers = [], body } = {}) {
  return {
    status,
    url,
    headers: new Headers(headers),
    body,
    ok: status >= 200 && status < 300
  };
}

function request(extra = {}) {
  return {
    url: "https://media.example/segment",
    method: "GET",
    headers: [],
    range: null,
    body: null,
    includeCredentials: false,
    connectTimeoutMs: 1000,
    maxRedirects: 20,
    priority: "normal",
    ...extra
  };
}

test("streams chunks before completion and reports final response metrics", async () => {
  let releaseSecond;
  let secondRequestedResolve;
  const secondRequested = new Promise(resolve => { secondRequestedResolve = resolve; });
  let reads = 0;
  const body = { getReader: () => ({
    read() {
      reads += 1;
      if (reads === 1) return Promise.resolve({ value: new Uint8Array([1, 2]), done: false });
      if (reads === 3) return Promise.resolve({ done: true });
      secondRequestedResolve();
      return new Promise(resolve => { releaseSecond = () => resolve({
        value: new Uint8Array([3]),
        done: false
      }); });
    },
    cancel() { return Promise.resolve(); }
  }) };
  const transport = createFetchTransport(async () => response({
    status: 206,
    url: "https://cdn.example/redirected",
    headers: [["content-range", "bytes 5-7/8"]],
    body
  }));
  const result = recorder();
  const handle = transport.start(request({ range: { offset: 5, length: 3 } }), result.callbacks);
  await secondRequested;
  assert.deepEqual(result.events.map(event => event[0]), ["response", "chunk"]);
  assert.equal(result.events[0][1].status, 206);
  assert.equal(result.events[0][1].finalUrl, "https://cdn.example/redirected");
  releaseSecond();
  await handle.completion;
  await result.ended;
  assert.deepEqual(result.events.map(event => event[0]), ["response", "chunk", "chunk", "complete"]);
  assert.deepEqual(result.events[2][1], [3]);
  assert.equal(result.events[3][1].bodyBytes, 3);
  assert.equal(result.events[3][1].coarseTiming, true);
});

test("applies range, credentials, priority and request hooks", async () => {
  let observed;
  const transport = createFetchTransport(async (url, init) => {
    observed = { url, init };
    return response({ body: null });
  }, {
    usePriorityHints: true,
    requestHook: async ({ url, init }) => ({
      url: `${url}?signed=1`,
      init: { headers: new Headers([...init.headers, ["x-token", "signed"]]) }
    })
  });
  const result = recorder();
  const handle = transport.start(request({
    range: { offset: 0 },
    includeCredentials: true,
    priority: "high"
  }), result.callbacks);
  await handle.completion;
  await result.ended;
  assert.equal(observed.url, "https://media.example/segment?signed=1");
  assert.equal(observed.init.headers.get("range"), "bytes=0-");
  assert.equal(observed.init.headers.get("x-token"), "signed");
  assert.equal(observed.init.credentials, "include");
  assert.equal(observed.init.priority, "high");
});

test("maps fetch TypeError to a CORS diagnostic and preserves HTTP status responses", async () => {
  const failed = createFetchTransport(async () => { throw new TypeError("Failed to fetch"); });
  const failure = recorder();
  await failed.start(request(), failure.callbacks).completion;
  await failure.ended;
  assert.equal(failure.events[0][0], "error");
  assert.equal(failure.events[0][1], "UNAVAILABLE");
  assert.match(failure.events[0][2], /probable CORS failure/);

  const http = createFetchTransport(async () => response({ status: 503, body: null }));
  const status = recorder();
  await http.start(request(), status.callbacks).completion;
  await status.ended;
  assert.equal(status.events[0][0], "response");
  assert.equal(status.events[0][1].status, 503);
  assert.equal(status.events[1][0], "complete");
});

test("rejects HTTPS downgrade redirects unless the request opts in", async () => {
  const transport = createFetchTransport(async () => response({
    url: "http://cdn.example/segment",
    body: null
  }));
  const refused = recorder();
  await transport.start(request(), refused.callbacks).completion;
  await refused.ended;
  assert.deepEqual(refused.events.map(event => event[0]), ["error"]);
  assert.equal(refused.events[0][1], "FAILED_PRECONDITION");

  const allowed = recorder();
  await transport.start(request({ allowHttpsDowngrade: true }), allowed.callbacks).completion;
  await allowed.ended;
  assert.equal(allowed.events[0][0], "response");
});

test("checks redirects against the hook-resolved URL", async () => {
  const transport = createFetchTransport(async () => response({
    url: "http://cdn.example/segment", body: null
  }), { requestHook: () => ({ url: "https://secure.example/segment" }) });
  const refused = recorder();
  await transport.start(request({ url: "http://media.example/segment" }), refused.callbacks).completion;
  assert.deepEqual(refused.events.map(event => event[0]), ["error"]);
  assert.equal(refused.events[0][1], "FAILED_PRECONDITION");
  const allowed = recorder();
  await transport.start(request({ url: "http://media.example/segment", allowHttpsDowngrade: true }), allowed.callbacks).completion;
  assert.deepEqual(allowed.events.map(event => event[0]), ["response", "complete"]);
  const downgradedHook = createFetchTransport(async () => response({
    url: "http://cdn.example/segment", body: null
  }), { requestHook: () => ({ url: "http://media.example/segment" }) });
  const http = recorder();
  await downgradedHook.start(request(), http.callbacks).completion;
  assert.deepEqual(http.events.map(event => event[0]), ["response", "complete"]);
});

test("uses the hook-resolved URL for synthetic responses", async () => {
  const transport = createFetchTransport(async () => new Response("synthetic"), {
    requestHook: () => ({ url: "https://signed.example/segment" })
  });
  const result = recorder();
  await transport.start(request(), result.callbacks).completion;
  assert.deepEqual(result.events.map(event => event[0]), ["response", "chunk", "complete"]);
  assert.equal(result.events[0][1].finalUrl, "https://signed.example/segment");
});

test("reports unexpected response processing errors before ending", async () => {
  for (const stage of ["response", "reader", "chunk"]) {
    const body = { getReader() {
      if (stage === "reader") throw new Error("reader failed");
      return { read: async () => ({ value: new Uint8Array([1]), done: false }) };
    } };
    const transport = createFetchTransport(async () => response({ body }));
    const result = recorder();
    const callbacks = { ...result.callbacks, ended: () => result.events.push(["ended"]) };
    if (stage === "response") callbacks.response = () => { throw new Error("response failed"); };
    if (stage === "chunk") callbacks.chunk = () => { throw new Error("chunk failed"); };
    await transport.start(request(), callbacks).completion;
    assert.equal(result.events.filter(event => event[0] === "error").length, 1);
    assert.equal(result.events.at(-2)[1], "UNAVAILABLE");
    assert.equal(result.events.filter(event => event[0] === "ended").length, 1);
    assert.equal(result.events.at(-1)[0], "ended");
  }
});

test("suppresses unexpected errors after cancellation", async () => {
  const transport = createFetchTransport(async () => response({ body: null }));
  const result = recorder();
  let handle;
  const callbacks = { ...result.callbacks, response: () => {
    handle.cancel();
    throw new Error("response failed after cancellation");
  } };
  handle = transport.start(request(), callbacks);
  await handle.completion;
  await result.ended;
  assert.deepEqual(result.events, []);
});

test("does not report an error twice if an error callback throws", async () => {
  let errors = 0;
  let ended = 0;
  const transport = createFetchTransport(async () => { throw new Error("fetch failed"); });
  const result = recorder();
  const callbacks = { ...result.callbacks,
    error: () => { errors += 1; throw new Error("callback failed"); },
    ended: () => { ended += 1; }
  };
  await assert.rejects(transport.start(request(), callbacks).completion, /callback failed/);
  assert.equal(errors, 1);
  assert.equal(ended, 1);
});

test("cancel during a body read suppresses completion and reports no error", async () => {
  let readStarted;
  const waiting = new Promise(resolve => { readStarted = resolve; });
  let readCount = 0;
  let finishRead;
  const body = { getReader: () => ({
    read() {
      readCount += 1;
      if (readCount === 1) return Promise.resolve({ value: new Uint8Array([1]), done: false });
      readStarted();
      return new Promise(resolve => { finishRead = resolve; });
    },
    cancel() {
      finishRead?.({ done: true });
      return Promise.resolve();
    }
  }) };
  const transport = createFetchTransport(async () => response({ body }));
  const result = recorder();
  const handle = transport.start(request(), result.callbacks);
  await waiting;
  handle.cancel();
  await handle.completion;
  await result.ended;
  assert.deepEqual(result.events.map(event => event[0]), ["response", "chunk"]);
});

test("pause holds the next read until resume", async () => {
  let reads = 0;
  let handle;
  const body = { getReader: () => ({
    read() {
      reads += 1;
      if (reads === 1) return Promise.resolve({ value: new Uint8Array([1]), done: false });
      if (reads === 2) return Promise.resolve({ value: new Uint8Array([2]), done: false });
      return Promise.resolve({ done: true });
    },
    cancel() { return Promise.resolve(); }
  }) };
  const transport = createFetchTransport(async () => response({ body }));
  const result = recorder();
  const callbacks = { ...result.callbacks };
  callbacks.chunk = (value, time) => {
    result.callbacks.chunk(value, time);
    if (reads === 1) assert.equal(handle.pause(), true);
  };
  handle = transport.start(request(), callbacks);
  for (let i = 0; i < 5; i += 1) {
    await new Promise(resolve => setImmediate(resolve));
  }
  assert.equal(reads, 1);
  assert.equal(result.events.filter(event => event[0] === "chunk").length, 1);
  assert.equal(handle.resume(), true);
  await handle.completion;
  await result.ended;
  assert.equal(result.events.filter(event => event[0] === "complete").length, 1);
});

test("stop aborts active requests and rejects later starts", async () => {
  let fetchStarted;
  const started = new Promise(resolve => { fetchStarted = resolve; });
  const transport = createFetchTransport((_url, init) => new Promise((_resolve, reject) => {
    fetchStarted();
    init.signal.addEventListener("abort", () => reject(new DOMException("Aborted", "AbortError")));
  }));
  const result = recorder();
  const handle = transport.start(request(), result.callbacks);
  await started;
  assert.equal(transport.stop(), false);
  await handle.completion;
  await result.ended;
  assert.throws(() => transport.start(request(), result.callbacks), /stopped/);
  assert.deepEqual(result.events, []);
});

function fakePerformance({ entries = [], clock = [0] } = {}) {
  const state = {
    entries: [],
    addEntries(entries) {
      state.entries.push(...entries.map(entry => ({ ...entry, initiatorType: "fetch" })));
    },
    now: () => clock.length > 1 ? clock.shift() : clock[0],
    getEntriesByName: (name, type) => state.entries.filter(entry => entry.name === name && type === "resource")
  };
  state.addEntries(entries);
  return state;
}

async function withPerformance(fake, body) {
  const original = Object.getOwnPropertyDescriptor(globalThis, "performance");
  Object.defineProperty(globalThis, "performance", { value: fake, configurable: true, writable: true });
  try {
    return await body();
  } finally {
    Object.defineProperty(globalThis, "performance", original);
  }
}

async function timedTransfer({ clock, entries = [], before = [] }) {
  const fake = fakePerformance({ clock, entries: before });
  return withPerformance(fake, async () => {
    const reads = [{ value: new Uint8Array([1, 2, 3]), done: false }, { done: true }];
    const transport = createFetchTransport(async () => {
      fake.addEntries(entries);
      return response({
        url: SEGMENT,
        body: { getReader: () => ({ read: () => Promise.resolve(reads.shift()), cancel() { return Promise.resolve(); } }) }
      });
    });
    const result = recorder();
    await transport.start(request(), result.callbacks).completion;
    await result.ended;
    transport.stop();
    return {
      head: result.events.find(event => event[0] === "response")[1],
      metrics: result.events.find(event => event[0] === "complete")[1]
    };
  });
}

const SEGMENT = "https://media.example/segment";

test("reports the browser's responseEnd when the stream read finishes later", async () => {
  const { metrics } = await timedTransfer({
    clock: [100, 100, 150, 450, 450],
    entries: [{ name: SEGMENT, startTime: 100, responseStart: 120, responseEnd: 250, transferSize: 3200,
                decodedBodySize: 3000, nextHopProtocol: "h2" }]
  });
  assert.equal(metrics.responseStart, 150);
  assert.equal(metrics.completion, 450);
  assert.equal(metrics.networkStart, 120);
  assert.equal(metrics.networkEnd, 250);
  assert.equal(metrics.requestStart, 100);
  assert.equal(metrics.protocol, "http2");
  assert.equal(metrics.cacheHit, false);
});

test("a cross-origin entry without Timing-Allow-Origin still bounds the busy interval", async () => {
  const { metrics } = await timedTransfer({
    clock: [100, 100, 150, 450, 450],
    entries: [{ name: SEGMENT, startTime: 110, responseStart: 0, responseEnd: 260, transferSize: 0,
                decodedBodySize: 0, nextHopProtocol: "" }]
  });
  assert.equal(metrics.networkStart, 110);
  assert.equal(metrics.networkEnd, 260);
  assert.equal(metrics.cacheHit, false);
});

test("a response served from the cache is a cache hit", async () => {
  const { metrics } = await timedTransfer({
    clock: [100, 100, 105, 120, 120],
    entries: [{ name: SEGMENT, startTime: 101, responseStart: 102, responseEnd: 104, transferSize: 0,
                decodedBodySize: 3000, nextHopProtocol: "h2" }]
  });
  assert.equal(metrics.cacheHit, true);
});

test("keeps the stream timestamps when no entry exists or the entry is older than the request", async () => {
  const stale = { name: SEGMENT, startTime: 10, responseStart: 11, responseEnd: 20, transferSize: 5,
                  decodedBodySize: 5, nextHopProtocol: "h2" };
  for (const entries of [[], [stale]]) {
    const { metrics } = await timedTransfer({ clock: [100, 100, 150, 450, 450], entries });
    assert.equal(metrics.responseStart, 150);
    assert.equal(metrics.completion, 450);
    assert.equal(metrics.cacheHit, false);
    assert.equal(metrics.networkStart, null);
    assert.equal(metrics.networkEnd, null);
  }
});

test("ignores a buffered fetch that shares the new request's clock tick", async () => {
  const old = { name: SEGMENT, startTime: 100, responseStart: 100, responseEnd: 100, transferSize: 0,
                decodedBodySize: 3, nextHopProtocol: "h3" };
  const current = { ...old, responseEnd: 130, transferSize: 305, nextHopProtocol: "h2" };
  for (const entries of [[], [current]]) {
    const { head, metrics } = await timedTransfer({ clock: [100, 100, 150, 200, 200], before: [old], entries });
    assert.equal(metrics.networkEnd, entries.length ? 130 : null);
    assert.equal(metrics.cacheHit, false);
    assert.equal(head.protocol, entries.length ? "http2" : "unknown");
  }
});

test("falls back when two new fetch entries both fit the request", async () => {
  const first = { name: SEGMENT, startTime: 101, responseStart: 110, responseEnd: 120, transferSize: 0,
                  decodedBodySize: 3, nextHopProtocol: "h2" };
  const second = { ...first, startTime: 105, transferSize: 305 };
  const { head, metrics } = await timedTransfer({ clock: [100, 100, 150, 200, 200], entries: [first, second] });
  assert.equal(head.protocol, "unknown");
  assert.equal(metrics.protocol, "unknown");
  assert.equal(metrics.cacheHit, false);
  assert.equal(metrics.networkStart, null);
  assert.equal(metrics.networkEnd, null);
});

test("does not give one entry to two transfers", async () => {
  const entry = { name: SEGMENT, startTime: 100, responseStart: 100, responseEnd: 100, transferSize: 5,
                  decodedBodySize: 5, nextHopProtocol: "h2" };
  const fake = fakePerformance({ clock: [100] });
  await withPerformance(fake, async () => {
    const entries = [entry];
    const transport = createFetchTransport(async () => {
      fake.addEntries(entries.splice(0));
      return response({ url: SEGMENT, body: null });
    });
    const completions = [];
    for (let count = 0; count < 2; count += 1) {
      const result = recorder();
      await transport.start(request(), result.callbacks).completion;
      await result.ended;
      completions.push(result.events.find(event => event[0] === "complete")[1]);
    }
    transport.stop();
    assert.equal(completions[0].networkEnd, 100);
    assert.equal(completions[1].networkEnd, null);
    assert.equal(completions[1].completion, 100);
  });
});

test("overlapping byte ranges from separate transports keep their stream timestamps", async () => {
  const fake = fakePerformance({ clock: [100, 100, 105, 105, 150, 450, 150, 450] });
  await withPerformance(fake, async () => {
    const first = createFetchTransport(async () => response({ body: null }));
    const second = createFetchTransport(async () => {
      fake.addEntries([
        { name: SEGMENT, startTime: 100, responseStart: 120, responseEnd: 300, transferSize: 305, decodedBodySize: 5 },
        { name: SEGMENT, startTime: 105, responseStart: 110, responseEnd: 220, transferSize: 0, decodedBodySize: 5 }
      ]);
      return response({ body: null });
    });
    const results = [recorder(), recorder()];
    const firstHandle = first.start(request({ range: { offset: 0, length: 5 } }), results[0].callbacks);
    const secondHandle = second.start(request({ range: { offset: 5, length: 5 } }), results[1].callbacks);
    await Promise.all([firstHandle.completion, secondHandle.completion]);
    for (const result of results) {
      const metrics = result.events.find(event => event[0] === "complete")[1];
      assert.equal(metrics.completion, 450);
      assert.equal(metrics.responseStart, 150);
      assert.equal(metrics.cacheHit, false);
      assert.equal(metrics.networkStart, null);
      assert.equal(metrics.networkEnd, null);
    }
    first.stop();
    second.stop();
  });
});
