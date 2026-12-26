import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwrightModule = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
export const { chromium, firefox, webkit } = playwrightModule;

export const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(
  repositoryRoot,
  process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web",
);

function quoteReferencedLines(report, lines) {
  const wanted = new Set();
  for (const [, list] of report.matchAll(/\[lines ([\d, ]+)\]/g)) {
    for (const text of list.split(",")) {
      const number = Number.parseInt(text, 10);
      for (let near = number - 3; near <= number + 3; near += 1) {
        if (near >= 1 && near <= lines.length) {
          wanted.add(near);
        }
      }
    }
  }
  const quoted = [...wanted].sort((a, b) => a - b).map((number) => `${number}: ${lines[number - 1]}`);
  return quoted.length === 0 ? "" : `\nlog lines around those cited:\n${quoted.join("\n")}`;
}

export function isGStreamerWebKit(browserType) {
  return browserType.name() === "webkit" && process.platform === "linux";
}

export async function checkDashSeekEvidence(lines, browserType) {
  const directory = await mkdtemp(join(tmpdir(), "lux-seek-evidence-"));
  try {
    const log = join(directory, "seek.jsonl");
    const expectation = join(directory, "seek.expect.json");
    await writeFile(log, `${lines.join("\n")}\n`);
    await writeFile(expectation, JSON.stringify({
      schema: 1,
      require: ["C3"],
      allow: { old_frames_after_seeked: isGStreamerWebKit(browserType) ? 1 : 0 },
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
    assert.ifError(checked.error);
    assert.equal(checked.status, 0, `${checked.stdout}${checked.stderr}${quoteReferencedLines(checked.stdout, lines)}`);
    assert.match(checked.stdout, /C3 passed/);
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
}

export const fixtures = {
  "/clip.webm": {
    label: "VP9 and Opus in WebM",
    file: "test/umbra/demux/fixtures/webm_vp9_opus.webm",
    type: "video/webm",
    duration: 2.008,
    width: 160,
    height: 90,
  },
  "/unsupported.webm": {
    file: "test/umbra/demux/fixtures/webm_vp8_vorbis.webm",
    type: "video/webm",
    duration: 0,
    width: 0,
    height: 0,
    label: "VP8 and Vorbis in WebM",
    unplayable: true,
  },
  "/clip.mp4": {
    label: "AV1 in progressive MP4",
    file: "test/fixtures/decode/av1_main.mp4",
    type: "video/mp4",
    duration: 2,
    width: 160,
    height: 96,
  },
  "/stamped.mp4": {
    label: "stamped AV1 in progressive MP4",
    file: "test/fixtures/web/stamped/stamped_av1.mp4",
    type: "video/mp4",
    duration: 2,
    width: 192,
    height: 128,
  },
  "/opaque.mp4": {
    label: "AV1 in progressive MP4 from a server that hides its range headers",
    file: "test/fixtures/decode/av1_main.mp4",
    type: "video/mp4",
    duration: 2,
    width: 160,
    height: 96,
    opaque: true,
  },
};

const sources = [
  "audio_output",
  "canvas_presenter",
  "evidence",
  "frame_stamp",
  "lux",
  "media_output",
  "media_source_driver",
  "output_commit",
  "source_buffer_queue",
  "webcodecs_decoder",
];

async function readText(path) {
  return readFile(resolve(repositoryRoot, path));
}

function trailingFreeBox(size) {
  const box = Buffer.alloc(size);
  box.writeUInt32BE(size, 0);
  box.write("free", 4, "latin1");
  return box;
}

async function respondSlowly(response, headers, body) {
  response.writeHead(200, { ...headers, "content-length": body.length });
  for (let offset = 0; offset < body.length && !response.destroyed; offset += 16384) {
    response.write(body.subarray(offset, offset + 16384));
    await new Promise((resolveDelay) => setTimeout(resolveDelay, 3));
  }
  response.end();
}

export async function createFixtureServer({ addFiles } = {}) {
  const files = new Map();
  for (const name of sources) {
    files.set(`/${name}.mjs`, { body: await readText(`web/${name}.mjs`), type: "text/javascript" });
  }
  files.set("/generated/settings.mjs", {
    body: await readText("web/generated/settings.mjs"),
    type: "text/javascript",
  });
  files.set("/lux_web_bindings.mjs", {
    body: await readFile(resolve(bindingsDirectory, "lux_web_bindings.mjs")),
    type: "text/javascript",
  });
  files.set("/lux_web_bindings.wasm", {
    body: await readFile(resolve(bindingsDirectory, "lux_web_bindings.wasm")),
    type: "application/wasm",
  });
  for (const [path, fixture] of Object.entries(fixtures)) {
    const body = await readText(fixture.file);
    files.set(path, {
      body: fixture.opaque === true ? Buffer.concat([body, trailingFreeBox(262144)]) : body,
      type: fixture.type,
      ranges: true,
      opaque: fixture.opaque === true,
    });
  }
  const holeDirectory = "test/fixtures/web/hls_hole";
  for (const name of await readdir(resolve(repositoryRoot, holeDirectory))) {
    if (name.endsWith(".sh")) {
      continue;
    }
    files.set(`/hole/${name}`, {
      body: await readText(`${holeDirectory}/${name}`),
      type: name.endsWith(".m3u8") ? "application/vnd.apple.mpegurl" : "video/mp4",
    });
  }
  const seekDirectory = "test/fixtures/web/dash_seek";
  for (const name of await readdir(resolve(repositoryRoot, seekDirectory))) {
    if (name.endsWith(".sh")) {
      continue;
    }
    files.set(`/seek-stamped/${name}`, {
      body: await readText(`${seekDirectory}/${name}`),
      type: name.endsWith(".mpd") ? "application/dash+xml" : "video/mp4",
    });
  }
  files.set("/captions.vtt", {
    body: Buffer.from("WEBVTT\n\n00:00:00.000 --> 00:00:30.000\nHello from a sideloaded file\n"),
    type: "text/vtt",
  });
  files.set("/captions.srt", {
    body: Buffer.from("1\n00:00:00,000 --> 00:00:30,000\nGuten Tag\n"),
    type: "application/x-subrip",
  });
  files.set("/broken.vtt", { body: Buffer.from("this is not a subtitle file"), type: "text/vtt" });
  files.set("/", { body: Buffer.from("<!doctype html><title>mse</title>"), type: "text/html" });
  await addFiles?.(files);
  const requests = [];
  const server = createServer((request, response) => {
    const entry = files.get(request.url?.split("?")[0] ?? "");
    if (!entry) {
      response.writeHead(404).end();
      return;
    }
    const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
    requests.push({ url: request.url, range: request.headers.range ?? null });
    const headers = {
      "content-type": entry.type,
      "access-control-allow-origin": "*",
    };
    if (!entry.opaque) {
      headers["access-control-expose-headers"] = "content-range, accept-ranges, content-length";
    }
    if (entry.ranges && range) {
      const first = Number(range[1]);
      const last = Math.min(range[2] === "" ? entry.body.length - 1 : Number(range[2]), entry.body.length - 1);
      if (first >= entry.body.length) {
        response.writeHead(416, { ...headers, "content-range": `bytes */${entry.body.length}` }).end();
        return;
      }
      response.writeHead(206, {
        ...headers,
        "accept-ranges": "bytes",
        "content-range": `bytes ${first}-${last}/${entry.body.length}`,
      }).end(entry.body.subarray(first, last + 1));
      return;
    }
    if (entry.ranges) {
      headers["accept-ranges"] = "bytes";
    }
    if (entry.opaque) {
      respondSlowly(response, headers, entry.body);
      return;
    }
    response.writeHead(200, headers).end(entry.body);
  });
  await new Promise((resolveListen) => server.listen(0, "127.0.0.1", resolveListen));
  return { server, requests, origin: `http://127.0.0.1:${server.address().port}` };
}

export const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1";

export const browserTypes = [chromium, webkit];

export function skipWebBrowser(browserType) {
  return skip || (browserType.name() === "webkit" && process.env.LUX_TEST_WASM_WEBKIT !== "1");
}
