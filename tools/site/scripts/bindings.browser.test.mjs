import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { test } from "node:test";

const playwrightModule = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const { chromium } = playwrightModule;

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));

test("browser bindings and payload forwarding", async () => {
  const source = await readFile(resolve(repositoryRoot, "web/lux.mjs"));
  const settings = await readFile(resolve(repositoryRoot, "web/generated/settings.mjs"));
  const modules = new Map();
  for (const name of ["audio_output", "canvas_presenter", "media_output", "media_source_driver", "source_buffer_queue", "webcodecs_decoder"]) {
    modules.set(`/${name}.mjs`, await readFile(resolve(repositoryRoot, `web/${name}.mjs`)));
  }
  const testWasm = process.env.LUX_TEST_WASM_BINDINGS === "1";
  const bindings = testWasm
    ? await readFile(resolve(repositoryRoot, "build/wasm-release/web/lux_web_bindings.mjs"))
    : null;
  const wasm = testWasm
    ? await readFile(resolve(repositoryRoot, "build/wasm-release/web/lux_web_bindings.wasm"))
    : null;
  const server = createServer((request, response) => {
    switch (request.url) {
      case "/lux.mjs":
        response.writeHead(200, { "content-type": "text/javascript" }).end(source);
        break;
      case "/generated/settings.mjs":
        response.writeHead(200, { "content-type": "text/javascript" }).end(settings);
        break;
      case "/lux_web_bindings.mjs":
        if (bindings !== null) {
          response.writeHead(200, { "content-type": "text/javascript" }).end(bindings);
        } else {
          response.writeHead(404).end();
        }
        break;
      case "/lux_web_bindings.wasm":
        if (wasm !== null) {
          response.writeHead(200, { "content-type": "application/wasm" }).end(wasm);
        } else {
          response.writeHead(404).end();
        }
        break;
      default:
        if (modules.has(request.url)) {
          response.writeHead(200, { "content-type": "text/javascript" }).end(modules.get(request.url));
        } else {
          response.writeHead(404).end();
        }
    }
  });
  await new Promise((resolveListen) => server.listen(0, "127.0.0.1", resolveListen));
  let browser;
  try {
    browser = await chromium.launch({ headless: true });
    const page = await browser.newPage();
    const address = server.address();
    await page.goto(`http://127.0.0.1:${address.port}/`);
    const result = await page.evaluate(async (testWasm) => {
      const { LuxMediaError, LuxPlayer, MediaPayloadTransfer } = await import("/lux.mjs");
      let playerState = null;
      if (testWasm) {
        const { default: createModule } = await import("/lux_web_bindings.mjs");
        const module = await createModule();
        const player = LuxPlayer.create(module);
        playerState = { currentTime: player.currentTime, paused: player.paused };
        player.dispose();
      }
      const transfer = new MediaPayloadTransfer();
      const payload = new Uint8Array([1, 2, 3, 4]);
      let appended;
      transfer.appendBuffer({ appendBuffer(value) { appended = value; } }, payload);
      const chunk = transfer.createEncodedVideoChunk(
        class EncodedChunk { constructor(options) { this.options = options; } },
        { type: "key", timestamp: 0 },
        payload
      );
      return {
        sameView: appended === payload && chunk.options.data === payload,
        stats: transfer.stats,
        mediaErrorCodes: [1, 2, 3, 4].map((code) => new LuxMediaError(code, "error").code),
        playerState,
        livePlayers: LuxPlayer.instances.size
      };
    }, testWasm);
    assert.equal(result.sameView, true);
    assert.deepEqual(result.stats, { samples: 2, copies: 0, bytesCopied: 0 });
    assert.deepEqual(result.mediaErrorCodes, [1, 2, 3, 4]);
    assert.deepEqual(result.playerState, testWasm ? { currentTime: 0, paused: true } : null);
    assert.equal(result.livePlayers, 0);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});
