import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { chmodSync, mkdirSync, readFileSync, rmSync, unlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { checkBudget, largestFunctions, measure, report } from "./size-report.mjs";

function fixture(t) {
  const root = join(process.cwd(), `.wasm-size-test-${randomUUID()}`);
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const build = join(root, "build");
  const baseline = join(root, "baseline");
  for (const [dir, data] of [
    [build, { "wasm-release": ["a".repeat(200), "a"], "wasm-threaded": ["same", "same"] }],
    [baseline, { "wasm-release": ["a", "a".repeat(200)], "wasm-threaded": ["same", "same"] }],
  ]) {
    for (const [variant, artifacts] of Object.entries(data)) {
      const base = join(dir, variant, "web");
      mkdirSync(base, { recursive: true });
      writeFileSync(join(base, "lux_web_bindings.wasm"), artifacts[0]);
      writeFileSync(join(base, "lux_web_bindings.mjs"), artifacts[1]);
      if (dir === build) writeFileSync(join(base, "lux_web_bindings.mjs.symbols"), "0:imported\n1:lux::render()\n");
    }
  }
  const wasmOpt = join(root, "sdk", "upstream", "bin", "wasm-opt");
  mkdirSync(join(root, "sdk", "upstream", "bin"), { recursive: true });
  writeFileSync(wasmOpt, "#!/usr/bin/env node\nprocess.stdout.write('0:fimport$0\\n1:0\\nMetrics\\nfunc: 0\\n [binary-bytes] : 42\\n');\n");
  chmodSync(wasmOpt, 0o755);
  const sizes = { wasm: { raw: 1000, gzip: 1000, brotli: 1000 }, mjs: { raw: 1000, gzip: 1000, brotli: 1000 } };
  return { root, build, baseline, wasmOpt, budgets: { "wasm-release": sizes, "wasm-threaded": sizes } };
}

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

test("uses absolute WASM indices to rank symbols when imports precede definitions", () => {
  const metrics = "0:fimport$0\n1:fimport$1\n2:0\n3:1\nMetrics\nglobal\n [funcs] : 2\nfunc: 0\n [binary-bytes] : 4\nfunc: 1\n [binary-bytes] : 12\n";
  const symbols = "0:fetch\n1:clock\n2:umbra::parse()\n3:penumbra::render()\n";
  assert.deepEqual(largestFunctions(metrics, symbols), [
    { index: 3, name: "penumbra::render()", bytes: 12 },
    { index: 2, name: "umbra::parse()", bytes: 4 },
  ]);
  assert.equal(largestFunctions(metrics, symbols, 1).length, 1);
});

test("uses the WASM index when the symbol map omits a function", () => {
  const metrics = "3:0\nMetrics\nfunc: 0\n [binary-bytes] : 12\n";
  assert.deepEqual(largestFunctions(metrics, "0:fetch\n"), [
    { index: 3, name: "<WASM function 3>", bytes: 12 },
  ]);
});

test("rejects incomplete function metrics and an empty symbol map", () => {
  const metrics = "3:0\nMetrics\nfunc: 0\n [binary-bytes] : 12\n";
  assert.throws(() => largestFunctions(metrics, ""), /symbol map is empty/);
  assert.throws(() => largestFunctions(metrics.slice(4), "3:render\n"), /Missing WASM index for function 0/);
  assert.throws(() => largestFunctions("Metrics", ""), /no function metrics/);
});

test("reports measured baselines and signed deltas alongside symbol attribution", (t) => {
  const { root, build, baseline, wasmOpt, budgets } = fixture(t);
  const output = join(root, "report");
  assert.deepEqual(report(build, output, budgets, wasmOpt, baseline), []);
  const json = JSON.parse(readFileSync(join(output, "sizes.json"), "utf8"));
  const markdown = readFileSync(join(output, "sizes.md"), "utf8");
  for (const variant of ["wasm-release", "wasm-threaded"]) {
    for (const artifact of ["wasm", "mjs"]) {
      const expected = measure(readFileSync(join(baseline, variant, "web", `lux_web_bindings.${artifact}`)));
      assert.deepEqual(json[variant].baseline[artifact], expected);
      for (const encoding of ["raw", "gzip", "brotli"]) {
        assert.equal(json[variant].delta[artifact][encoding], json[variant].sizes[artifact][encoding] - expected[encoding]);
      }
    }
  }
  assert.equal(json["wasm-release"].delta.wasm.raw, 199);
  assert.equal(json["wasm-release"].delta.mjs.raw, -199);
  assert.equal(json["wasm-threaded"].delta.wasm.raw, 0);
  assert.match(markdown, /\| wasm-release \| wasm \|.*\| \+199 \|/);
  assert.match(markdown, /\| wasm-release \| mjs \|.*\| -199 \|/);
  assert.match(markdown, /\| wasm-threaded \| wasm \|.*\| \+0 \|/);
  assert.match(markdown, /current minus baseline bytes/);
  assert.match(readFileSync(join(output, "wasm-release-functions.txt"), "utf8"), /^42\tlux::render\(\)\n$/);
  assert.deepEqual(json["wasm-threaded"].functions, [{ index: 1, name: "lux::render()", bytes: 42 }]);

  assert.deepEqual(report(build, output, budgets, wasmOpt), []);
  const withoutBaseline = JSON.parse(readFileSync(join(output, "sizes.json"), "utf8"));
  assert.deepEqual(Object.keys(withoutBaseline["wasm-release"]), ["sizes", "functions"]);
  assert.doesNotMatch(readFileSync(join(output, "sizes.md"), "utf8"), /delta/i);
});

test("checks budgets against current sizes even with a baseline", (t) => {
  const { root, build, baseline, wasmOpt, budgets } = fixture(t);
  budgets["wasm-release"] = {
    ...budgets["wasm-release"],
    wasm: { ...budgets["wasm-release"].wasm, raw: 100 },
    mjs: { ...budgets["wasm-release"].mjs, raw: 100 },
  };
  const output = join(root, "report");
  assert.deepEqual(report(build, output, budgets, wasmOpt, baseline), [
    "wasm-release wasm raw: 200 bytes exceeds 100 bytes",
  ]);
  assert.match(readFileSync(join(output, "sizes.md"), "utf8"), /wasm-release wasm raw: 200 bytes exceeds 100 bytes/);
});

test("CLI compares builds and explicitly fails for a missing baseline artifact", (t) => {
  const { root, build, baseline } = fixture(t);
  const output = join(root, "report");
  const script = fileURLToPath(new URL("./size-report.mjs", import.meta.url));
  const args = [script, build, output, baseline];
  const options = { encoding: "utf8", env: { ...process.env, EMSDK: join(root, "sdk") } };
  const success = spawnSync(process.execPath, args, options);
  assert.equal(success.status, 0, success.stderr);
  assert.equal(JSON.parse(readFileSync(join(output, "sizes.json"), "utf8"))["wasm-release"].delta.wasm.raw, 199);
  const missing = join(baseline, "wasm-threaded", "web", "lux_web_bindings.mjs");
  unlinkSync(missing);
  const failure = spawnSync(process.execPath, args, options);
  assert.notEqual(failure.status, 0);
  assert.ok(failure.stderr.includes(`Missing baseline artifact: ${missing}`));
  const absentRoot = join(root, "absent");
  const absent = spawnSync(process.execPath, [script, build, output, absentRoot], options);
  assert.notEqual(absent.status, 0);
  assert.ok(absent.stderr.includes(`Missing baseline artifact: ${join(absentRoot, "wasm-release", "web", "lux_web_bindings.wasm")}`));
});
