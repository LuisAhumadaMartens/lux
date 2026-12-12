import assert from "node:assert/strict";
import { test } from "node:test";
import { browserTypes, createFixtureServer, skipWebBrowser } from "./mse-browser-fixture.mjs";

for (const browserType of browserTypes) {
  test(`${browserType.name()} presents intact DASH frames after a seek during a quality change`, {
    skip: skipWebBrowser(browserType),
  }, async () => {
    const { server, origin, requests } = await createFixtureServer();
    const releaseInitial = Promise.withResolvers();
    let browser;
    try {
      browser = await browserType.launch({ headless: true });
      const page = await browser.newPage();
      const failures = [];
      page.on("pageerror", (error) => failures.push(error.message));
      await page.route("**/seek-stamped/video_1_2.m4s", async (route) => {
        await releaseInitial.promise;
        const response = await route.fetch();
        await route.fulfill({
          response,
          headers: { ...response.headers(), "cmsd-dynamic": "\"local\";mb=1000" },
        });
      });
      await page.goto(origin);
      await page.evaluate(async (drawVideoElement) => {
        const { LuxPlayer } = await import("/lux.mjs");
        const { createCanvasStampReader, createEvidenceRecorder } = await import("/evidence.mjs");
        const { default: createModule } = await import("/lux_web_bindings.mjs");
        const video = document.createElement("video");
        video.muted = true;
        video.playsInline = true;
        video.style.width = "320px";
        video.style.height = "192px";
        const player = LuxPlayer.create(await createModule(), { video });
        player.setSetting("buffer.forward_goal_ms", 2000);
        player.setSetting("abr.default_bandwidth_bps", 2000000);
        player.setSetting("network.cmsd.enabled", true);
        const recorder = createEvidenceRecorder(video, {
          readStamp: createCanvasStampReader({ drawVideoElement }),
        });
        const errors = [];
        const seeked = [];
        player.addEventListener("error", () => errors.push(player.error?.message));
        player.addEventListener("seeked", () => seeked.push(player.currentTime));
        player.src = new URL("/seek-stamped/manifest.mpd", location.href).href;
        const button = document.createElement("button");
        button.textContent = "Play";
        button.addEventListener("click", () => {
          player.play().catch((error) => errors.push(error.message));
        });
        document.body.append(video, button);
        globalThis.fixture = { player, video, recorder, errors, seeked };
      }, browserType.name() === "webkit");
      await page.getByRole("button", { name: "Play" }).click();
      await page.waitForFunction(() => globalThis.fixture.video.currentTime > 0.2, undefined, { timeout: 10000 });
      assert.equal(await page.evaluate(() => globalThis.fixture.video.videoWidth), 320);
      await page.evaluate(() => {
        const { video } = globalThis.fixture;
        video.style.width = "120px";
        video.style.height = "72px";
      });
      await page.waitForFunction(() => {
        const { displayWidth, displayHeight } = globalThis.fixture.player.getStatistics();
        return displayWidth === 120 && displayHeight === 72;
      }, undefined, { timeout: 10000 });
      releaseInitial.resolve();
      await page.waitForFunction(() =>
        globalThis.fixture.player.getStatistics().renditionSwitchCount > 0n, undefined, { timeout: 10000 })
        .catch((error) => {
          throw new Error(`lower rendition did not reach the engine: ${JSON.stringify(requests)}`, { cause: error });
        });
      const target = 8.4;
      const before = await page.evaluate((time) => {
        const { player, video } = globalThis.fixture;
        const state = {
          position: video.currentTime,
          width: video.videoWidth,
          buffered: Array.from({ length: video.buffered.length }, (_, index) =>
            [video.buffered.start(index), video.buffered.end(index)]),
        };
        player.currentTime = time;
        return state;
      }, target);
      assert.equal(before.width, 320);
      assert.ok(before.position < target);
      assert.ok(before.buffered.every(([start, end]) => target < start || target >= end));
      await page.waitForFunction((time) => {
        const { player, video, errors, seeked } = globalThis.fixture;
        return errors.length > 0 || player.error || video.error ||
          (seeked.length > 0 && video.currentTime >= time + 0.4);
      }, target, { timeout: 10000 });
      const result = await page.evaluate(() => {
        const { player, video, recorder, errors, seeked } = globalThis.fixture;
        const quality = video.getVideoPlaybackQuality();
        const state = {
          errors,
          playerError: player.error?.message ?? null,
          videoError: video.error?.message ?? null,
          seeked,
          corrupt: quality.corruptedVideoFrames ?? 0,
          lines: recorder.lines(),
        };
        recorder.stop();
        player.dispose();
        return state;
      });
      assert.deepEqual(failures, []);
      assert.deepEqual([result.errors, result.playerError, result.videoError], [[], null, null]);
      assert.equal(result.seeked.length, 1);
      assert.ok(Math.abs(result.seeked[0] - target) <= 1 / 25);
      assert.equal(result.corrupt, 0);
      const frames = result.lines.map((line) => JSON.parse(line)).filter((record) =>
        record.kind === "video_presented" && record.pts_us >= target * 1e6);
      const stamped = frames.filter((frame) => frame.frame !== undefined);
      assert.ok(stamped.length >= 3, JSON.stringify(frames));
      for (const frame of stamped) {
        assert.equal(frame.stream, 1, JSON.stringify(frame));
        assert.equal(frame.frame, Math.round(frame.pts_us * 25 / 1e6), JSON.stringify(frame));
      }
    } finally {
      releaseInitial.resolve();
      await browser?.close();
      server.closeAllConnections();
      await new Promise((resolve, reject) => server.close((error) => error ? reject(error) : resolve()));
    }
  });
}
