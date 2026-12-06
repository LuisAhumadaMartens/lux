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

export function largestFunctions(metrics, limit = 30) {
  const functions = [];
  for (const block of metrics.split(/(?=^func: )/m)) {
    const match = /^func: (.+)\n\s*\[binary-bytes\]\s*:\s*(\d+)/m.exec(block);
    if (match) functions.push({ name: match[1], bytes: Number(match[2]) });
  }
  if (functions.length === 0) throw new Error("wasm-opt returned no function metrics");
  return functions.sort((a, b) => b.bytes - a.bytes || a.name.localeCompare(b.name)).slice(0, limit);
}

export function report(buildRoot, outputDir, budgets, wasmOpt) {
  mkdirSync(outputDir, { recursive: true });
  const results = {};
  const failures = [];
  const lines = ["# WASM size report", "", "| Build | Artefact | Raw bytes | Gzip bytes | Brotli bytes |", "|---|---|---:|---:|---:|"];
  for (const variant of ["wasm-release", "wasm-threaded"]) {
    const base = join(buildRoot, variant, "web", "lux_web_bindings");
    const sizes = {
      wasm: measure(readFileSync(`${base}.wasm`)),
      mjs: measure(readFileSync(`${base}.mjs`)),
    };
    const metrics = execFileSync(wasmOpt, ["--all-features", "--func-metrics", `${base}.wasm`, "-o", "/dev/null"], { encoding: "utf8", maxBuffer: 64 * 1024 * 1024 });
    const functions = largestFunctions(metrics);
    results[variant] = { sizes, functions };
    failures.push(...checkBudget(variant, sizes, budgets[variant]));
    for (const [artifact, size] of Object.entries(sizes)) {
      lines.push(`| ${variant} | ${artifact} | ${size.raw} | ${size.gzip} | ${size.brotli} |`);
    }
    writeFileSync(join(outputDir, `${variant}-functions.txt`),
      functions.map((entry) => `${entry.bytes}\t${entry.name}`).join("\n") + "\n");
  }
  lines.push("", "Function names are generated indices when the release binary has no name section.", "");
  if (failures.length) lines.push("## Budget failures", "", ...failures.map((failure) => `- ${failure}`), "");
  writeFileSync(join(outputDir, "sizes.json"), JSON.stringify(results, null, 2) + "\n");
  writeFileSync(join(outputDir, "sizes.md"), lines.join("\n"));
  return failures;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [buildRoot, outputDir] = process.argv.slice(2);
  if (!buildRoot || !outputDir || !process.env.EMSDK) {
    throw new Error("Usage: EMSDK=<sdk> node tools/wasm/size-report.mjs <build-root> <output-dir>");
  }
  const budgets = JSON.parse(readFileSync(new URL("./size-budgets.json", import.meta.url), "utf8"));
  const failures = report(buildRoot, outputDir, budgets, join(process.env.EMSDK, "upstream/bin/wasm-opt"));
  if (failures.length) {
    for (const failure of failures) console.error(failure);
    process.exitCode = 1;
  }
}
