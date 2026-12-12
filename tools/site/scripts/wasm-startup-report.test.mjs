import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { test } from "node:test";
import { pairedSummary, playbackHeapResults, run, summarise } from "./wasm-startup-report.mjs";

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

test("summarises signed differences within each measurement pair", () => {
  assert.deepEqual(pairedSummary([1, 100, 101], [11, 1, 102]), { median: 1, min: -99, max: 10 });
  assert.throws(() => pairedSummary([1], [1, 2]), /equal lengths/);
  assert.throws(() => pairedSummary([], []), /non-negative finite/);
});

test("checks peak linear memory for each profile and both builds", async () => {
  const budgets = JSON.parse(await readFile(new URL("./wasm-startup-report-budgets.json", import.meta.url), "utf8"));
  const profiles = Object.fromEntries(["desktop", "mobile", "tv"].map((profile) => [
    profile, { results: Object.fromEntries(["wasm-release", "wasm-threaded"].map((variant) => {
      const initialBytes = budgets[variant];
      const peaks = Array(5).fill(initialBytes);
      if (profile === "mobile" && variant === "wasm-threaded") {
        peaks[4] += 64 * 2 ** 10;
      }
      return [variant, {
        samples: peaks.map((peakWasmHeapBytes) => ({ initialWasmHeapBytes: initialBytes, peakWasmHeapBytes })),
        peakWasmHeapBytes: summarise(peaks),
      }];
    })) },
  ]));
  const results = playbackHeapResults(profiles);
  assert.equal(results.length, 6);
  const limitBytes = budgets["wasm-threaded"];
  assert.deepEqual(results.filter(({ passed }) => !passed), [
    { profile: "mobile", variant: "wasm-threaded", initialBytes: limitBytes,
      peakBytes: limitBytes + 64 * 2 ** 10, limitBytes, passed: false },
  ]);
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
  assert.deepEqual(playback.wasmHeapBudgets, playbackHeapResults(playback.profiles));
  assert.ok(playback.wasmHeapBudgets.every(({ passed }) => passed));
  if (process.env.LUX_WASM_STARTUP_EXPECT_BASE === "1") {
    assert.ok(report.baseline);
  }
  if (report.baseline) {
    assert.match(report.baseline.testedRevision, /^[0-9a-f]{40}$/);
    assert.match(report.baseline.baseRevision, /^[0-9a-f]{40}$/);
    for (const variant of ["wasm-release", "wasm-threaded"]) {
      const checkDeltas = (base, head, deltas, metrics) => {
        assert.equal(base.samples.length, 5);
        for (const metric of metrics) {
          const differences = head.samples.map((sample, i) => sample[metric] - base.samples[i][metric]);
          differences.sort((a, b) => a - b);
          assert.deepEqual(deltas[metric], {
            median: differences[2], min: differences[0], max: differences[4],
          });
        }
      };
      checkDeltas(report.baseline.results[variant], report.results[variant],
        report.pairedDeltas.results[variant], ["moduleMs", "streamingMs"]);
      for (const [name, profile] of Object.entries(playback.profiles)) {
        checkDeltas(report.baseline.playbackProfiles[name].results[variant], profile.results[variant],
          report.pairedDeltas.playbackProfiles[name][variant],
          ["firstFrameMs", "peakWasmHeapBytes", "peakJsHeapBytes"]);
      }
    }
  }
  const markdown = await readFile(join(output, "startup.md"), "utf8");
  assert.match(markdown, /## HLS playback/);
  assert.match(markdown, /## HLS fixture WASM linear memory budget/);
  assert.equal(markdown.includes("## Paired change against the pull request base"), Boolean(report.baseline));
  assert.equal(markdown.split("\n").filter((line) => /^\| (desktop|mobile|tv) \(/.test(line)).length, 6);
});
