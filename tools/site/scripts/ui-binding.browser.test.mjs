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
const bindingsDirectory = resolve(
  repositoryRoot,
  process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web",
);
const testWasm = process.env.LUX_TEST_WASM_BINDINGS === "1";

const sources = [
  "audio_output.mjs",
  "canvas_presenter.mjs",
  "lux.mjs",
  "lux_ui.mjs",
  "media_output.mjs",
  "media_source_driver.mjs",
  "source_buffer_queue.mjs",
  "webcodecs_decoder.mjs",
  "generated/settings.mjs",
];

async function createServerFor() {
  const files = new Map();
  for (const name of sources) {
    files.set(`/${name}`, { type: "text/javascript", body: await readFile(resolve(repositoryRoot, "web", name)) });
  }
  files.set("/lux_web_bindings.mjs", {
    type: "text/javascript",
    body: await readFile(resolve(bindingsDirectory, "lux_web_bindings.mjs")),
  });
  files.set("/lux_web_bindings.wasm", {
    type: "application/wasm",
    body: await readFile(resolve(bindingsDirectory, "lux_web_bindings.wasm")),
  });
  files.set("/", {
    type: "text/html",
    body: Buffer.from("<!doctype html><html><body><button id=\"fullscreen\">Fullscreen</button></body></html>"),
  });
  const server = createServer((request, response) => {
    const file = files.get(request.url);
    if (file === undefined) {
      response.writeHead(404).end();
      return;
    }
    response.writeHead(200, { "content-type": file.type }).end(file.body);
  });
  await new Promise((resolveListen) => server.listen(0, "127.0.0.1", resolveListen));
  return server;
}

test("a fullscreen request made from the effect handler succeeds inside a click and a key press", {
  skip: !testWasm && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1",
}, async () => {
  const server = await createServerFor();
  let browser;
  try {
    browser = await chromium.launch({ headless: true });
    const page = await browser.newPage();
    const errors = [];
    page.on("pageerror", (error) => errors.push(error.message));
    await page.goto(`http://127.0.0.1:${server.address().port}/`);
    await page.evaluate(async () => {
      const { LuxPlayer } = await import("/lux.mjs");
      const { LuxUi, LuxUiEffect } = await import("/lux_ui.mjs");
      const { default: createModule } = await import("/lux_web_bindings.mjs");
      const module = await createModule();
      const player = LuxPlayer.create(module);
      const ui = LuxUi.create(player, { layout: "desktop" });
      const results = [];
      const delivered = [];
      let inInputHandler = false;
      ui.addEventListener("effect", (event) => {
        if (event.detail.kind !== LuxUiEffect.REQUEST_PRESENTATION) {
          return;
        }
        delivered.push(inInputHandler);
        const entering = event.detail.presentation === 1;
        const request = entering
          ? document.documentElement.requestFullscreen()
          : document.exitFullscreen();
        request.then(
          () => results.push("granted"),
          (error) => results.push(`refused: ${error.name}`),
        );
      });
      document.addEventListener("fullscreenchange", () => {
        ui.notifyPresentation(document.fullscreenElement === null ? "INLINE" : "FULLSCREEN");
      });
      document.getElementById("fullscreen").addEventListener("click", () => {
        inInputHandler = true;
        ui.dispatch("TOGGLE_FULLSCREEN");
        inInputHandler = false;
      });
      document.addEventListener("keydown", (event) => {
        inInputHandler = true;
        const handled = ui.dispatchKey(event);
        inInputHandler = false;
        if (handled) {
          event.preventDefault();
        }
      });
      const presentations = [];
      ui.addEventListener("frame", (event) => {
        if ((event.detail.changed & (1 << 5)) !== 0) {
          presentations.push(ui.section("modes").presentation);
        }
      });
      ui.takeFrame();
      window.luxTest = {
        results,
        delivered,
        presentations,
        dispose() {
          ui.dispose();
          player.dispose();
          return LuxPlayer.instances.size;
        },
      };
    });
    assert.equal(await page.evaluate(() => document.fullscreenEnabled), true);
    assert.equal(await page.evaluate(() => document.fullscreenElement === null), true);

    await page.click("#fullscreen");
    await page.waitForFunction(() => document.fullscreenElement !== null);
    await page.waitForFunction(() => window.luxTest.presentations.at(-1) === "fullscreen");
    assert.deepEqual(await page.evaluate(() => window.luxTest.results), ["granted"]);

    await page.keyboard.press("f");
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => window.luxTest.presentations.at(-1) === "inline");
    assert.deepEqual(await page.evaluate(() => window.luxTest.results), ["granted", "granted"]);
    assert.deepEqual(await page.evaluate(() => window.luxTest.delivered), [true, true]);

    await page.keyboard.press("f");
    await page.waitForFunction(() => document.fullscreenElement !== null);
    await page.evaluate(() => document.exitFullscreen());
    await page.waitForFunction(() => document.fullscreenElement === null);
    await page.waitForFunction(() => window.luxTest.presentations.at(-1) === "inline");

    assert.deepEqual(await page.evaluate(() => window.luxTest.presentations), [
      "fullscreen", "inline", "fullscreen", "inline",
    ]);
    assert.equal(await page.evaluate(() => window.luxTest.dispose()), 0);
    assert.deepEqual(errors, []);
  } finally {
    if (browser !== undefined) {
      await browser.close();
    }
    server.closeAllConnections();
    await new Promise((resolveClose, reject) => server.close((error) => error ? reject(error) : resolveClose()));
  }
});
