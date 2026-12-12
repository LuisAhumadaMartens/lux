import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { after, before, test } from "node:test";
import { pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}

let browser;
let pageServer;
let mediaServer;
let pageOrigin;
let mediaOrigin;
let page;
const streams = new Map();
const throttled = { duration: 0 };
const fixtures = new Map();
const wasmTests = new Map();

async function loadWasmTest(name) {
  for (const [extension, type] of [["mjs", "text/javascript"], ["wasm", "application/wasm"]]) {
    const file = `${name}.${extension}`;
    const data = await readFile(new URL(`../../../build/wasm-debug/test/wasm/${file}`, import.meta.url));
    wasmTests.set(`/${file}`, { type, data });
  }
}

async function listen(server) {
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  return `http://127.0.0.1:${server.address().port}`;
}

async function closeServer(server) {
  if (!server?.listening) return;
  server.closeAllConnections();
  await new Promise((resolveClose, reject) => server.close(error => error ? reject(error) : resolveClose()));
}

before(async () => {
  const source = await readFile(new URL("../../../web/fetch_transport.mjs", import.meta.url));
  if (process.env.LUX_TEST_WASM_FETCH_BRIDGE === "1") {
    await loadWasmTest("web_fetch_http_bridge");
    await loadWasmTest("web_fetch_transport_conformance");
  }
  pageServer = createServer((request, response) => {
    const wasm = wasmTests.get(request.url);
    const fixture = fixtures.get(request.url);
    if (request.url === "/fetch_transport.mjs") {
      response.writeHead(200, { "content-type": "text/javascript" }).end(source);
    } else if (wasm) {
      response.writeHead(200, { "content-type": wasm.type }).end(wasm.data);
    } else if (fixture?.unreachable) {
      request.socket.destroy();
    } else if (fixture) {
      response.writeHead(fixture.status, {
        "cache-control": "no-store",
        "content-type": "application/octet-stream"
      }).end(fixture.body);
    } else {
      response.writeHead(200, { "content-type": "text/html" }).end("<!doctype html>");
    }
  });
  mediaServer = createServer((request, response) => {
    if (request.url === "/blocked") {
      response.writeHead(200).end("blocked");
      return;
    }
    if (request.url === "/range") {
      response.writeHead(206, {
        "access-control-allow-origin": "*",
        "access-control-expose-headers": "content-range",
        "content-range": "bytes 5-13/14",
        "x-private": "hidden"
      }).end(request.headers.range || "missing");
      return;
    }
    if (request.url === "/timing-redirect") {
      response.writeHead(302, {
        "access-control-allow-origin": "*",
        "timing-allow-origin": "*",
        location: "/timing-final"
      }).end();
      return;
    }
    if (request.url === "/timing-final") {
      response.writeHead(200, {
        "access-control-allow-origin": "*",
        "timing-allow-origin": "*",
        "cache-control": "no-store"
      }).end("ok");
      return;
    }
    if (request.url === "/throttled") {
      const chunk = Buffer.alloc(100 * 1024, 7);
      response.writeHead(200, {
        "access-control-allow-origin": "*",
        "timing-allow-origin": "*",
        "cache-control": "no-store"
      });
      response.flushHeaders();
      const begin = performance.now();
      let sent = 0;
      const timer = setInterval(() => {
        response.write(chunk);
        sent += 1;
        if (sent === 20) {
          clearInterval(timer);
          response.end();
          throttled.duration = performance.now() - begin;
        }
      }, 50);
      response.on("close", () => clearInterval(timer));
      return;
    }
    if (request.url !== "/stream" && request.url !== "/cancel") {
      response.writeHead(404).end();
      return;
    }
    let closed;
    const disconnected = new Promise(resolveClosed => { closed = resolveClosed; });
    response.on("close", closed);
    streams.set(request.url, { response, disconnected });
    response.writeHead(200, { "access-control-allow-origin": "*" });
    response.write(Buffer.from([1, 2]));
  });
  pageOrigin = await listen(pageServer);
  mediaOrigin = await listen(mediaServer);
  browser = await playwright[browserName].launch({ headless: true });
  page = await browser.newPage();
  await page.goto(pageOrigin);
  await page.evaluate(async () => { await import("/fetch_transport.mjs"); });
});

after(async () => {
  await browser?.close();
  await closeServer(pageServer);
  await closeServer(mediaServer);
});

async function start(path, extra = {}) {
  await page.evaluate(({ url, extraRequest }) => {
    const events = [];
    const transport = globalThis.LuxFetchTransport.createFetchTransport();
    const callbacks = {
      response: value => events.push(["response", value]),
      chunk: (value, time) => events.push(["chunk", Array.from(value), time]),
      complete: value => events.push(["complete", value]),
      error: (code, detail) => events.push(["error", code, detail]),
      ended: () => events.push(["ended"])
    };
    const request = {
      url,
      method: "GET",
      headers: [],
      range: null,
      body: null,
      includeCredentials: false,
      connectTimeoutMs: 5000,
      maxRedirects: 20,
      priority: "normal",
      ...extraRequest
    };
    const handle = transport.start(request, callbacks);
    globalThis.fetchTest = { events, handle };
  }, { url: `${mediaOrigin}${path}`, extraRequest: extra });
}

async function waitForEvent(name) {
  await page.waitForFunction(eventName => globalThis.fetchTest.events.some(event => event[0] === eventName), name);
}

async function events() {
  return page.evaluate(() => globalThis.fetchTest.events);
}

test("delivers response bytes before the server finishes the body", { timeout: 15000 }, async () => {
  await start("/stream");
  await waitForEvent("chunk");
  const partial = await events();
  assert.equal(partial[0][0], "response");
  assert.ok(partial.slice(1).every(event => event[0] === "chunk"));
  const firstBytes = partial.slice(1).flatMap(event => event[1]);
  assert.ok(firstBytes.length > 0);
  assert.deepEqual(firstBytes, [1, 2].slice(0, firstBytes.length));
  assert.equal(streams.get("/stream").response.writableEnded, false);

  streams.get("/stream").response.end(Buffer.from([3, 4]));
  await waitForEvent("ended");
  const complete = await events();
  const chunks = complete.filter(event => event[0] === "chunk");
  assert.equal(complete[0][0], "response");
  assert.deepEqual(complete.slice(-2).map(event => event[0]), ["complete", "ended"]);
  assert.ok(chunks.length >= 2);
  assert.deepEqual(chunks.flatMap(event => event[1]), [1, 2, 3, 4]);
  assert.ok(chunks.at(-1)[2] >= chunks[0][2]);
  assert.equal(complete.at(-2)[1].bodyBytes, 4);
});

test("cancelling an active body read closes the server connection without completion or error", { timeout: 15000 }, async () => {
  await start("/cancel");
  await waitForEvent("chunk");
  const stream = streams.get("/cancel");
  await page.evaluate(() => globalThis.fetchTest.handle.cancel());
  await waitForEvent("ended");
  await stream.disconnected;
  assert.equal(stream.response.writableFinished, false);
  const result = await events();
  assert.equal(result[0][0], "response");
  assert.equal(result.at(-1)[0], "ended");
  assert.ok(result.slice(1, -1).length > 0);
  assert.ok(result.slice(1, -1).every(event => event[0] === "chunk"));
});

test("cross-origin response without CORS is diagnosed as a network or CORS failure", { timeout: 15000 }, async () => {
  await start("/blocked");
  await waitForEvent("ended");
  const result = await events();
  assert.deepEqual(result.map(event => event[0]), ["error", "ended"]);
  assert.equal(result[0][1], "UNAVAILABLE");
  assert.match(result[0][2], /probable CORS failure or network error/);
});

test("cross-origin range exposes only permitted response headers", { timeout: 15000 }, async () => {
  await start("/range", { range: { offset: 5, length: 3 } });
  await waitForEvent("ended");
  const result = await events();
  assert.equal(result[0][0], "response");
  assert.equal(result[0][1].status, 206);
  const headers = Object.fromEntries(result[0][1].headers);
  assert.equal(headers["content-range"], "bytes 5-13/14");
  assert.equal(headers["x-private"], undefined);
  assert.equal(result.at(-2)[0], "complete");
  assert.equal(new TextDecoder().decode(new Uint8Array(result.slice(1, -2).flatMap(event => event[1]))), "bytes=5-7");
});

async function startBridge(path) {
  await page.evaluate(async url => {
    const { default: createModule } = await import("/web_fetch_http_bridge.mjs");
    const module = await createModule();
    globalThis.bridgeNotifications = 0;
    globalThis.bridgeInterval = null;
    module.onTransportTestEvent = (start, end) => {
      ++globalThis.bridgeNotifications;
      if (start !== undefined) globalThis.bridgeInterval = [start, end];
    };
    globalThis.bridgeReleased = false;
    module.onTransportTestDestroyed = () => { globalThis.bridgeReleased = true; };
    const size = module.lengthBytesUTF8(url) + 1;
    const pointer = module._malloc(size);
    module.stringToUTF8(url, pointer, size);
    const request = module._FetchTestStart(pointer);
    module._free(pointer);
    if (!request) throw new Error("Could not start WASM transport request");
    globalThis.bridgeTest = { module, request };
  }, `${mediaOrigin}${path}`);
}

test("browser fetch delivers streaming bytes through the real WASM transport", {
  timeout: 15000,
  skip: process.env.LUX_TEST_WASM_FETCH_BRIDGE !== "1"
}, async () => {
  await startBridge("/stream");
  await page.waitForFunction(() => {
    const { module, request } = globalThis.bridgeTest;
    return module._FetchTestBytes(request) === 2;
  });
  assert.equal(streams.get("/stream").response.writableEnded, false);
  assert.equal(await page.evaluate(() => {
    const { module, request } = globalThis.bridgeTest;
    return module._FetchTestCompletions(request);
  }), 0);
  streams.get("/stream").response.end(Buffer.from([3, 4]));
  await page.waitForFunction(() => {
    const { module, request } = globalThis.bridgeTest;
    return module._FetchTestCompletions(request) !== 0 || module._FetchTestErrors(request) !== 0;
  });
  const result = await page.evaluate(() => {
    const { module, request } = globalThis.bridgeTest;
    const result = [module._FetchTestResponses(request), module._FetchTestBytes(request),
      module._FetchTestCompletedBytes(request), module._FetchTestCompletions(request),
      module._FetchTestErrors(request)];
    module._FetchTestDestroy(request);
    return result;
  });
  assert.deepEqual(result, [1, 4, 4, 1, 0]);
  const { interval, expected } = await page.evaluate(url => {
    const entry = performance.getEntriesByName(url, "resource").at(-1);
    return { interval: globalThis.bridgeInterval, expected: [entry.responseStart || entry.startTime, entry.responseEnd] };
  }, `${mediaOrigin}/stream`);
  assert.ok(interval && interval.every((value, i) => Math.abs(value - expected[i]) < 0.001),
            JSON.stringify({ interval, expected }));
  await page.waitForFunction(() => globalThis.bridgeReleased === true);
});

test("destroying a WASM request during a browser body read releases its callbacks", {
  timeout: 15000,
  skip: process.env.LUX_TEST_WASM_FETCH_BRIDGE !== "1"
}, async () => {
  await startBridge("/cancel");
  await page.waitForFunction(() => {
    const { module, request } = globalThis.bridgeTest;
    return module._FetchTestBytes(request) === 2;
  });
  const stream = streams.get("/cancel");
  const result = await page.evaluate(() => {
    const { module, request } = globalThis.bridgeTest;
    const result = [module._FetchTestCompletions(request), module._FetchTestErrors(request),
      globalThis.bridgeNotifications];
    module._FetchTestDestroy(request);
    return result;
  });
  assert.deepEqual(result.slice(0, 2), [0, 0]);
  assert.ok(result[2] > 0);
  await stream.disconnected;
  assert.equal(stream.response.writableFinished, false);
  await page.waitForFunction(() => globalThis.bridgeReleased === true);
  assert.equal(await page.evaluate(() => globalThis.bridgeNotifications), result[2]);
});

test("the web port passes the shared Penumbra transport suite", {
  timeout: 90000,
  skip: process.env.LUX_TEST_WASM_FETCH_BRIDGE !== "1"
}, async () => {
  await page.exposeFunction("registerHttpFixture", (status, bytes, unreachable) => {
    const path = `/transport-fixtures/${fixtures.size + 1}`;
    fixtures.set(path, { status, body: Buffer.from(bytes), unreachable });
    return `${pageOrigin}${path}`;
  });
  const browserError = page.waitForEvent("pageerror", { timeout: 0 }).then(error => { throw error; });
  const result = page.evaluate(async () => {
    const { default: createModule } = await import("/web_fetch_transport_conformance.mjs");
    const output = [];
    const print = line => output.push(line);
    const module = await createModule({
      print, printErr: print, registerHttpFixture: globalThis.registerHttpFixture
    });
    const status = await module.ccall("RunTransportConformance", "number", [], [], { async: true });
    return { status, report: output.join("\n") };
  });
  const { status, report } = await Promise.race([result, browserError]);
  assert.equal(status, 0, report);
  assert.match(report, /\[\s+PASSED\s+\] 12 tests\./, report);
  assert.match(report, /\[\s+SKIPPED\s+\] 2 tests/, report);
  assert.match(report, /\[\s+SKIPPED\s+\].*SteppedTransportsDeliverNothingUntilDriven/, report);
  assert.match(report, /\[\s+SKIPPED\s+\].*DestroyingTheHandleCancelsTheRequest/, report);
});

test("a throttled 2 MB transfer is timed within 15 per cent while the page is busy", { timeout: 30000 }, async () => {
  await page.evaluate(() => {
    globalThis.busyTimer = setInterval(() => {
      const end = performance.now() + 50;
      while (performance.now() < end) {
      }
    }, 100);
  });
  try {
    await start("/throttled");
    await waitForEvent("ended");
  } finally {
    await page.evaluate(() => clearInterval(globalThis.busyTimer));
  }
  const { complete, firstChunk, lastChunk, entry } = await page.evaluate(url => {
    const events = globalThis.fetchTest.events;
    const chunks = events.filter(event => event[0] === "chunk");
    const [resource] = performance.getEntriesByName(url, "resource");
    return {
      complete: events.find(event => event[0] === "complete")[1],
      firstChunk: chunks[0][2],
      lastChunk: chunks.at(-1)[2],
      entry: { startTime: resource.startTime, responseStart: resource.responseStart, responseEnd: resource.responseEnd }
    };
  }, `${mediaOrigin}/throttled`);
  assert.equal(complete.bodyBytes, 20 * 100 * 1024);
  assert.ok(complete.responseStart <= firstChunk);
  assert.ok(complete.completion >= lastChunk);
  const reported = complete.networkEnd - complete.networkStart;
  assert.equal(complete.networkEnd, entry.responseEnd, JSON.stringify({ complete, entry }));
  assert.equal(complete.networkStart, entry.responseStart || entry.startTime);
  assert.ok(Math.abs(reported - throttled.duration) <= throttled.duration * 0.15,
            `reported ${reported} ms against ${throttled.duration} ms at the server`);
});

test("times a redirected fetch when the page resource timeline is full", { timeout: 30000 }, async () => {
  const url = `${mediaOrigin}/timing-redirect`;
  await page.evaluate(requestUrl => {
    performance.setResourceTimingBufferSize(1);
    globalThis.redirectEntry = new Promise(resolve => {
      const observer = new PerformanceObserver(list => {
        const entry = list.getEntries().find(item => item.name === requestUrl);
        if (entry) {
          observer.disconnect();
          resolve({ startTime: entry.startTime, responseStart: entry.responseStart, responseEnd: entry.responseEnd,
                    initiatorType: entry.initiatorType });
        }
      });
      observer.observe({ type: "resource" });
    });
  }, url);
  try {
    await start("/timing-redirect");
    await waitForEvent("ended");
    const result = await events();
    const complete = result.find(event => event[0] === "complete")[1];
    const entry = await page.evaluate(() => globalThis.redirectEntry);
    assert.equal(result[0][1].finalUrl, `${mediaOrigin}/timing-final`);
    assert.equal(complete.networkEnd, entry.responseEnd, JSON.stringify({ complete, entry }));
    assert.equal(complete.networkStart, entry.responseStart || entry.startTime);
    assert.equal(await page.evaluate(requestUrl => performance.getEntriesByName(requestUrl).length, url), 0);
  } finally {
    await page.evaluate(() => performance.setResourceTimingBufferSize(250));
  }
});
