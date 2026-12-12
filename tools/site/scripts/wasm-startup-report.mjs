import { readFile, mkdir, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { fixture, heapSampleIntervalMs, measurePlayback, playbackFile, profiles } from "./wasm-startup-report-playback.mjs";

const sampleCount = 5;
const variants = ["wasm-release", "wasm-threaded"];

function variantOrder(round) {
  return round % 2 === 0 ? variants : [...variants].reverse();
}

export function summarise(samples) {
  if (!samples.length || samples.some((sample) => !Number.isFinite(sample) || sample < 0)) {
    throw new Error("Startup samples must be non-negative finite numbers");
  }
  const sorted = [...samples].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return {
    median: sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2,
    min: sorted[0],
    max: sorted.at(-1),
  };
}

export async function run(buildRoot, outputDir) {
  const playwright = process.env.LUX_PLAYWRIGHT_PATH
    ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
    : await import("playwright");
  const files = {};
  for (const variant of variants) {
    files[variant] = {
      mjs: await readFile(resolve(buildRoot, variant, "web/lux_web_bindings.mjs")),
      wasm: await readFile(resolve(buildRoot, variant, "web/lux_web_bindings.wasm")),
    };
  }
  const server = createServer(async (request, response) => {
    const headers = {
      "cross-origin-opener-policy": "same-origin",
      "cross-origin-embedder-policy": "require-corp",
      "cache-control": "no-store",
    };
    if (request.url === "/") {
      response.writeHead(200, { ...headers, "content-type": "text/html" }).end("");
      return;
    }
    const match = /^\/(wasm-release|wasm-threaded)\/lux_web_bindings\.(mjs|wasm)$/.exec(request.url);
    if (match) {
      response.writeHead(200, {
        ...headers,
        "content-type": match[2] === "wasm" ? "application/wasm" : "text/javascript",
      }).end(files[match[1]][match[2]]);
      return;
    }
    try {
      const asset = await playbackFile(request.url);
      if (asset) {
        response.writeHead(200, { ...headers, "content-type": asset.type }).end(asset.body);
        return;
      }
    } catch (error) {
      if (error.code !== "ENOENT") {
        response.writeHead(500, headers).end();
        return;
      }
    }
    response.writeHead(404, headers).end();
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  let browser;
  try {
    browser = await playwright.chromium.launch({ headless: true });
    const origin = `http://127.0.0.1:${server.address().port}/`;
    const samplesByVariant = Object.fromEntries(variants.map((variant) => [variant, []]));
    for (let i = 0; i < sampleCount; i++) {
      for (const variant of variantOrder(i)) {
        const context = await browser.newContext();
        try {
          const page = await context.newPage();
          await page.goto(origin);
          samplesByVariant[variant].push(await page.evaluate(async (variant) => {
            if (!crossOriginIsolated) throw new Error("Cross-origin isolation is required");
            const original = WebAssembly.instantiateStreaming;
            let streamingMs;
            let calls = 0;
            WebAssembly.instantiateStreaming = async (...args) => {
              calls++;
              const start = performance.now();
              const result = await original(...args);
              streamingMs = performance.now() - start;
              return result;
            };
            const { default: createModule } = await import(`/${variant}/lux_web_bindings.mjs`);
            const start = performance.now();
            const module = await createModule();
            const moduleMs = performance.now() - start;
            if (calls !== 1 || !Number.isFinite(streamingMs) || !module.HEAPU8) {
              throw new Error("Module did not initialise through streaming instantiation");
            }
            return { moduleMs, streamingMs };
          }, variant));
        } finally {
          await context.close();
        }
      }
    }
    const results = {};
    for (const variant of variants) {
      const samples = samplesByVariant[variant];
      results[variant] = {
        samples,
        moduleMs: summarise(samples.map((sample) => sample.moduleMs)),
        streamingMs: summarise(samples.map((sample) => sample.streamingMs)),
      };
    }
    const playbackProfiles = {};
    for (const [name, profile] of Object.entries(profiles)) {
      const samplesByBuild = Object.fromEntries(variants.map((variant) => [variant, []]));
      for (let i = 0; i < sampleCount; i++) {
        for (const variant of variantOrder(i)) {
          try {
            samplesByBuild[variant].push(await measurePlayback(browser, origin, variant, profile));
          } catch (error) {
            throw new Error(`Playback failed for ${name}, ${variant}, sample ${i + 1}: ${error.message}`, { cause: error });
          }
        }
      }
      const results = {};
      for (const [variant, samples] of Object.entries(samplesByBuild)) {
        results[variant] = {
          samples,
          firstFrameMs: summarise(samples.map((sample) => sample.firstFrameMs)),
          peakWasmHeapBytes: summarise(samples.map((sample) => sample.peakWasmHeapBytes)),
          peakJsHeapBytes: summarise(samples.map((sample) => sample.peakJsHeapBytes)),
        };
      }
      playbackProfiles[name] = { ...profile, results };
    }
    const report = {
      browser: `Chromium ${browser.version()}`,
      host: { platform: process.platform, architecture: process.arch },
      samplesPerVariant: sampleCount,
      results,
      playback: { fixture, heapSampleIntervalMs, profiles: playbackProfiles },
    };
    await mkdir(outputDir, { recursive: true });
    await writeFile(resolve(outputDir, "startup.json"), JSON.stringify(report, null, 2) + "\n");
    const lines = [
      "# WASM startup report",
      "",
      `${report.browser}; five fresh browser contexts per variant, alternating order, local HTTP, no cache.`,
      "Times are milliseconds; ranges show the minimum and maximum of the samples.",
      "",
      "| Build | Module median (range) | Streaming median (range) |",
      "|---|---:|---:|",
    ];
    const format = (value, scale = 1) =>
      `${(value.median / scale).toFixed(2)} (${(value.min / scale).toFixed(2)}-${(value.max / scale).toFixed(2)})`;
    for (const variant of variants) {
      const { moduleMs, streamingMs } = results[variant];
      lines.push(`| ${variant} | ${format(moduleMs)} | ${format(streamingMs)} |`);
    }
    lines.push(
      "",
      "## HLS playback",
      "",
      `First frame includes module startup. Heap columns show sampled peaks in MiB, at ${heapSampleIntervalMs} ms intervals.`,
      "WASM measures linear memory capacity. JavaScript measures used heap in the page's V8 isolate.",
      "",
      "| Profile (viewport, CPU slowdown) | Build | First frame ms | WASM MiB | JavaScript MiB |",
      "|---|---|---:|---:|---:|",
    );
    for (const [name, { viewport, cpuThrottleRate, results }] of Object.entries(playbackProfiles)) {
      for (const [variant, { firstFrameMs, peakWasmHeapBytes, peakJsHeapBytes }] of Object.entries(results)) {
        lines.push(`| ${name} (${viewport.width}×${viewport.height}, ${cpuThrottleRate}×) | ${variant} | ${format(firstFrameMs)} | ${format(peakWasmHeapBytes, 2 ** 20)} | ${format(peakJsHeapBytes, 2 ** 20)} |`);
      }
    }
    lines.push("", "These synthetic profiles provide informational measurements on the host running Chromium.", "");
    await writeFile(resolve(outputDir, "startup.md"), lines.join("\n"));
  } finally {
    try {
      if (browser) await browser.close();
    } finally {
      server.closeAllConnections();
      await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
    }
  }
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  const [buildRoot, outputDir, ...extra] = process.argv.slice(2);
  if (!buildRoot || !outputDir || extra.length) {
    throw new Error("Usage: node tools/site/scripts/wasm-startup-report.mjs <build-root> <output-dir>");
  }
  await run(buildRoot, outputDir);
}
