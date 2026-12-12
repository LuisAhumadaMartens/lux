import { readFile } from "node:fs/promises";
import { extname, resolve } from "node:path";
import { setInterval } from "node:timers/promises";

export const fixture = "/hls/master.m3u8";
export const heapSampleIntervalMs = 100;
export const profiles = {
  desktop: { cpuThrottleRate: 1, viewport: { width: 1280, height: 720 } },
  mobile: { cpuThrottleRate: 4, viewport: { width: 390, height: 844 } },
  tv: { cpuThrottleRate: 6, viewport: { width: 1920, height: 1080 } },
};

export async function playbackFile(path, sourceRoot) {
  let file;
  if (/^\/web\/(?:generated\/)?[a-z_]+\.mjs$/.test(path)) {
    file = resolve(sourceRoot, path.slice(1));
  } else if (/^\/hls\/(?:master\.m3u8|(?:audio_en|video_low)\/(?:index\.m3u8|init\.mp4|seg_0\.m4s))$/.test(path)) {
    file = new URL(`../../../test/fixtures/web/hls_menu/${path.slice("/hls/".length)}`, import.meta.url);
  } else {
    return null;
  }
  const types = {
    ".mjs": "text/javascript",
    ".m3u8": "application/vnd.apple.mpegurl",
    ".mp4": "video/mp4",
    ".m4s": "video/iso.segment",
  };
  return { type: types[extname(path)], body: await readFile(file) };
}

export async function measurePlayback(browser, origin, bundle, { viewport, cpuThrottleRate }) {
  const context = await browser.newContext({ viewport, locale: "en-US" });
  try {
    const page = await context.newPage();
    const session = await context.newCDPSession(page);
    await session.send("Emulation.setCPUThrottlingRate", { rate: cpuThrottleRate });
    await page.goto(origin);
    const initialJsHeapBytes = (await session.send("Runtime.getHeapUsage")).usedSize;
    let peakJsHeapBytes = initialJsHeapBytes;
    const sampleJsHeap = async () => {
      const { usedSize } = await session.send("Runtime.getHeapUsage");
      peakJsHeapBytes = Math.max(peakJsHeapBytes, usedSize);
    };
    const stopSampling = new AbortController();
    const sampling = (async () => {
      for await (const _ of setInterval(heapSampleIntervalMs, undefined, { signal: stopSampling.signal })) {
        await sampleJsHeap();
      }
    })().catch((error) => {
      if (error.name !== "AbortError") throw error;
    });
    const playback = page.evaluate(async ({ bundle, fixture, heapSampleIntervalMs }) => {
      if (!crossOriginIsolated) throw new Error("Cross-origin isolation is required");
      const start = performance.now();
      const [{ LuxPlayer }, { default: createModule }] = await Promise.all([
        import(new URL("web/lux.mjs", location.href).href),
        import(new URL(bundle, location.href).href),
      ]);
      const instantiateStreaming = WebAssembly.instantiateStreaming;
      let memory;
      WebAssembly.instantiateStreaming = async (source, imports, ...options) => {
        const result = await instantiateStreaming(source, imports, ...options);
        memory = [...Object.values(result.instance.exports),
          ...Object.values(imports ?? {}).flatMap((namespace) => Object.values(namespace))]
          .find((value) => value instanceof WebAssembly.Memory);
        return result;
      };
      let module;
      try {
        module = await createModule();
      } finally {
        WebAssembly.instantiateStreaming = instantiateStreaming;
      }
      if (!memory) throw new Error("Could not observe the playback module's WASM linear memory");
      const initialWasmHeapBytes = memory.buffer.byteLength;
      let peakWasmHeapBytes = initialWasmHeapBytes;
      const sampleWasmHeap = () => {
        peakWasmHeapBytes = Math.max(peakWasmHeapBytes, memory.buffer.byteLength);
      };
      const video = document.createElement("video");
      video.muted = true;
      video.playsInline = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const timer = setInterval(sampleWasmHeap, heapSampleIntervalMs);
      const events = new AbortController();
      let frameRequest;
      try {
        player.muted = true;
        player.setSetting("abr.max_height", 90);
        const firstFrame = new Promise((resolve) => {
          frameRequest = video.requestVideoFrameCallback((now) => resolve(now - start));
        });
        const ended = new Promise((resolve, reject) => {
          const options = { once: true, signal: events.signal };
          video.addEventListener("ended", resolve, options);
          video.addEventListener("error", () => reject(new Error(video.error.message)), options);
          player.addEventListener("error", (event) => {
            reject(new Error(event.detail?.error?.message ?? "Lux playback failed"));
          }, options);
        });
        const play = Promise.resolve().then(() => {
          player.src = new URL(fixture, location.href).href;
          player.load();
          return player.play();
        });
        const [firstFrameMs] = await Promise.all([firstFrame, ended, play]);
        const quality = video.getVideoPlaybackQuality();
        if (!video.currentSrc.startsWith("blob:") || video.videoWidth !== 160 || video.videoHeight !== 90 ||
            quality.totalVideoFrames - quality.droppedVideoFrames < 2 || player.error) {
          throw new Error("The benchmark did not play the reference HLS rendition through MSE");
        }
        sampleWasmHeap();
        return { firstFrameMs, initialWasmHeapBytes, peakWasmHeapBytes };
      } finally {
        clearInterval(timer);
        events.abort();
        if (frameRequest !== undefined) video.cancelVideoFrameCallback(frameRequest);
      }
    }, { bundle, fixture, heapSampleIntervalMs });
    let deadline;
    const timeout = new Promise((_, reject) => {
      deadline = globalThis.setTimeout(() => reject(new Error("HLS playback benchmark timed out")), 30_000);
    });
    try {
      const result = await Promise.race([playback, sampling, timeout]);
      stopSampling.abort();
      await Promise.race([sampling.then(sampleJsHeap), timeout]);
      return { ...result, initialJsHeapBytes, peakJsHeapBytes };
    } finally {
      clearTimeout(deadline);
      stopSampling.abort();
    }
  } finally {
    await context.close();
  }
}
