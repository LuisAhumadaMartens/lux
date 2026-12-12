import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { test } from "node:test";

import { browserTypes, chromium, createFixtureServer, fixtures, repositoryRoot, skip, skipWebBrowser }
  from "./mse-browser-fixture.mjs";

for (const browserType of browserTypes) {
  const browserName = browserType.name();
  const skipSeek = skipWebBrowser(browserType);
  test(`${browserName} presents stamped DASH frames after forward, backward, paused, burst and near-end seeks`, {
    skip: skipSeek, timeout: 30000,
  }, async () => {
    await seekThroughDash(browserType);
  });
}

for (const [path, fixture] of Object.entries(fixtures)) {
  if (fixture.unplayable) {
    test(`reports an error for ${fixture.label} and stays responsive`, { skip }, async () => {
      await rejectFixture(path);
    });
  } else {
    test(`plays ${fixture.label} through the wasm engine and a media element`, { skip }, async (context) => {
      const copies = await playFixture(path, fixture);
      context.diagnostic(JSON.stringify(copies));
    });
  }
}

async function seekThroughDash(browserType) {
  const { server, origin } = await createFixtureServer();
  const directory = await mkdtemp(join(tmpdir(), "lux-seek-evidence-"));
  let browser;
  try {
    browser = await browserType.launch({ headless: true });
    const page = await browser.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await page.goto(`${origin}/`);
    await page.evaluate(async ({ drawVideoElement }) => {
      const { createCanvasStampReader, createEvidenceRecorder } = await import("/evidence.mjs");
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const video = document.createElement("video");
      video.muted = true;
      video.playsInline = true;
      const player = LuxPlayer.create(await createModule(), { video });
      player.setSetting("buffer.forward_goal_ms", 2000);
      player.setSetting("abr.max_height", 96);
      const recorder = createEvidenceRecorder(video, { readStamp: createCanvasStampReader({ drawVideoElement }) });
      player.src = new URL("/seek-stamped/manifest.mpd", location.href).href;
      const button = document.createElement("button");
      button.textContent = "Play";
      button.addEventListener("click", () => {
        globalThis.fixture.play = player.play();
      });
      document.body.append(video, button);
      const seekEvents = [];
      const errors = [];
      player.addEventListener("error", () => errors.push(player.error?.message));
      video.addEventListener("error", () => errors.push(video.error?.message));
      for (const name of ["seeking", "seeked"]) {
        player.addEventListener(name, () => seekEvents.push(name));
      }
      const ended = new Promise((resolve) => player.addEventListener("ended", resolve, { once: true }));
      globalThis.fixture = { player, video, recorder, seekEvents, ended, errors };
    }, { drawVideoElement: browserType.name() === "webkit" });
    await page.getByRole("button", { name: "Play" }).click();
    const result = await page.evaluate(async () => {
      const { player, video, play, recorder, seekEvents, ended, errors } = globalThis.fixture;
      const frame = 1 / 25;
      const until = (predicate, label) => new Promise((resolve, reject) => {
        const deadline = performance.now() + 10000;
        const poll = () => {
          if (predicate()) resolve();
          else if (player.error || video.error || performance.now() > deadline) {
            reject(new Error(`${label}: ${JSON.stringify({
              playerTime: player.currentTime, elementTime: video.currentTime,
              playerError: player.error?.message, elementError: video.error?.message,
              seeking: player.seeking, readyState: video.readyState,
            })}`));
          } else setTimeout(poll, 10);
        };
        poll();
      });
      const lines = [];
      let readLines = 0;
      let lastTicket = 1;
      const presentations = new Map();
      const collect = () => {
        lines.push(...recorder.lines());
        while (readLines < lines.length) {
          const record = JSON.parse(lines[readLines++]);
          if (record.kind === "seek") lastTicket = record.ticket;
          if (record.kind === "video_presented" && !presentations.has(record.ticket)) {
            presentations.set(record.ticket, record);
          }
        }
      };
      const seek = async (...targets) => {
        collect();
        const previousTicket = lastTicket;
        const target = targets.at(-1);
        const before = player.currentTime;
        const buffered = Array.from({ length: video.buffered.length }, (_, index) =>
          [video.buffered.start(index), video.buffered.end(index)]);
        const seeking = [];
        const seeked = [];
        let stale;
        const observe = () => {
          if (seeking.length > 0 && seeked.length === 0) {
            const time = player.currentTime;
            if (Math.abs(time - target) > frame) stale ??= time;
          }
        };
        const onSeeking = () => {
          seeking.push(player.currentTime);
          observe();
        };
        const onSeeked = () => {
          observe();
          seeked.push({
            time: player.currentTime, elementTime: video.currentTime,
            paused: player.paused, elementPaused: video.paused,
          });
        };
        player.addEventListener("seeking", onSeeking);
        player.addEventListener("seeked", onSeeked);
        const observer = setInterval(observe, 4);
        try {
          for (const time of targets) player.currentTime = time;
          await until(() => {
            collect();
            return seeked.length > 0 && presentations.has(previousTicket + 1);
          }, `seeked and presented at ${target}`);
          return {
            before, buffered, target, seeking, seeked, stale,
            first: presentations.get(previousTicket + 1),
          };
        } finally {
          clearInterval(observer);
          player.removeEventListener("seeking", onSeeking);
          player.removeEventListener("seeked", onSeeked);
        }
      };
      let startup;
      try {
        await Promise.race([play, new Promise((_, reject) => {
          startup = setTimeout(() => reject(new Error("playback did not start")), 10000);
        })]);
        clearTimeout(startup);
        await until(() => video.currentTime > 0.25, "playback");
        const forward = await seek(8.361);
        await until(() => video.currentTime > forward.target + 0.12, "playback after forward seek");
        const backward = await seek(2.321);
        await until(() => video.currentTime > backward.target + 0.12, "playback after backward seek");
        player.pause();
        await until(() => video.paused, "pause");
        const paused = await seek(5.601);
        const burst = await seek(4.13, 7.49, 6.25, 2.97, 8.801);
        await player.play();
        const end = await seek(10.001);
        await until(() => player.ended && video.ended, "end after seeking");
        await ended;
        collect();
        const evidence = [...lines];
        const completedSeekEvents = [...seekEvents];
        await player.play();
        await until(() => !player.ended && video.currentTime > 0.12, "playback after end");
        return { duration: video.duration, frame, forward, backward, paused, burst, end,
          evidence, completedSeekEvents, errors, restartedAt: video.currentTime };
      } finally {
        clearTimeout(startup);
        recorder.stop();
        player.dispose();
      }
    });
    assert.deepEqual(failures, []);
    assert.deepEqual(result.errors, []);
    assert.equal(result.duration, 12);
    assert.ok(result.forward.target > result.forward.before);
    assert.ok(result.backward.target < result.backward.before);
    for (const seek of [result.forward, result.backward]) {
      const diagnostic = JSON.stringify(seek);
      assert.ok(seek.buffered.length > 0, diagnostic);
      assert.ok(seek.buffered.every(([start, end]) => seek.target < start || seek.target >= end), diagnostic);
    }
    for (const [name, seek] of Object.entries({
      forward: result.forward, backward: result.backward, paused: result.paused,
      burst: result.burst, end: result.end,
    })) {
      const diagnostic = `${name}: ${JSON.stringify(seek)}`;
      assert.equal(seek.stale, undefined, diagnostic);
      assert.equal(seek.seeking.length, 1, diagnostic);
      assert.equal(seek.seeked.length, 1, diagnostic);
      assert.ok(Math.abs(seek.seeking[0] - seek.target) <= result.frame, diagnostic);
      assert.ok(Math.abs(seek.seeked[0].time - seek.target) <= result.frame, diagnostic);
      assert.ok(Math.abs(seek.seeked[0].elementTime - seek.target) <= result.frame, diagnostic);
      const paused = name === "paused" || name === "burst";
      assert.equal(seek.seeked[0].paused, paused, diagnostic);
      assert.equal(seek.seeked[0].elementPaused, paused, diagnostic);
      assert.equal(seek.first.stream, 1, diagnostic);
      assert.equal(seek.first.frame, Math.floor(seek.target * 25), diagnostic);
    }
    assert.deepEqual(result.completedSeekEvents, Array.from({ length: 5 }, () => ["seeking", "seeked"]).flat());
    assert.ok(result.restartedAt < 0.5, `restart at ${result.restartedAt}`);
    const log = join(directory, "seek.jsonl");
    const expectation = join(directory, "seek.expect.json");
    await writeFile(log, `${result.evidence.join("\n")}\n`);
    await writeFile(expectation, JSON.stringify({
      schema: 1,
      require: ["C3"],
      video: {
        frame_rate: [25, 1],
        frames: 300,
        key_frame_interval: 50,
        streams: { 1: { first_pts_us: 0, rendition: 0 }, 2: { first_pts_us: 0, rendition: 1 } },
      },
    }));
    const checked = spawnSync("python3", [
      join(repositoryRoot, "tools/evidence/check.py"), "--log", log, "--expect", expectation,
    ], { encoding: "utf8" });
    assert.equal(checked.status, 0, `${checked.stdout}${checked.stderr}`);
    assert.match(checked.stdout, /C3 passed/);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    await rm(directory, { recursive: true, force: true });
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
}

test("a stamped clip played through the engine leaves a log that the checker passes", { skip }, async () => {
  const { server, origin } = await createFixtureServer();
  let browser;
  const directory = await mkdtemp(join(tmpdir(), "lux-evidence-"));
  try {
    browser = await chromium.launch({
      headless: true,
      args: ["--autoplay-policy=no-user-gesture-required"],
    });
    const page = await browser.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await page.goto(`${origin}/`);
    const lines = await page.evaluate(async () => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { createEvidenceRecorder } = await import("/evidence.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const video = document.createElement("video");
      video.muted = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const recorder = createEvidenceRecorder(video);
      const seen = new Set();
      for (const name of ["loadedmetadata", "seeked", "ended"]) {
        video.addEventListener(name, () => seen.add(name));
      }
      const until = (predicate, label, timeout = 20000) => new Promise((resolve, reject) => {
        const started = performance.now();
        const poll = () => {
          if (predicate()) resolve();
          else if (performance.now() - started > timeout) reject(new Error(`timed out waiting for ${label}`));
          else setTimeout(poll, 20);
        };
        poll();
      });
      player.src = new URL("/stamped.mp4", location.href).href;
      player.load();
      await until(() => seen.has("loadedmetadata"), "metadata");
      await player.play();
      await until(() => video.currentTime > 0.5, "playback");
      player.currentTime = 0.21;
      await until(() => seen.has("seeked"), "seek back");
      await until(() => video.currentTime > 0.4, "playback after the seek back");
      seen.delete("seeked");
      player.currentTime = 1.03;
      await until(() => seen.has("seeked"), "seek forward");
      await until(() => seen.has("ended"), "end");
      await new Promise((resolve) => setTimeout(resolve, 100));
      const lines = recorder.lines();
      recorder.stop();
      player.dispose();
      return lines;
    });
    assert.deepEqual(failures, []);
    const log = join(directory, "run.jsonl");
    const expectation = join(directory, "clip.expect.json");
    await writeFile(log, `${lines.join("\n")}\n`);
    await writeFile(expectation, JSON.stringify({
      schema: 1,
      require: ["C0", "C1", "C3", "C5"],
      ends: true,
      video: {
        frame_rate: [25, 1],
        frames: 50,
        key_frame_interval: 25,
        streams: { 3: { first_pts_us: 0, rendition: 0 } },
      },
    }));
    const checked = spawnSync("python3", [
      join(repositoryRoot, "tools/evidence/check.py"),
      "--log", log,
      "--expect", expectation,
    ], { encoding: "utf8" });
    assert.equal(checked.status, 0, `${checked.stdout}${checked.stderr}`);
    assert.match(checked.stdout, /C3 passed/);
    const records = lines.slice(1).map((line) => JSON.parse(line));
    assert.equal(JSON.parse(lines[0]).producer, "web");
    const seeks = records.filter((record) => record.kind === "seek");
    assert.deepEqual(seeks.map((record) => record.ticket), [2, 3]);
    const frames = records.filter((record) => record.kind === "video_presented" && record.stream === 3);
    assert.ok(frames.length > 30);
    assert.ok(frames.at(-1).frame >= 45);
    assert.ok(frames.every((record) => record.presented_frames > 0));
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    await rm(directory, { recursive: true, force: true });
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});

test("a playhead in front of a hole in the video makes the player wait, and a seek past it resumes", { skip }, async () => {
  const { server, origin } = await createFixtureServer();
  let browser;
  try {
    browser = await chromium.launch({
      headless: true,
      args: ["--autoplay-policy=no-user-gesture-required"],
    });
    const page = await browser.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await page.goto(`${origin}/`);
    const result = await page.evaluate(async () => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const video = document.createElement("video");
      video.muted = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const events = [];
      for (const name of ["waiting", "playing", "seeked", "ended", "error"]) {
        player.addEventListener(name, () => events.push({
          name,
          time: player.currentTime,
          readyState: player.readyState,
        }));
      }
      const until = (predicate, label, timeout = 20000) => new Promise((resolve, reject) => {
        const started = performance.now();
        const poll = () => {
          if (predicate()) resolve();
          else if (performance.now() - started > timeout) reject(new Error(`timed out waiting for ${label}`));
          else setTimeout(poll, 20);
        };
        poll();
      });
      player.src = new URL("/hole/master.m3u8", location.href).href;
      player.load();
      await player.play();
      await until(() => events.some((event) => event.name === "waiting" && event.time > 1), "waiting at the hole");
      const stalledAt = player.currentTime;
      const stalledState = player.readyState;
      await new Promise((resolve) => setTimeout(resolve, 1500));
      const heldAt = player.currentTime;
      const heldState = player.readyState;
      const heldPaused = player.paused;
      player.currentTime = 11;
      await until(() => events.some((event) => event.name === "ended"), "the end after the seek");
      const result = {
        stalledAt,
        stalledState,
        heldAt,
        heldState,
        heldPaused,
        events,
        error: player.error?.message ?? null,
      };
      player.dispose();
      return result;
    });
    assert.deepEqual(failures, []);
    assert.equal(result.error, null);
    assert.ok(result.stalledAt > 3.9 && result.stalledAt < 10, `stalled at ${result.stalledAt}`);
    assert.ok(result.stalledState < 3, `ready state ${result.stalledState}`);
    assert.equal(result.heldAt, result.stalledAt);
    assert.ok(result.heldState < 3);
    assert.equal(result.heldPaused, false);
    const waiting = result.events.filter((event) => event.name === "waiting" && event.time > 1);
    assert.equal(waiting.length, 1);
    const resumed = result.events.filter((event) => event.name === "playing" && event.time >= 11);
    assert.ok(resumed.length >= 1);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});

test("subtitle files added by URL fill their tracks and unreadable ones disappear", { skip }, async () => {
  const { server, origin } = await createFixtureServer();
  let browser;
  try {
    browser = await chromium.launch({
      headless: true,
      args: ["--autoplay-policy=no-user-gesture-required"],
    });
    const page = await browser.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await page.goto(`${origin}/`);
    const result = await page.evaluate(async () => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const video = document.createElement("video");
      video.muted = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const until = (predicate, label, timeout = 20000) => new Promise((resolve, reject) => {
        const started = performance.now();
        const poll = () => {
          if (predicate()) resolve();
          else if (performance.now() - started > timeout) reject(new Error(`timed out waiting for ${label}`));
          else setTimeout(poll, 20);
        };
        poll();
      });
      player.src = new URL("/clip.webm", location.href).href;
      player.load();
      const vtt = player.addTextTrackFromUrl(new URL("/captions.vtt", location.href).href, 0, "English", "en");
      const srt = player.addTextTrackFromUrl(new URL("/captions.srt", location.href).href, 1, "Deutsch", "de");
      const broken = player.addTextTrackFromUrl(new URL("/broken.vtt", location.href).href, 0, "Broken", "");
      const missing = player.addTextTrackFromUrl(new URL("/missing.srt", location.href).href, 0, "Missing", "");
      const immediate = player.getTextTracks().map((track) => [track.kind, track.label, track.language]);
      for (const track of [vtt, srt, broken, missing]) {
        track.mode = 2;
      }
      await player.play();
      await until(() => player.getTextTracks().length === 2, "the unreadable tracks to go");
      await until(() => video.currentTime > 0.3, "playback");
      await until(() => vtt.activeCues.length === 1 && srt.activeCues.length === 1, "the cues");
      const state = {
        immediate,
        remaining: player.getTextTracks().map((track) => [track.kind, track.label, track.language]),
        vtt: vtt.activeCues.map((cue) => cue.text),
        srt: srt.activeCues.map((cue) => cue.text),
        invalid: (() => {
          try {
            player.addTextTrackFromUrl("", 0, "", "");
            return null;
          } catch (error) {
            return error.status ?? error.message;
          }
        })(),
      };
      player.dispose();
      return state;
    });
    assert.deepEqual(failures, []);
    assert.deepEqual(result.immediate, [[0, "English", "en"], [1, "Deutsch", "de"], [0, "Broken", ""], [0, "Missing", ""]]);
    assert.deepEqual(result.remaining, [[0, "English", "en"], [1, "Deutsch", "de"]]);
    assert.deepEqual(result.vtt, ["Hello from a sideloaded file"]);
    assert.deepEqual(result.srt, ["Guten Tag"]);
    assert.equal(result.invalid, 1);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});

async function rejectFixture(path) {
  const { server, origin } = await createFixtureServer();
  let browser;
  try {
    browser = await chromium.launch({ headless: true });
    const page = await browser.newPage();
    await page.goto(`${origin}/`);
    const result = await page.evaluate(async ({ clip }) => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const video = document.createElement("video");
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const errors = [];
      player.addEventListener("error", (event) => errors.push(event.detail.error?.message ?? ""));
      player.src = new URL(clip, location.href).href;
      player.load();
      const deadline = performance.now() + 15000;
      while (errors.length === 0 && performance.now() < deadline) {
        await new Promise((resolve) => setTimeout(resolve, 20));
      }
      const state = { errors, readyState: player.readyState, element: video.readyState };
      player.dispose();
      return state;
    }, { clip: path });
    assert.ok(result.errors.length > 0);
    assert.equal(result.element, 0);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
}

async function playFixture(path, fixture) {
  const { server, requests, origin } = await createFixtureServer();
  let browser;
  try {
    browser = await chromium.launch({
      headless: true,
      args: ["--autoplay-policy=no-user-gesture-required"],
    });
    const page = await browser.newPage();
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    if (process.env.LUX_BROWSER_LOG === "1") {
      page.on("console", (message) => console.error(`[page] ${message.text()}`));
    }
    await page.goto(`${origin}/`);
    const result = await page.evaluate(async ({ clip }) => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const video = document.createElement("video");
      video.muted = true;
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      const copies = {
        heapCopies: 0,
        bridgeAppends: 0,
        unexpectedBridgePayloads: 0,
        unexpectedBrowserPayloads: 0,
        mediaAppends: 0,
        mediaBytesCopied: 0,
        samples: 0,
      };
      const pendingCopies = [];
      const bridgePayloads = new WeakSet();
      const slice = Uint8Array.prototype.slice;
      Uint8Array.prototype.slice = function (...args) {
        const bytes = slice.apply(this, args);
        if (this === module.HEAPU8) {
          copies.heapCopies++;
          pendingCopies.push(bytes);
        }
        return bytes;
      };
      const outputs = module.LuxMediaOutputs;
      const append = outputs.append;
      outputs.append = function (core, operation, track, bytes) {
        copies.bridgeAppends++;
        if (pendingCopies.length !== 1 || pendingCopies[0] !== bytes) {
          copies.unexpectedBridgePayloads++;
        }
        pendingCopies.length = 0;
        bridgePayloads.add(bytes);
        return append.call(this, core, operation, track, bytes);
      };
      const samplesInFragment = (bytes) => {
        const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        const countSamples = (start, end) => {
          let count = 0;
          for (let offset = start; offset < end;) {
            const size = view.getUint32(offset);
            if (size < 8 || size > end - offset) {
              throw new Error("Invalid box in muxed fMP4 payload");
            }
            const type = String.fromCharCode(...bytes.subarray(offset + 4, offset + 8));
            if (type === "moof" || type === "traf") {
              count += countSamples(offset + 8, offset + size);
            } else if (type === "trun" && size >= 16) {
              count += view.getUint32(offset + 12);
            }
            offset += size;
          }
          return count;
        };
        return countSamples(0, view.byteLength);
      };
      const appendBuffer = SourceBuffer.prototype.appendBuffer;
      SourceBuffer.prototype.appendBuffer = function (bytes) {
        if (!bridgePayloads.has(bytes)) {
          copies.unexpectedBrowserPayloads++;
        }
        const samples = samplesInFragment(bytes);
        if (samples > 0) {
          copies.mediaAppends++;
          copies.mediaBytesCopied += bytes.byteLength;
          copies.samples += samples;
        }
        return appendBuffer.call(this, bytes);
      };
      const events = [];
      for (const name of ["loadedmetadata", "playing", "ended", "error", "seeked"]) {
        player.addEventListener(name, () => events.push(name));
      }
      const until = (predicate, label, timeout = 20000) => new Promise((resolve, reject) => {
        const started = performance.now();
        const poll = () => {
          if (predicate()) resolve();
          else if (performance.now() - started > timeout) {
            reject(new Error(`timed out waiting for ${label}: ${JSON.stringify({
              events, time: video.currentTime, ready: video.readyState,
              paused: video.paused, error: video.error?.message,
              playerError: player.error?.message, src: video.src.slice(0, 20),
              buffered: [...Array(video.buffered.length).keys()].map((i) => [video.buffered.start(i), video.buffered.end(i)]),
            })}`));
          } else setTimeout(poll, 20);
        };
        poll();
      });
      player.src = new URL(clip, location.href).href;
      player.load();
      await until(() => events.includes("loadedmetadata"), "metadata");
      const metadataDuration = player.duration;
      await player.play();
      await until(() => video.currentTime > 0.5, "playback");
      const playing = {
        width: video.videoWidth,
        height: video.videoHeight,
        paused: video.paused,
        frames: video.getVideoPlaybackQuality().totalVideoFrames,
        time: video.currentTime,
        playerTime: player.currentTime,
      };
      player.currentTime = 0.2;
      await until(() => events.includes("seeked"), "seek");
      await until(() => video.currentTime > 0.4, "playback after seek");
      await until(() => events.includes("ended"), "end");
      const state = {
        copies,
        events,
        ended: video.ended,
        elementDuration: video.duration,
        metadataDuration,
        playing,
        errored: video.error !== null,
      };
      player.dispose();
      state.srcAfterDispose = video.getAttribute("src");
      return state;
    }, { clip: path });
    assert.deepEqual(failures, []);
    assert.equal(result.errored, false);
    assert.equal(result.playing.width, fixture.width);
    assert.equal(result.playing.height, fixture.height);
    assert.equal(result.playing.paused, false);
    assert.ok(result.playing.frames > 0);
    assert.ok(result.playing.playerTime > 0);
    assert.ok(Math.abs(result.metadataDuration - fixture.duration) < 0.1);
    assert.ok(Math.abs(result.elementDuration - fixture.duration) < 0.2);
    assert.equal(result.ended, true);
    assert.ok(result.events.includes("playing"));
    assert.ok(result.events.includes("seeked"));
    assert.equal(result.srcAfterDispose, null);
    assert.ok(requests.some((entry) => entry.url === path));
    const { copies } = result;
    assert.equal(copies.unexpectedBridgePayloads, 0, "each bridge append must receive exactly one WASM heap copy");
    assert.equal(copies.unexpectedBrowserPayloads, 0, "the append queue must forward the copied payload unchanged");
    assert.equal(copies.heapCopies, copies.bridgeAppends);
    assert.ok(copies.mediaAppends > 0);
    assert.ok(copies.samples >= copies.mediaAppends);
    return {
      ...copies,
      fragmentCopiesPerSample: copies.mediaAppends / copies.samples,
      copiedBytesPerSample: copies.mediaBytesCopied / copies.samples,
    };
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
}

test("the engine is told the element's size and the height of the decoded video", { skip }, async () => {
  const { server, origin } = await createFixtureServer();
  let browser;
  try {
    browser = await chromium.launch({ headless: true, args: ["--autoplay-policy=no-user-gesture-required"] });
    const page = await browser.newPage({ viewport: { width: 1000, height: 700 }, deviceScaleFactor: 1 });
    const failures = [];
    page.on("pageerror", (error) => failures.push(error.message));
    await page.goto(`${origin}/`);
    await page.evaluate(async () => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const reports = [];
      const exported = module._lux_web_mse_element;
      module._lux_web_mse_element = (...args) => {
        reports.push({ displayWidth: args[11], displayHeight: args[12], videoHeight: args[13] });
        return exported(...args);
      };
      const video = document.createElement("video");
      video.muted = true;
      video.style.cssText = "display:block;width:200px;height:100px";
      document.body.append(video);
      const player = LuxPlayer.create(module, { video });
      window.probe = { player, video, reports };
      player.src = new URL("/clip.webm", location.href).href;
      player.load();
    });
    const lastReport = () => page.evaluate(() => window.probe.reports[window.probe.reports.length - 1] ?? null);
    await page.waitForFunction(() => {
      const last = window.probe.reports[window.probe.reports.length - 1];
      return last !== undefined && last.displayWidth === 200 && last.displayHeight === 100 && last.videoHeight === 90;
    }, undefined, { timeout: 20000 });
    await page.evaluate(() => {
      window.probe.video.style.width = "300px";
      window.probe.video.style.height = "150px";
    });
    await page.waitForFunction(() => {
      const last = window.probe.reports[window.probe.reports.length - 1];
      return last.displayWidth === 300 && last.displayHeight === 150;
    }, undefined, { timeout: 20000 });
    assert.equal((await lastReport()).videoHeight, 90);
    await page.evaluate(() => {
      window.probe.video.style.display = "none";
    });
    await page.waitForFunction(() => {
      const last = window.probe.reports[window.probe.reports.length - 1];
      return last.displayWidth === 0 && last.displayHeight === 0;
    }, undefined, { timeout: 20000 });
    assert.deepEqual(failures, []);
    await page.evaluate(() => window.probe.player.dispose());
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});
