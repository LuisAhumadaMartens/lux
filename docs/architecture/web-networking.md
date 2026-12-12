# Web HTTP transport

The web Penumbra transport implements the internal `HttpTransport` interface
with the browser Fetch API. It is built as `penumbra::web_http` for the
Emscripten presets and uses the shared JavaScript fetch helper in
[`web/fetch_transport.mjs`](../../web/fetch_transport.mjs). Request and response
metadata cross the WASM boundary; response body chunks are copied into WASM
memory as the browser reader yields them, then retained by `SharedBytes` for
the duration of each callback.

The transport preserves HTTP status as a response, passes the final redirected
URL from `Response.url` (or the hook-resolved request URL for synthetic
responses with an empty URL), builds byte ranges as `Range` headers and streams
each body chunk. `AbortController` cancels an active fetch and its body reader.
Cancellation suppresses completion and error callbacks. `Pause` stops asking
the reader for another chunk and `Resume` continues it; the browser may already
have buffered a bounded amount in its stream queue.

Fetch does not expose a connect timeout. The transport applies the request's
`connect_timeout` as a deadline for receiving response headers, and Umbra's
network-sequence read timer owns the idle timeout after the response begins.
The browser follows redirects itself and applies its Fetch Standard redirect
limit; it does not expose per-request redirect-count control. The response's
final URL remains available for relative URL resolution. HTTPS-to-HTTP
downgrade checks use the hook-resolved request URL and run after fetch returns;
they can reject delivery but cannot prevent the redirected request. Fetch also
does not expose a reliable negotiated protocol or exact network arrival time for each
stream chunk. The transport uses Resource Timing's `nextHopProtocol` where the
browser exposes it. A Resource Timing entry can arrive after the response
head, so completion metrics can report a protocol when the head reports
`unknown`.

After a body completes, the transport looks up the request's Resource Timing
entry by the URL that fetch received, taking the last unconsumed entry that
starts at or after the request. The entry's `responseEnd` is the reported
completion and its `responseStart` is the reported response start, so the
transfer is timed by the browser's network stack and not by when the page's
main thread reads the stream. The engine's task pump runs on that thread, and
demuxing would otherwise stretch every transfer that overlaps it. A
cross-origin response without `Timing-Allow-Origin` reports a zero
`responseStart`; the transport then uses the entry's `startTime`, which still
bounds the busy interval. A response is a cache hit when its `transferSize` is
0 and its `decodedBodySize` is not, and the flag reaches `HttpMetrics`. Without
an entry the transport keeps the timestamps of the stream reads. Timing stays
marked coarse in both cases. The transport raises the page's Resource Timing
buffer to 1,000 entries while a transport exists and doubles it each time the
browser reports it full, clearing the buffer when it reaches 8,000 entries.

## CORS and exposed headers

A rejected fetch `TypeError` is reported as `UNAVAILABLE` with a diagnostic
that identifies a probable CORS failure or network error. Fetch deliberately
does not reveal which of those browser security checks failed. A response with
an HTTP error status still produces `OnResponse` and `OnComplete`; Umbra's
recovery ladder classifies the status.

For a cross-origin response, JavaScript can read only CORS-safelisted response
headers and headers named by `Access-Control-Expose-Headers`. Servers must
expose non-safelisted fields that Umbra needs, including `Content-Range` and
`Date`. `Timing-Allow-Origin` controls whether Resource Timing exposes network
timing such as the negotiated protocol. Cross-origin credential mode `include`
also requires `Access-Control-Allow-Credentials: true` and an explicit
`Access-Control-Allow-Origin` value; a wildcard origin is not valid for that
mode.

The web-only settings are `network.http.credentials` (`omit`, `same-origin` or
`include`, default `same-origin`) and `network.http.use_priority_hints` (default
`true`). A request's explicit `include_credentials` flag opts that request into
`include`. Request hooks can change the URL and headers before
fetch, which supports host-provided authentication headers and URL signing.
Browsers may preflight cross-origin requests when hooks add non-safelisted
headers.

The fetch helper's Node tests use a mocked fetch and readable body. They verify
chunk delivery before completion, ranges, redirects, credentials, priority,
request hooks, CORS-style failures, cancellation, pause/resume and stop. A
WASM bridge test exercises the C++ callbacks and completion metrics. Browser
tests use a local server with a controlled streaming response and a separate
origin to check incremental delivery, cancellation, CORS, and exposed headers.
With `LUX_TEST_WASM_FETCH_BRIDGE=1`, they also exercise the compiled WASM
transport against the streaming server in the browser, checking that C++
callbacks receive bytes before completion and are released after cancellation.
The same run executes the shared Penumbra transport suite against the web port
and its Fetch transport. The Wasm test yields to the browser event loop while
waiting for Fetch callbacks and the stop barrier. The suite skips two cases
that require a manually stepped transport. The browser bridge test covers
destruction during a real body read.

Configure the `wasm-debug` preset, then build both browser test modules.

```sh
cmake --build --preset wasm-debug --target web_fetch_http_bridge web_fetch_transport_conformance
```

The WASM CI job runs these tests in Chromium, Firefox, and WebKit. With the
locked Playwright dependency and browser installed, run the same tests locally
from the repository root.

```sh
LUX_TEST_WASM_FETCH_BRIDGE=1 LUX_BROWSER=chromium node --test tools/site/scripts/fetch-transport.browser.test.mjs
```
