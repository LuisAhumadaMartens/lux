import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { glob, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { extname, join, resolve } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const root = fileURLToPath(new URL("../../..", import.meta.url));
const archive = process.env.LUX_WEB_SDK_TARBALL;
const sample = (variant) => `
import { LuxPlayer } from "@lux.cat/player";
import createModule from "@lux.cat/player/engine/${variant}";

const video = document.querySelector("video");
const player = LuxPlayer.create(await createModule(), { video });
const events = [];
for (const name of ["playing", "ended"]) {
  player.addEventListener(name, () => events.push(name));
}
player.src = new URL("/clip.mp4", location.href).href;
player.load();
const button = document.querySelector("button");
button.addEventListener("click", () => {
  player.play().catch((error) => { globalThis.playError = error.message; });
});
globalThis.sample = { player, video, events };
button.disabled = false;
`;
const types = {
  ".css": "text/css",
  ".mjs": "text/javascript",
  ".mp4": "video/mp4",
  ".svg": "image/svg+xml",
  ".wasm": "application/wasm",
};

function serve(files) {
  return createServer((request, response) => {
    const file = files.get(request.url);
    if (!file) {
      response.writeHead(404).end();
      return;
    }
    const headers = {
      "content-type": file.type,
      "cross-origin-opener-policy": "same-origin",
      "cross-origin-embedder-policy": "require-corp",
    };
    const range = file.type === "video/mp4" && /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
    if (range) {
      const first = Number(range[1]);
      const last = Math.min(range[2] === "" ? file.body.length - 1 : Number(range[2]), file.body.length - 1);
      if (first > last) {
        response.writeHead(416, { ...headers, "content-range": `bytes */${file.body.length}` }).end();
        return;
      }
      response.writeHead(206, {
        ...headers,
        "accept-ranges": "bytes",
        "content-range": `bytes ${first}-${last}/${file.body.length}`,
      }).end(file.body.subarray(first, last + 1));
      return;
    }
    response.writeHead(200, { ...headers, "content-length": file.body.length }).end(file.body);
  });
}

function checkTypes(directory) {
  const compiler = join(root, "tools/web/types/node_modules/typescript/bin/tsc");
  execFileSync(process.execPath, [
    compiler, "--ignoreConfig", "--noEmit", "--strict", "--target", "es2023",
    "--module", "nodenext", "--lib", "es2023,dom", "consumer.mts",
  ], { cwd: directory, stdio: "pipe" });
}

test("an installed SDK tarball plays conformance media from both Wasm variants", {
  skip: !archive && "set LUX_WEB_SDK_TARBALL to the packed SDK",
  timeout: 90000,
}, async (t) => {
  const directory = await mkdtemp(join(tmpdir(), "lux-web-sdk-consumer-"));
  t.after(() => rm(directory, { recursive: true, force: true }));
  await writeFile(join(directory, "package.json"), '{"name":"lux-sdk-consumer","private":true}\n');
  execFileSync("npm", ["install", "--offline", "--ignore-scripts", "--no-audit", "--no-fund", resolve(archive)], {
    cwd: directory,
  });
  const packagePath = "node_modules/@lux.cat/player";
  const installed = join(directory, packagePath);
  const manifest = JSON.parse(await readFile(join(installed, "package.json"), "utf8"));
  assert.equal(manifest.private, true);
  for (const legal of ["LICENSE", "THIRD_PARTY.md"]) {
    assert.deepEqual(await readFile(join(installed, legal)), await readFile(join(root, legal)));
  }

  await t.test("the installed root and optional entry points resolve with strict types", async () => {
    await writeFile(join(directory, "consumer.mts"), `
import type { LuxPlayer } from "@lux.cat/player";
import { defineLuxPlayer } from "@lux.cat/player/ui";
import { SettingsModel } from "@lux.cat/player/settings-panel";
declare const player: LuxPlayer;
player.addEventListener("playing", () => {});
const cmcdEnabled: boolean = player.getSetting("network.cmcd.enabled");
export { cmcdEnabled, defineLuxPlayer, SettingsModel };
`);
    checkTypes(directory);
  });

  const imports = Object.fromEntries(Object.entries(manifest.exports).map(([key, entry]) => {
    const specifier = key === "." ? manifest.name : manifest.name + key.slice(1);
    return [specifier, `/${packagePath}/${(entry.import ?? entry).slice(2)}`];
  }));
  const files = new Map();
  const variants = ["single", "threaded"];
  await t.test("the installed engines reference their own source maps", async () => {
    const source = "umbra/c_api/c_api.cc";
    const sourceContent = await readFile(join(root, source), "utf8");
    const filename = "lux_web_bindings.wasm.map";
    const mappings = [];
    for (const variant of variants) {
      const engine = join(installed, "engine", variant);
      const module = await WebAssembly.compile(await readFile(join(engine, "lux_web_bindings.wasm")));
      const urls = WebAssembly.Module.customSections(module, "sourceMappingURL");
      assert.deepEqual(urls.map((url) => Buffer.from(url)), [
        Buffer.concat([Buffer.of(filename.length), Buffer.from(filename)]),
      ]);

      const map = JSON.parse(await readFile(join(engine, filename), "utf8"));
      assert.equal(map.version, 3);
      assert.ok(map.mappings.length > 0);
      assert.equal(map.sourcesContent.length, map.sources.length);
      const index = map.sources.indexOf(`lux://source/${source}`);
      assert.notEqual(index, -1);
      assert.equal(map.sourcesContent[index], sourceContent);
      for (const [sourceIndex, url] of map.sources.entries()) {
        assert.match(url, /^lux:\/\/(source|external)\//);
        if (url.startsWith("lux://external/")) {
          assert.equal(map.sourcesContent[sourceIndex], null);
        }
      }
      mappings.push(map.mappings);
    }
    assert.notEqual(mappings[0], mappings[1]);
  });
  for await (const file of glob("**/*", { cwd: installed })) {
    const type = types[extname(file)];
    if (type) {
      files.set(`/${packagePath}/${file}`, { type, body: await readFile(join(installed, file)) });
    }
  }
  files.set("/", {
    type: "text/html",
    body: Buffer.from(`<!doctype html><script type="importmap">${JSON.stringify({ imports })}</script>
<video muted playsinline></video><button disabled>Play</button>`),
  });
  files.set("/clip.mp4", {
    type: "video/mp4",
    body: await readFile(join(root, "test/umbra/demux/fixtures/progressive_faststart.mp4")),
  });
  for (const variant of variants) {
    files.set(`/sample-${variant}.mjs`, { type: "text/javascript", body: Buffer.from(sample(variant)) });
  }

  const server = serve(files);
  await new Promise((accept, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", accept);
  });
  t.after(() => {
    server.closeAllConnections();
    return new Promise((accept, reject) => server.close((error) => error ? reject(error) : accept()));
  });
  const playwright = process.env.LUX_PLAYWRIGHT_PATH
    ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
    : await import("playwright");
  const browser = await playwright.chromium.launch();
  t.after(() => browser.close());

  for (const variant of variants) {
    await t.test(variant, async () => {
      const page = await browser.newPage();
      try {
        const requests = [];
        const errors = [];
        page.on("pageerror", (error) => errors.push(error.message));
        page.on("response", (response) => {
          if (response.ok()) requests.push(new URL(response.url()).pathname);
        });
        await page.goto(`http://127.0.0.1:${server.address().port}/`);
        await page.evaluate((url) => import(url), `/sample-${variant}.mjs`);
        await page.getByRole("button", { name: "Play" }).click({ timeout: 15000 });
        await page.waitForFunction(() => {
          const { player, video, events } = globalThis.sample;
          return globalThis.playError || player.error || video.error || (player.ended && events.includes("ended"));
        }, undefined, { timeout: 15000 });
        const result = await page.evaluate(() => {
          const { player, video, events } = globalThis.sample;
          const frames = video.getVideoPlaybackQuality();
          const result = {
            presented: frames.totalVideoFrames - frames.droppedVideoFrames,
            mediaSource: video.currentSrc.startsWith("blob:"),
            error: globalThis.playError ?? player.error?.message ?? video.error?.message ?? null,
            events,
          };
          player.dispose();
          return result;
        });
        assert.deepEqual(errors, []);
        assert.equal(result.error, null);
        assert.equal(result.mediaSource, true);
        assert.deepEqual(result.events, ["playing", "ended"]);
        assert.ok(result.presented > 1, JSON.stringify(result));
        assert.ok(requests.includes(`/${packagePath}/engine/${variant}/lux_web_bindings.wasm`));
        assert.ok(requests.every((path) => !path.endsWith(".wasm.map")));
        assert.ok(!requests.includes(imports["@lux.cat/player/ui"]));
        assert.ok(!requests.includes(imports["@lux.cat/player/settings-panel"]));

        const optional = await page.evaluate(async () => {
          const { iconUrl } = await import("@lux.cat/player/ui");
          const { SettingsModel } = await import("@lux.cat/player/settings-panel");
          return { icon: (await fetch(iconUrl("play"))).ok, settings: typeof SettingsModel };
        });
        assert.deepEqual(optional, { icon: true, settings: "function" });
      } finally {
        await page.close();
      }
    });
  }
});
