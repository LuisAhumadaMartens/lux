import assert from "node:assert/strict";
import { test } from "node:test";
import { checkBudget, largestFunctions, measure } from "./size-report.mjs";

test("measures both compressed representations", () => {
  const bytes = Buffer.from("abc".repeat(100));
  const sizes = measure(bytes);
  assert.equal(sizes.raw, bytes.length);
  assert.ok(sizes.gzip < sizes.raw);
  assert.ok(sizes.brotli < sizes.raw);
});

test("reports each exceeded budget and rejects missing limits", () => {
  const sizes = { wasm: { raw: 10, gzip: 5, brotli: 4 }, mjs: { raw: 4, gzip: 3, brotli: 2 } };
  const budget = { wasm: { raw: 9, gzip: 5, brotli: 3 }, mjs: { raw: 4, gzip: 3, brotli: 2 } };
  assert.deepEqual(checkBudget("single", sizes, budget), [
    "single wasm raw: 10 bytes exceeds 9 bytes",
    "single wasm brotli: 4 bytes exceeds 3 bytes",
  ]);
  assert.throws(() => checkBudget("single", sizes, {}), /Invalid single wasm raw/);
});

test("ranks binary function sizes and fails on missing metrics", () => {
  const metrics = "Metrics\nglobal\n [funcs] : 2\nfunc: 7\n [binary-bytes] : 4\nfunc: 9\n [binary-bytes] : 12\n";
  assert.deepEqual(largestFunctions(metrics), [{ name: "9", bytes: 12 }, { name: "7", bytes: 4 }]);
  assert.throws(() => largestFunctions("Metrics"), /no function metrics/);
});
