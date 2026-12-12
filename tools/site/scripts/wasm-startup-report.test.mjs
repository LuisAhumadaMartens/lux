import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { run, summarise } from "./wasm-startup-report.mjs";

test("summarises samples without changing their order", () => {
  const samples = [4, 1, 3, 2, 5];
  assert.deepEqual(summarise(samples), { median: 3, min: 1, max: 5 });
  assert.deepEqual(samples, [4, 1, 3, 2, 5]);
  assert.deepEqual(summarise([4, 2]), { median: 3, min: 2, max: 4 });
});

test("rejects empty or invalid timing samples", () => {
  for (const samples of [[], [-1], [NaN], [Infinity]]) {
    assert.throws(() => summarise(samples), /non-negative finite/);
  }
});

const reportDir = process.env.LUX_WASM_STARTUP_REPORT_DIR;

test("reports real streaming instantiation and HLS playback for both bundles", {
  skip: !reportDir && process.env.LUX_TEST_WASM_STARTUP !== "1",
}, async (t) => {
  let output = reportDir;
  if (!output) {
    output = await mkdtemp(join(tmpdir(), "lux-wasm-startup-"));
    t.after(() => rm(output, { recursive: true, force: true }));
    const root = resolve(fileURLToPath(new URL("../../..", import.meta.url)), "build");
    await run(root, output);
  }
  const report = JSON.parse(await readFile(join(output, "startup.json"), "utf8"));
  assert.match(report.browser, /^Chromium /);
  assert.equal(report.samplesPerVariant, 5);
  for (const variant of ["wasm-release", "wasm-threaded"]) {
    const result = report.results[variant];
    assert.equal(result.samples.length, 5);
    for (const sample of result.samples) {
      assert.ok(sample.streamingMs >= 0);
      assert.ok(sample.moduleMs >= sample.streamingMs);
    }
    assert.deepEqual(result.moduleMs, summarise(result.samples.map((sample) => sample.moduleMs)));
    assert.deepEqual(result.streamingMs, summarise(result.samples.map((sample) => sample.streamingMs)));
  }
  const { playback } = report;
  assert.equal(playback.fixture, "/hls/master.m3u8");
  assert.equal(playback.heapSampleIntervalMs, 100);
  assert.deepEqual(Object.keys(playback.profiles), ["desktop", "mobile", "tv"]);
  for (const [name, rate] of [["desktop", 1], ["mobile", 4], ["tv", 6]]) {
    const profile = playback.profiles[name];
    assert.equal(profile.cpuThrottleRate, rate);
    for (const variant of ["wasm-release", "wasm-threaded"]) {
      const result = profile.results[variant];
      assert.equal(result.samples.length, 5);
      for (const sample of result.samples) {
        assert.ok(sample.firstFrameMs > 0);
        assert.ok(sample.initialWasmHeapBytes > 0);
        assert.ok(sample.peakWasmHeapBytes >= sample.initialWasmHeapBytes);
        assert.ok(sample.initialJsHeapBytes > 0);
        assert.ok(sample.peakJsHeapBytes >= sample.initialJsHeapBytes);
      }
      for (const metric of ["firstFrameMs", "peakWasmHeapBytes", "peakJsHeapBytes"]) {
        assert.deepEqual(result[metric], summarise(result.samples.map((sample) => sample[metric])));
      }
    }
  }
  const markdown = await readFile(join(output, "startup.md"), "utf8");
  assert.match(markdown, /## HLS playback/);
  assert.equal(markdown.split("\n").filter((line) => /^\| (desktop|mobile|tv) \(/.test(line)).length, 6);
});
