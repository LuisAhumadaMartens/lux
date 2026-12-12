import { readFile } from "node:fs/promises";
import { extname } from "node:path";
import { setInterval } from "node:timers/promises";

export const fixture = "/hls/master.m3u8";
export const heapSampleIntervalMs = 100;
export const profiles = {
  desktop: { cpuThrottleRate: 1, viewport: { width: 1280, height: 720 } },
  mobile: { cpuThrottleRate: 4, viewport: { width: 390, height: 844 } },
  tv: { cpuThrottleRate: 6, viewport: { width: 1920, height: 1080 } },
};

export async function playbackFile(path) {
  let file;
  if (/^\/web\/(?:generated\/)?[a-z_]+\.mjs$/.test(path)) {
    file = new URL(`../../../${path.slice(1)}`, import.meta.url);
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

export async function measurePlayback(browser, origin, variant, { viewport, cpuThrottleRate }) {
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
    const playback = page.evaluate(async ({ variant, fixture, heapSampleIntervalMs }) => {
      if (!crossOriginIsolated) throw new Error("Cross-origin isolation is required");
      const start = performance.now();
      const [{ LuxPlayer }, { default: createModule }] = await Promise.all([
        import("/web/lux.mjs"),
        import(`/${variant}/lux_web_bindings.mjs`),
      ]);
      const module = await createModule();
      const initialWasmHeapBytes = module.HEAPU8.byteLength;
      let peakWasmHeapBytes = initialWasmHeapBytes;
      const sampleWasmHeap = () => {
        peakWasmHeapBytes = Math.max(peakWasmHeapBytes, module.HEAPU8.byteLength);
      };
      const video = document.createElement("video");
      video.muted = true;
      video.playsInline = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const timer = setInterval(sampleWasmHeap, heapSampleIntervalMs);
      let frameRequest;
      try {
        player.muted = true;
        player.setSetting("abr.max_height", 90);
        const firstFrame = new Promise((resolve) => {
          frameRequest = video.requestVideoFrameCallback((now) => resolve(now - start));
        });
        const ended = new Promise((resolve, reject) => {
          video.addEventListener("ended", resolve, { once: true });
          video.addEventListener("error", () => reject(new Error(video.error.message)), { once: true });
        });
        player.src = new URL(fixture, location.href).href;
        player.load();
        const [firstFrameMs] = await Promise.all([firstFrame, ended, player.play()]);
        const quality = video.getVideoPlaybackQuality();
        if (!video.currentSrc.startsWith("blob:") || video.videoWidth !== 160 || video.videoHeight !== 90 ||
            quality.totalVideoFrames - quality.droppedVideoFrames < 2 || player.error) {
          throw new Error("The benchmark did not play the reference HLS rendition through MSE");
        }
        sampleWasmHeap();
        return { firstFrameMs, initialWasmHeapBytes, peakWasmHeapBytes };
      } finally {
        clearInterval(timer);
        if (frameRequest !== undefined) video.cancelVideoFrameCallback(frameRequest);
      }
    }, { variant, fixture, heapSampleIntervalMs });
    let deadline;
    const timeout = new Promise((_, reject) => {
      deadline = globalThis.setTimeout(() => reject(new Error("HLS playback benchmark timed out")), 30_000);
    });
    let result;
    try {
      result = await Promise.race([playback, sampling, timeout]);
    } finally {
      clearTimeout(deadline);
      stopSampling.abort();
      await sampling;
    }
    await sampleJsHeap();
    return { ...result, initialJsHeapBytes, peakJsHeapBytes };
  } finally {
    await context.close();
  }
}
