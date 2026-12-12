import assert from "node:assert/strict";
import test from "node:test";
import { pathToFileURL } from "node:url";

test("C++ transport receives streaming bytes and 64-bit completion metrics", { timeout: 10000 }, async () => {
  let stream;
  const originalFetch = globalThis.fetch;
  globalThis.fetch = async () => ({
    status: 200,
    url: "https://example.test/media",
    headers: new Headers(),
    body: new ReadableStream({ start(controller) { stream = controller; } })
  });
  try {
    const modulePath = process.env.LUX_FETCH_TEST_MODULE;
    assert.ok(modulePath);
    const { default: createModule } = await import(pathToFileURL(modulePath));
    const module = await createModule();
    let wake;
    let completionInterval;
    module.onTransportTestEvent = (...times) => {
      if (times.length) completionInterval = times;
      wake?.();
    };
    module.onTransportTestDestroyed = () => {};
    const waitFor = async predicate => {
      while (!predicate()) {
        await new Promise(resolve => { wake = resolve; });
        wake = null;
      }
    };
    const url = "https://example.test/media";
    const size = module.lengthBytesUTF8(url) + 1;
    const pointer = module._malloc(size);
    module.stringToUTF8(url, pointer, size);
    const request = module._FetchTestStart(pointer);
    module._free(pointer);
    assert.notEqual(request, 0);
    try {
      await waitFor(() => module._FetchTestResponses(request) === 1);
      stream.enqueue(new Uint8Array([1, 2, 3]));
      await waitFor(() => module._FetchTestBytes(request) === 3);
      assert.equal(module._FetchTestCompletions(request), 0);
      stream.close();
      await waitFor(() => module._FetchTestCompletions(request) === 1 ||
        module._FetchTestErrors(request) !== 0);
      assert.equal(module._FetchTestErrors(request), 0);
      assert.equal(module._FetchTestCompletedBytes(request), 3);
      assert.deepEqual(completionInterval, [-1, -1]);
    } finally {
      module._FetchTestDestroy(request);
    }
  } finally {
    globalThis.fetch = originalFetch;
  }
});

test("destroying an active request releases its callbacks after cancellation", { timeout: 10000 }, async () => {
  let stream;
  let cancelStream;
  const cancelled = new Promise(resolve => { cancelStream = resolve; });
  const originalFetch = globalThis.fetch;
  globalThis.fetch = async () => ({
    status: 200,
    url: "https://example.test/media",
    headers: new Headers(),
    body: new ReadableStream({
      start(controller) { stream = controller; },
      cancel() { cancelStream(); }
    })
  });
  try {
    const modulePath = process.env.LUX_FETCH_TEST_MODULE;
    assert.ok(modulePath);
    const { default: createModule } = await import(pathToFileURL(modulePath));
    const module = await createModule();
    let responseReady;
    const response = new Promise(resolve => { responseReady = resolve; });
    let destroyed;
    const released = new Promise(resolve => { destroyed = resolve; });
    module.onTransportTestEvent = responseReady;
    module.onTransportTestDestroyed = destroyed;
    const url = "https://example.test/media";
    const size = module.lengthBytesUTF8(url) + 1;
    const pointer = module._malloc(size);
    module.stringToUTF8(url, pointer, size);
    const request = module._FetchTestStart(pointer);
    module._free(pointer);
    assert.notEqual(request, 0);
    await response;
    assert.equal(module._FetchTestResponses(request), 1);
    assert.equal(module._FetchTestCompletions(request), 0);
    assert.equal(module._FetchTestErrors(request), 0);
    module._FetchTestDestroy(request);
    await Promise.all([cancelled, released]);
    assert.throws(() => stream.enqueue(new Uint8Array([1])));
  } finally {
    globalThis.fetch = originalFetch;
  }
});
