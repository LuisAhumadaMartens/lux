import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";

const types = new Map([
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".svg", "image/svg+xml"],
  [".json", "application/json"],
  [".wasm", "application/wasm"],
  [".m3u8", "application/vnd.apple.mpegurl"],
  [".mp4", "video/mp4"],
  [".m4s", "video/iso.segment"],
  [".webm", "video/webm"],
]);
const routes = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/engine/", bindingsDirectory],
  ["/hls/", resolve(repositoryRoot, "test/fixtures/web/hls_menu")],
  ["/unsupported.webm", resolve(repositoryRoot, "test/umbra/demux/fixtures/webm_vp8_vorbis.webm")],
  ["/tokens.css", resolve(repositoryRoot, "antumbra/generated/design-tokens.css")],
];

let browser;
let server;
let origin;

before(async () => {
  if (skip) {
    return;
  }
  server = createServer(async (request, response) => {
    const path = decodeURIComponent(request.url.split("?")[0]);
    for (const [prefix, target] of routes) {
      if (path === prefix || (prefix.endsWith("/") && path.startsWith(prefix))) {
        const file = prefix.endsWith("/") ? resolve(target, path.slice(prefix.length)) : target;
        if (!file.startsWith(target)) {
          break;
        }
        try {
          const body = await readFile(file);
          const headers = { "content-type": types.get(extname(file)) ?? "application/octet-stream", "accept-ranges": "bytes" };
          const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
          if (range) {
            const first = Number(range[1]);
            const last = Math.min(range[2] === "" ? body.length - 1 : Number(range[2]), body.length - 1);
            response.writeHead(206, { ...headers, "content-range": `bytes ${first}-${last}/${body.length}` }).end(body.subarray(first, last + 1));
          } else {
            response.writeHead(200, headers).end(body);
          }
          return;
        } catch {
          break;
        }
      }
    }
    if (path === "/") {
      response.writeHead(200, { "content-type": "text/html" }).end(
        "<!doctype html><html lang=\"en\"><head><title>engine</title><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body></body></html>");
      return;
    }
    response.writeHead(404).end();
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright.chromium.launch({ headless: true, args: ["--autoplay-policy=no-user-gesture-required"] });
});

after(async () => {
  await browser?.close();
  if (server?.listening) {
    server.closeAllConnections();
    await new Promise((resolveClose) => server.close(resolveClose));
  }
});

async function openEngine(settings, source) {
  const context = await browser.newContext({ viewport: { width: 900, height: 600 } });
  const page = await context.newPage();
  const failures = [];
  page.on("pageerror", (error) => failures.push(error.message));
  await page.goto(`${origin}/`);
  await page.evaluate(async ({ values, src }) => {
    const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
    const { LuxPlayer } = await import("/web/lux.mjs");
    const { default: createModule } = await import("/engine/lux_web_bindings.mjs");
    defineLuxPlayer();
    const module = await createModule();
    const element = document.createElement("lux-player");
    element.setAttribute("controls", "");
    element.style.display = "block";
    element.style.width = "640px";
    document.body.append(element);
    const player = LuxPlayer.create(module, { video: element.videoElement });
    for (const [key, value] of Object.entries(values)) {
      player.setSetting(key, value);
    }
    globalThis.fixture = { element, player, effects: [], errors: [] };
    element.addEventListener("uierror", (event) => globalThis.fixture.errors.push(String(event.detail.error)));
    element.player = player;
    player.src = new URL(src, location.href).href;
    player.load();
  }, { values: settings, src: source });
  return { context, page, failures };
}

const fixture = (page, expression) => page.evaluate(`(() => { const { element, player } = globalThis.fixture; return (${expression}); })()`);

async function ready(page) {
  await page.waitForFunction(() => {
    const button = globalThis.fixture.element.shadowRoot.querySelector("[data-control=settings]");
    return button !== null && !button.hidden && !button.disabled;
  }, undefined, { timeout: 30000 });
}

async function openSettings(page) {
  await page.locator("lux-player [data-control=settings]").click();
  await page.getByRole("menu").waitFor();
}

test("the settings menu lists audio and quality, and a choice changes the track on the player", { skip }, async () => {
  const { context, page, failures } = await openEngine({}, "/hls/master.m3u8");
  try {
    await ready(page);
    assert.deepEqual(await fixture(page, "element.ui !== null && globalThis.fixture.errors"), []);
    await openSettings(page);
    assert.deepEqual(await page.getByRole("menuitem").allTextContents(), ["Audio", "Quality", "Speed"]);
    assert.equal(await page.locator("lux-player [data-control=settings]").getAttribute("aria-expanded"), "true");

    await page.getByRole("menuitem", { name: "Audio" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    const audio = await page.getByRole("menuitemradio").allTextContents();
    assert.equal(audio.length, 2, JSON.stringify(audio));
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "true");
    assert.equal(await page.getByRole("menuitemradio").nth(1).getAttribute("aria-checked"), "false");
    await page.getByRole("menuitemradio").nth(1).click();
    await page.getByRole("menu").waitFor({ state: "detached" });

    await openSettings(page);
    await page.getByRole("menuitem", { name: "Audio" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menuitemradio").nth(1).getAttribute("aria-checked"), "true");
    await page.keyboard.press("Escape");
    await page.keyboard.press("Escape");

    await openSettings(page);
    await page.getByRole("menuitem", { name: "Quality" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    const quality = await page.getByRole("menuitemradio").allTextContents();
    assert.ok(quality.length >= 3, JSON.stringify(quality));
    assert.equal(quality[0], "Auto");
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "true");
    await page.getByRole("menuitemradio").nth(quality.length - 1).click();
    await page.getByRole("menu").waitFor({ state: "detached" });
    await openSettings(page);
    await page.getByRole("menuitem", { name: "Quality" }).click();
    await page.getByRole("menuitemradio").first().waitFor();
    assert.equal(await page.getByRole("menuitemradio").nth(0).getAttribute("aria-checked"), "false");
    assert.equal(await page.getByRole("menuitemradio").nth(quality.length - 1).getAttribute("aria-checked"), "true");
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a click and the shared keys play, pause and seek through the machine, and the seek bar follows", { skip }, async () => {
  const { context, page, failures } = await openEngine({}, "/hls/master.m3u8");
  try {
    await ready(page);
    await page.getByRole("button", { name: "Play" }).click();
    await page.getByRole("button", { name: "Pause" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), false);
    await page.waitForFunction(() => globalThis.fixture.element.videoElement.currentTime > 0.3, undefined, { timeout: 30000 });
    const width = () => page.locator("lux-player [part=seekbar-played]").evaluate((node) => Number.parseFloat(node.style.width));
    await page.waitForFunction(() => Number.parseFloat(globalThis.fixture.element.shadowRoot.querySelector("[part=seekbar-played]").style.width) > 0, undefined, { timeout: 30000 });
    assert.ok((await width()) > 0);
    assert.match(await page.locator("lux-player [part=time]").textContent(), /^0:0\d \/ 0:0[12]$/);

    await page.locator("lux-player [part=root]").focus();
    await page.keyboard.press("k");
    await page.getByRole("button", { name: "Play" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), true);
    const held = await width();
    await page.evaluate(() => new Promise((resolveFrames) => requestAnimationFrame(() => requestAnimationFrame(resolveFrames))));
    assert.equal(await width(), held);
    await page.keyboard.press("Space");
    await page.getByRole("button", { name: "Pause" }).waitFor();
    await page.keyboard.press("m");
    await page.waitForFunction(() => globalThis.fixture.player.muted === true);
    await page.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector("[data-control=mute]").getAttribute("aria-pressed") === "true");

    const box = await page.locator("lux-player [part=seekbar]").boundingBox();
    await page.mouse.click(box.x + box.width * 0.9, box.y + box.height / 2);
    await page.waitForFunction(() => globalThis.fixture.player.currentTime > 1.5, undefined, { timeout: 30000 });
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("on the tv layout every control is reachable with the arrow keys and Enter alone", { skip }, async () => {
  const { context, page, failures } = await openEngine({ "ui.spatial_navigation": "on" }, "/hls/master.m3u8");
  try {
    await ready(page);
    assert.equal(await fixture(page, "element.shadowRoot.querySelector('.root').getAttribute('data-layout')"), "tv");
    const active = () => page.evaluate(() => globalThis.fixture.element.shadowRoot.activeElement?.getAttribute("data-control") ?? null);
    await page.locator("lux-player [part=root]").focus();
    const reached = new Set();
    const walk = async (key) => {
      await page.keyboard.press(key);
      await page.evaluate(() => new Promise((resolveFrame) => requestAnimationFrame(() => resolveFrame())));
      const name = await active();
      if (name !== null) {
        reached.add(name);
      }
      return name;
    };
    await walk("ArrowRight");
    for (let step = 0; step < 6; step += 1) {
      await walk("ArrowRight");
    }
    for (let step = 0; step < 3; step += 1) {
      await walk("ArrowUp");
      await walk("ArrowDown");
      await walk("ArrowLeft");
    }
    for (const name of ["play_pause", "mute", "volume", "settings", "fullscreen", "seek_bar"]) {
      assert.ok(reached.has(name), `${name} was not reached: ${[...reached].join(", ")}`);
    }
    for (let step = 0; step < 8 && (await active()) !== "play_pause"; step += 1) {
      await page.keyboard.press("ArrowLeft");
    }
    assert.equal(await active(), "play_pause");
    await page.keyboard.press("Enter");
    await page.getByRole("button", { name: "Pause" }).waitFor();
    assert.equal(await fixture(page, "player.paused"), false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a decode failure shows the error panel with the catalogue string", { skip }, async () => {
  const { context, page, failures } = await openEngine({}, "/unsupported.webm");
  try {
    const panel = page.locator("lux-player [part=error]");
    await panel.waitFor({ state: "visible", timeout: 30000 });
    assert.match(await panel.innerText(), /Playback error\s+(Network error|Decoder error|Playback stopped\.) (Error )?\d{4}\./);
    assert.equal(await page.locator("lux-player [part=spinner]").isVisible(), false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});

test("a stall shorter than the spinner delay shows no spinner", { skip }, async () => {
  const { context, page, failures } = await openEngine({ "ui.spinner.delay_ms": 60000 }, "/hls/master.m3u8");
  try {
    const seen = await page.evaluate(() => new Promise((resolveSeen) => {
      const root = globalThis.fixture.element.shadowRoot.querySelector(".root");
      const phases = new Set();
      let spinnerShown = false;
      const poll = () => {
        phases.add(root.getAttribute("data-phase"));
        spinnerShown ||= !globalThis.fixture.element.shadowRoot.querySelector("[part=spinner]").hidden;
        if (phases.has("paused") || phases.has("error")) {
          resolveSeen({ phases: [...phases], spinnerShown });
        } else {
          requestAnimationFrame(poll);
        }
      };
      poll();
    }));
    assert.ok(seen.phases.includes("loading"), JSON.stringify(seen));
    assert.equal(seen.spinnerShown, false);
    assert.deepEqual(failures, []);
  } finally {
    await context.close();
  }
});
