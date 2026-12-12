import assert from "node:assert/strict";
import { test } from "node:test";
import { browserTypes, createFixtureServer, skipWebBrowser } from "./mse-browser-fixture.mjs";

function damageKeyframe(segment) {
  const damaged = Buffer.from(segment);
  for (let offset = 0; offset + 8 <= damaged.length;) {
    const size = damaged.readUInt32BE(offset);
    assert.ok(size >= 8 && offset + size <= damaged.length);
    if (damaged.toString("ascii", offset + 4, offset + 8) === "mdat") {
      const firstAccessUnit = offset + 8;
      for (let nal = firstAccessUnit; nal + 4 < offset + size;) {
        const length = damaged.readUInt32BE(nal);
        assert.ok(length > 0 && nal + 4 + length <= offset + size);
        if ((damaged[nal + 4] & 0x1f) === 5) {
          damaged.fill(0, nal + 5, nal + 4 + length);
          return damaged;
        }
        nal += 4 + length;
      }
      assert.fail("DASH fragment has no IDR slice");
    }
    offset += size;
  }
  assert.fail("DASH fragment has no media data");
}

function addDamagedFixture(files) {
  for (const [url, fixture] of files) {
    if (!url.startsWith("/seek-stamped/")) continue;
    files.set(url.replace("/seek-stamped/", "/fault/"), /^\/seek-stamped\/video_[01]_5\.m4s$/.test(url)
      ? { ...fixture, body: damageKeyframe(fixture.body) }
      : fixture);
  }
}

for (const browserType of browserTypes) {
  test(`${browserType.name()} bounds MSE recreation at a damaged DASH keyframe`, {
    skip: skipWebBrowser(browserType),
    timeout: 30000,
  }, async () => {
    const { server, origin, requests } = await createFixtureServer({ addFiles: addDamagedFixture });
    let browser;
    try {
      browser = await browserType.launch({ headless: true });
      const page = await browser.newPage();
      const pageErrors = [];
      page.on("pageerror", (error) => pageErrors.push(error.message));
      await page.goto(origin);
      await page.evaluate(async () => {
        const events = [];
        const elementErrors = [];
        let creations = 0;
        for (const name of ["MediaSource", "ManagedMediaSource"]) {
          if (globalThis[name] === undefined) continue;
          globalThis[name] = new Proxy(globalThis[name], {
            construct(target, args) {
              ++creations;
              return Reflect.construct(target, args);
            },
          });
        }
        const { LuxPlayer } = await import("/lux.mjs");
        const { default: createModule } = await import("/lux_web_bindings.mjs");
        const video = document.createElement("video");
        video.muted = true;
        video.playsInline = true;
        video.addEventListener("error", () => elementErrors.push(video.error?.code));
        const player = LuxPlayer.create(await createModule(), { video });
        player.setSetting("buffer.forward_goal_ms", 2000);
        for (const name of ["error", "playing"]) {
          player.addEventListener(name, ({ detail }) => events.push({ name, code: detail.error?.code }));
        }
        player.src = new URL("/fault/manifest.mpd", location.href).href;
        const play = document.createElement("button");
        play.textContent = "Play";
        play.onclick = () => { globalThis.fixture.started = player.play(); };
        document.body.append(video, play);
        globalThis.fixture = {
          player, video, events, elementErrors,
          get creations() { return creations; },
        };
      });
      await page.getByRole("button", { name: "Play" }).click();
      await page.evaluate(() => globalThis.fixture.started);
      await page.waitForFunction(() => globalThis.fixture.video.currentTime > 0.25, undefined, { timeout: 8000 });
      await page.evaluate(() => { globalThis.fixture.player.currentTime = 8; });
      await page.waitForFunction(() => globalThis.fixture.player.error !== null, undefined, { timeout: 12000 });
      const result = await page.evaluate(async () => {
        const { player, video, events, elementErrors } = globalThis.fixture;
        try {
          for (let frame = 0; frame < 4; ++frame) {
            await new Promise((resolve) => requestAnimationFrame(resolve));
          }
          return {
            creations: globalThis.fixture.creations,
            elementErrors,
            events,
            paused: video.paused,
            terminalCode: player.error?.code,
            decodeCode: MediaError.MEDIA_ERR_DECODE,
          };
        } finally {
          player.dispose();
        }
      });
      const diagnostic = JSON.stringify(result);
      assert.deepEqual(pageErrors, []);
      assert.ok(requests.some(({ url }) => /^\/fault\/video_[01]_5\.m4s$/.test(url)));
      assert.ok(result.elementErrors.includes(result.decodeCode), diagnostic);
      assert.equal(result.terminalCode, result.decodeCode, diagnostic);
      const firstError = result.events.findIndex(({ name }) => name === "error");
      assert.ok(firstError > 0 && result.events[0].name === "playing", diagnostic);
      assert.deepEqual(result.events.slice(firstError), [{ name: "error", code: result.decodeCode }], diagnostic);
      assert.ok(result.creations >= 2 && result.creations <= 3, diagnostic);
      assert.equal(result.paused, true, diagnostic);
    } finally {
      try {
        await browser?.close();
      } finally {
        server.closeAllConnections();
        await new Promise((resolve, reject) => server.close((error) => error ? reject(error) : resolve()));
      }
    }
  });
}
