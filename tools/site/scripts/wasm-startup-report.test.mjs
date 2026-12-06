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

test("reports real streaming instantiation for both bundles", {
  skip: process.env.LUX_TEST_WASM_STARTUP !== "1",
}, async (t) => {
  const output = await mkdtemp(join(tmpdir(), "lux-wasm-startup-"));
  t.after(() => rm(output, { recursive: true, force: true }));
  const root = resolve(fileURLToPath(new URL("../../..", import.meta.url)), "build");
  await run(root, output);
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
  assert.match(await readFile(join(output, "startup.md"), "utf8"), /not playback/);
});
