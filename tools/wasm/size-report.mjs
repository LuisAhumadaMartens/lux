import { execFileSync } from "node:child_process";
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { pathToFileURL } from "node:url";
import { join } from "node:path";
import { brotliCompressSync, constants, gzipSync } from "node:zlib";

export function measure(data) {
  return {
    raw: data.length,
    gzip: gzipSync(data, { level: 9 }).length,
    brotli: brotliCompressSync(data, {
      params: { [constants.BROTLI_PARAM_QUALITY]: 11 },
    }).length,
  };
}

export function checkBudget(variant, sizes, budget) {
  const failures = [];
  for (const artifact of ["wasm", "mjs"]) {
    for (const encoding of ["raw", "gzip", "brotli"]) {
      const limit = budget?.[artifact]?.[encoding];
      const actual = sizes?.[artifact]?.[encoding];
      if (!Number.isSafeInteger(limit) || limit <= 0 ||
          !Number.isSafeInteger(actual) || actual < 0) {
        throw new Error(`Invalid ${variant} ${artifact} ${encoding} size or budget`);
      }
      if (actual > limit) {
        failures.push(`${variant} ${artifact} ${encoding}: ${actual} bytes exceeds ${limit} bytes`);
      }
    }
  }
  return failures;
}

export function largestFunctions(metrics, symbolMap, limit = 30) {
  const indices = new Map(Array.from(metrics.matchAll(/^(\d+):(.+)$/gm),
    ([, index, label]) => [label, Number(index)]));
  const symbols = new Map(Array.from(symbolMap.matchAll(/^(\d+):(.+)$/gm),
    ([, index, name]) => [Number(index), name]));
  const functions = [];
  for (const block of metrics.split(/(?=^func: )/m)) {
    const match = /^func: (.+)\n\s*\[binary-bytes\]\s*:\s*(\d+)/m.exec(block);
    if (!match) continue;
    const [, label, bytes] = match;
    const index = indices.get(label);
    if (index === undefined) throw new Error(`Missing WASM index for function ${label}`);
    const name = symbols.get(index) ?? `<WASM function ${index}>`;
    functions.push({ index, name, bytes: Number(bytes) });
  }
  if (functions.length === 0) throw new Error("wasm-opt returned no function metrics");
  if (symbols.size === 0) throw new Error("WASM symbol map is empty");
  return functions.sort((a, b) => b.bytes - a.bytes || a.index - b.index).slice(0, limit);
}

export function report(buildRoot, outputDir, budgets, wasmOpt, baselineRoot) {
  mkdirSync(outputDir, { recursive: true });
  const results = {};
  const failures = [];
  const lines = baselineRoot
    ? ["# WASM size report", "", "| Build | Artefact | Raw bytes | Gzip bytes | Brotli bytes | Raw delta | Gzip delta | Brotli delta |", "|---|---|---:|---:|---:|---:|---:|---:|"]
    : ["# WASM size report", "", "| Build | Artefact | Raw bytes | Gzip bytes | Brotli bytes |", "|---|---|---:|---:|---:|"];
  for (const variant of ["wasm-release", "wasm-threaded"]) {
    const base = join(buildRoot, variant, "web", "lux_web_bindings");
    const sizes = {
      wasm: measure(readFileSync(`${base}.wasm`)),
      mjs: measure(readFileSync(`${base}.mjs`)),
    };
    let baseline;
    let delta;
    if (baselineRoot) {
      baseline = {};
      delta = {};
      for (const artifact of ["wasm", "mjs"]) {
        const path = join(baselineRoot, variant, "web", `lux_web_bindings.${artifact}`);
        let data;
        try {
          data = readFileSync(path);
        } catch (error) {
          if (error.code === "ENOENT") throw new Error(`Missing baseline artifact: ${path}`, { cause: error });
          throw error;
        }
        baseline[artifact] = measure(data);
        delta[artifact] = Object.fromEntries(
          Object.keys(sizes[artifact]).map((encoding) => [encoding, sizes[artifact][encoding] - baseline[artifact][encoding]]),
        );
      }
    }
    const symbolMap = readFileSync(`${base}.mjs.symbols`, "utf8");
    const metrics = execFileSync(wasmOpt,
      ["--all-features", "--print-function-map", "--func-metrics", `${base}.wasm`, "-o", "/dev/null"],
      { encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
    const functions = largestFunctions(metrics, symbolMap);
    results[variant] = { sizes, functions };
    if (baselineRoot) Object.assign(results[variant], { baseline, delta });
    failures.push(...checkBudget(variant, sizes, budgets[variant]));
    for (const [artifact, size] of Object.entries(sizes)) {
      const deltas = baselineRoot
        ? ` ${Object.values(delta[artifact]).map((value) => value >= 0 ? `+${value}` : `${value}`).join(" | ")} |`
        : "";
      lines.push(`| ${variant} | ${artifact} | ${size.raw} | ${size.gzip} | ${size.brotli} |${deltas}`);
    }
    writeFileSync(join(outputDir, `${variant}-functions.txt`),
      functions.map((entry) => `${entry.bytes}\t${entry.name}`).join("\n") + "\n");
  }
  if (baselineRoot) lines.push("", "Deltas are current minus baseline bytes.", "");
  lines.push("", "The function lists rank functions by code bytes and use indices for unnamed functions.", "");
  if (failures.length) lines.push("## Budget failures", "", ...failures.map((failure) => `- ${failure}`), "");
  writeFileSync(join(outputDir, "sizes.json"), JSON.stringify(results, null, 2) + "\n");
  writeFileSync(join(outputDir, "sizes.md"), lines.join("\n"));
  return failures;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [buildRoot, outputDir, baselineRoot, ...extra] = process.argv.slice(2);
  if (!buildRoot || !outputDir || baselineRoot === "" || extra.length || !process.env.EMSDK) {
    throw new Error("Usage: EMSDK=<sdk> node tools/wasm/size-report.mjs <build-root> <output-dir> [baseline-build-root]");
  }
  const budgets = JSON.parse(readFileSync(new URL("./size-budgets.json", import.meta.url), "utf8"));
  const failures = report(buildRoot, outputDir, budgets, join(process.env.EMSDK, "upstream/bin/wasm-opt"), baselineRoot);
  if (failures.length) {
    for (const failure of failures) console.error(failure);
    process.exitCode = 1;
  }
}
