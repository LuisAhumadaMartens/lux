# Queueing web media buffers

`web/source_buffer_queue.mjs` serialises appends, removals, codec changes and timestamp offsets for one
`SourceBuffer`. The owner must use the queue exclusively while active and retain appended bytes until the
append promise settles. The queue waits for `updateend`, including after an error or an `abort` event, before
starting the next operation. The caller receives each failure. A failure doesn't prevent later operations.

On a synchronous `QuotaExceededError`, the queue removes buffered media before the current playhead minus the
configured back-buffer goal, then retries the append once. If there is no removable range or the retry fails, the
caller receives the error. The owner supplies the live playhead and the configured back-buffer goal in seconds. An
owner that budgets eviction itself, such as the MSE driver, passes `evictOnQuota: false`; the queue then reports
the `QuotaExceededError` without removing anything. The browser may retain a preceding keyframe when removing coded frames. The queue doesn't yet reduce the forward
goal, select a lower rendition or coordinate eviction across audio and video buffers.

Disposal rejects active and queued work without aborting or detaching the browser buffer. The owner is responsible
for tearing down the media source. The [web port](web-port.md) creates one queue for each source buffer and
rebuilds it on every seek. A seek empties every buffer first and moves the element's playhead only when all the
removals have settled: a browser that seeks into media that is still buffered completes the seek against it, and the
removal then pulls the media away from a decoder that is already running.

Run `node --test web/source_buffer_queue.test.mjs` for deterministic queue and quota fault-injection tests.
