import { execFileSync } from "node:child_process";
import { readFile, mkdir, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { fixture, heapSampleIntervalMs, measurePlayback, playbackFile, profiles } from "./wasm-startup-report-playback.mjs";

const sampleCount = 5;
const variants = ["wasm-release", "wasm-threaded"];
const sourceRoot = fileURLToPath(new URL("../../..", import.meta.url));
const startupMetrics = ["moduleMs", "streamingMs"];
const playbackMetrics = ["firstFrameMs", "peakWasmHeapBytes", "peakJsHeapBytes"];
const wasmHeapBudgets = JSON.parse(await readFile(new URL("./wasm-startup-report-budgets.json", import.meta.url), "utf8"));

export function playbackHeapResults(playbackProfiles) {
  return Object.keys(profiles).flatMap((profile) => variants.map((variant) => {
    const limitBytes = wasmHeapBudgets[variant];
    if (!Number.isSafeInteger(limitBytes) || limitBytes <= 0) {
      throw new Error(`Invalid WASM heap budget for ${variant}`);
    }
    const { samples, peakWasmHeapBytes } = playbackProfiles[profile].results[variant];
    const initialBytes = Math.max(...samples.map((sample) => sample.initialWasmHeapBytes));
    const peakBytes = peakWasmHeapBytes.max;
    return { profile, variant, initialBytes, peakBytes, limitBytes, passed: peakBytes <= limitBytes };
  }));
}

function variantOrder(round) {
  return round % 2 === 0 ? variants : [...variants].reverse();
}

export function summarise(samples) {
  if (!samples.length || samples.some((sample) => !Number.isFinite(sample) || sample < 0)) {
    throw new Error("Startup samples must be non-negative finite numbers");
  }
  return sampleRange(samples);
}

function sampleRange(samples) {
  const sorted = [...samples].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return {
    median: sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2,
    min: sorted[0],
    max: sorted.at(-1),
  };
}

export function pairedSummary(base, head) {
  if (base.length !== head.length) {
    throw new Error("Paired samples must have equal lengths");
  }
  summarise(base);
  summarise(head);
  return sampleRange(head.map((value, index) => value - base[index]));
}

function measurements(samples, metrics) {
  return Object.fromEntries(metrics.map((metric) => [metric, samples.map((sample) => sample[metric])]));
}

function summariseBuilds(samplesByBuild, metrics) {
  return Object.fromEntries(Object.entries(samplesByBuild).map(([variant, samples]) => [
    variant,
    {
      samples,
      ...Object.fromEntries(Object.entries(measurements(samples, metrics))
        .map(([metric, values]) => [metric, summarise(values)])),
    },
  ]));
}

function compareBuilds(base, head, metrics) {
  return Object.fromEntries(variants.map((variant) => {
    const baseValues = measurements(base[variant].samples, metrics);
    const headValues = measurements(head[variant].samples, metrics);
    return [variant, Object.fromEntries(metrics.map((metric) => [
      metric, pairedSummary(baseValues[metric], headValues[metric]),
    ]))];
  }));
}

async function measureBuilds(revisions, metrics, measure) {
  const samples = Object.fromEntries(revisions.map((revision) => [
    revision, Object.fromEntries(variants.map((variant) => [variant, []])),
  ]));
  for (let round = 0; round < sampleCount; round++) {
    const order = round % 2 === 0 ? revisions : [...revisions].reverse();
    for (const variant of variantOrder(round)) {
      for (const revision of order) {
        try {
          samples[revision][variant].push(await measure(revision, variant));
        } catch (error) {
          throw new Error(`${revision}, ${variant}, sample ${round + 1}: ${error.message}`, { cause: error });
        }
      }
    }
  }
  return Object.fromEntries(revisions.map((revision) => [revision, summariseBuilds(samples[revision], metrics)]));
}

async function measureStartup(browser, url, bundle) {
  const context = await browser.newContext();
  try {
    const page = await context.newPage();
    await page.goto(url);
    return await page.evaluate(async (bundle) => {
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
      const { default: createModule } = await import(new URL(bundle, location.href).href);
      const start = performance.now();
      const module = await createModule();
      const moduleMs = performance.now() - start;
      if (calls !== 1 || !Number.isFinite(streamingMs) || !module.HEAPU8) {
        throw new Error("Module did not initialise through streaming instantiation");
      }
      return { moduleMs, streamingMs };
    }, bundle);
  } finally {
    await context.close();
  }
}

function revisionOf(root) {
  return execFileSync("git", ["-C", root, "rev-parse", "HEAD"], { encoding: "utf8" }).trim();
}

export async function run(buildRoot, outputDir, baseCheckout) {
  const playwright = process.env.LUX_PLAYWRIGHT_PATH
    ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
    : await import("playwright");
  const sources = { head: sourceRoot };
  const buildRoots = { head: buildRoot };
  if (baseCheckout) {
    sources.base = resolve(baseCheckout);
    buildRoots.base = resolve(baseCheckout, "build");
  }
  const revisions = Object.keys(sources);
  const files = {};
  for (const [revision, root] of Object.entries(buildRoots)) {
    for (const variant of variants) {
      for (const extension of ["mjs", "wasm"]) {
        files[`/${revision}/${variant}/lux_web_bindings.${extension}`] =
          await readFile(resolve(root, variant, `web/lux_web_bindings.${extension}`));
      }
    }
  }
  const server = createServer(async (request, response) => {
    const headers = {
      "cross-origin-opener-policy": "same-origin",
      "cross-origin-embedder-policy": "require-corp",
      "cache-control": "no-store",
    };
    const route = /^\/(head|base)(\/.*)$/.exec(request.url);
    if (route && sources[route[1]] && route[2] === "/") {
      response.writeHead(200, { ...headers, "content-type": "text/html" }).end("");
      return;
    }
    const bundle = Object.hasOwn(files, request.url) ? files[request.url] : null;
    if (bundle) {
      response.writeHead(200, {
        ...headers,
        "content-type": request.url.endsWith(".wasm") ? "application/wasm" : "text/javascript",
      }).end(bundle);
      return;
    }
    try {
      const asset = route && sources[route[1]] && route[2].startsWith("/web/")
        ? await playbackFile(route[2], sources[route[1]])
        : request.url.startsWith("/hls/") && await playbackFile(request.url, sourceRoot);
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
    const startup = await measureBuilds(revisions, startupMetrics, (revision, variant) =>
      measureStartup(browser, `${origin}${revision}/`, `${variant}/lux_web_bindings.mjs`));
    const playbackProfiles = {};
    for (const [name, profile] of Object.entries(profiles)) {
      try {
        playbackProfiles[name] = await measureBuilds(revisions, playbackMetrics, (revision, variant) =>
          measurePlayback(browser, `${origin}${revision}/`, `${variant}/lux_web_bindings.mjs`, profile));
      } catch (error) {
        throw new Error(`Playback failed for ${name}: ${error.message}`, { cause: error });
      }
    }
    const playbackFor = (revision) => Object.fromEntries(Object.entries(profiles).map(([name, profile]) => [
      name, { ...profile, results: playbackProfiles[name][revision] },
    ]));
    const results = startup.head;
    const headProfiles = playbackFor("head");
    const heapResults = playbackHeapResults(headProfiles);
    const report = {
      browser: `Chromium ${browser.version()}`,
      host: { platform: process.platform, architecture: process.arch },
      samplesPerVariant: sampleCount,
      results,
      playback: { fixture, heapSampleIntervalMs, profiles: headProfiles, wasmHeapBudgets: heapResults },
    };
    if (baseCheckout) {
      report.baseline = {
        testedRevision: revisionOf(sourceRoot),
        baseRevision: revisionOf(sources.base),
        results: startup.base,
        playbackProfiles: playbackFor("base"),
      };
      report.pairedDeltas = {
        results: compareBuilds(startup.base, results, startupMetrics),
        playbackProfiles: Object.fromEntries(Object.entries(playbackProfiles).map(([name, builds]) => [
          name, compareBuilds(builds.base, builds.head, playbackMetrics),
        ])),
      };
    }
    await mkdir(outputDir, { recursive: true });
    await writeFile(resolve(outputDir, "startup.json"), JSON.stringify(report, null, 2) + "\n");
    const lines = [
      "# WASM startup report",
      "",
      `${report.browser} used five fresh browser contexts per variant and revision, alternating order over local HTTP with caching disabled.`,
      "Times are milliseconds; ranges show the minimum and maximum of the samples.",
      "",
      "| Build | Module median (range) | Streaming median (range) |",
      "|---|---:|---:|",
    ];
    const format = (value, scale = 1) =>
      `${(value.median / scale).toFixed(2)} (${(value.min / scale).toFixed(2)} to ${(value.max / scale).toFixed(2)})`;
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
    for (const [name, { viewport, cpuThrottleRate, results }] of Object.entries(headProfiles)) {
      for (const [variant, { firstFrameMs, peakWasmHeapBytes, peakJsHeapBytes }] of Object.entries(results)) {
        lines.push(`| ${name} (${viewport.width}×${viewport.height}, ${cpuThrottleRate}×) | ${variant} | ${format(firstFrameMs)} | ${format(peakWasmHeapBytes, 2 ** 20)} | ${format(peakJsHeapBytes, 2 ** 20)} |`);
      }
    }
    lines.push(
      "",
      "## HLS fixture WASM linear memory budget",
      "",
      "| Profile | Build | Max initial bytes | Max sampled bytes | Limit bytes | Result |",
      "|---|---|---:|---:|---:|---|",
    );
    for (const { profile, variant, initialBytes, peakBytes, limitBytes, passed } of heapResults) {
      lines.push(`| ${profile} | ${variant} | ${initialBytes} | ${peakBytes} | ${limitBytes} | ${passed ? "Pass" : "Fail"} |`);
    }
    if (report.baseline) {
      const { testedRevision, baseRevision } = report.baseline;
      lines.push(
        "",
        "## Paired change against the pull request base",
        "",
        `Tested revision \`${testedRevision}\`, base \`${baseRevision}\`.`,
        "Each cell shows the median and range of the paired head minus base samples.",
        "",
        "| Build | Module delta ms | Streaming delta ms |",
        "|---|---:|---:|",
      );
      for (const [variant, { moduleMs, streamingMs }] of Object.entries(report.pairedDeltas.results)) {
        lines.push(`| ${variant} | ${format(moduleMs)} | ${format(streamingMs)} |`);
      }
      lines.push(
        "",
        "| Profile | Build | First frame delta ms | WASM delta MiB | JavaScript delta MiB |",
        "|---|---|---:|---:|---:|",
      );
      for (const [name, builds] of Object.entries(report.pairedDeltas.playbackProfiles)) {
        for (const [variant, { firstFrameMs, peakWasmHeapBytes, peakJsHeapBytes }] of Object.entries(builds)) {
          lines.push(`| ${name} | ${variant} | ${format(firstFrameMs)} | ${format(peakWasmHeapBytes, 2 ** 20)} | ${format(peakJsHeapBytes, 2 ** 20)} |`);
        }
      }
    }
    lines.push("", "Timing and JavaScript heap measurements are informational. The WASM limit applies to this HLS fixture.", "");
    await writeFile(resolve(outputDir, "startup.md"), lines.join("\n"));
    const failures = heapResults.filter(({ passed }) => !passed);
    if (failures.length) {
      throw new Error(failures.map(({ profile, variant, initialBytes, peakBytes, limitBytes }) =>
        `${profile}/${variant}: WASM linear memory peaked at ${peakBytes} bytes (initial ${initialBytes}, limit ${limitBytes})`)
        .join("\n"));
    }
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
  const [buildRoot, outputDir, baseCheckout, ...extra] = process.argv.slice(2);
  if (!buildRoot || !outputDir || extra.length) {
    throw new Error("Usage: node tools/site/scripts/wasm-startup-report.mjs <build-root> <output-dir> [base-checkout]");
  }
  await run(buildRoot, outputDir, baseCheckout);
}
