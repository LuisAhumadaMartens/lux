import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}

const webRoot = fileURLToPath(new URL("../../../web/", import.meta.url));
const files = new Map([
  ["/settings_panel.mjs", "settings_panel.mjs"],
  ["/generated/settings_panel.mjs", "generated/settings_panel.mjs"],
]);

let browser;
let server;
let origin;
let context;
let page;

before(async () => {
  const sources = new Map();
  for (const [url, file] of files) {
    sources.set(url, await readFile(resolve(webRoot, file)));
  }
  server = createServer((request, response) => {
    const path = request.url.split("?")[0];
    if (sources.has(path)) {
      response.writeHead(200, { "content-type": "text/javascript" }).end(sources.get(path));
    } else {
      response.writeHead(200, { "content-type": "text/html" }).end("<!doctype html><title>settings</title><div id=\"root\"></div>");
    }
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright[browserName].launch({ headless: true });
});

after(async () => {
  await browser?.close();
  if (server?.listening) {
    server.closeAllConnections();
    await new Promise((resolveClose) => server.close(resolveClose));
  }
});

async function open(suffix = "") {
  context = await browser.newContext();
  page = await context.newPage();
  await page.goto(`${origin}/${suffix}`);
  await page.evaluate(async () => {
    const { SettingsModel, renderSettingsPanel } = await import("/settings_panel.mjs");
    const calls = [];
    const target = { setSetting: async (key, value) => { calls.push([key, value]); } };
    const model = new SettingsModel({ storage: globalThis.localStorage, hash: globalThis.location.hash, target });
    const view = renderSettingsPanel(model, document.getElementById("root"));
    globalThis.panelTest = { calls, model, view };
  });
}

async function close() {
  await context.close();
}

const row = (key) => page.locator(`.lux-setting[data-key="${key}"]`);
const calls = () => page.evaluate(() => globalThis.panelTest.calls);

test("the panel contains a control of the right kind for each setting", async () => {
  await open();
  try {
    const expected = await page.evaluate(async () => {
      const { settingsPanelDescriptors } = await import("/generated/settings_panel.mjs");
      return settingsPanelDescriptors.map((entry) => [entry.key, entry.control]);
    });
    const rendered = await page.$$eval(".lux-setting", (rows) => rows.map((node) => [node.dataset.key, node.dataset.control]));
    assert.deepEqual(rendered, expected);
    assert.equal(await row("abr.enabled").locator("input[type=checkbox][role=switch]").count(), 1);
    assert.equal(await row("engine.output_path").locator("select").count(), 1);
    assert.equal(await row("text.background_opacity_percent").locator("input[type=range]").count(), 1);
    assert.equal(await row("text.background_opacity_percent").locator("input[type=number]").count(), 1);
    assert.equal(await row("abr.max_height").locator("input[type=number]").count(), 1);
    assert.equal(await row("text.text_colour").locator("input[type=color]").count(), 1);
    assert.equal(await row("ads.ima.locale").locator("input[type=text]").count(), 1);
    assert.equal(await row("abr.enabled").locator(".lux-setting__description").count(), 1);
    assert.equal(await row("abr.max_height").locator(".lux-setting__unit").count(), 0);
    assert.equal(await row("abr.rendition_exclusion_ms").locator(".lux-setting__unit").textContent(), "ms");
  } finally {
    await close();
  }
});

test("keys that are unavailable on web never appear", async () => {
  await open();
  try {
    const rendered = await page.$$eval(".lux-setting", (rows) => rows.map((node) => node.dataset.key));
    const known = await page.evaluate(async () => (await import("/generated/settings_panel.mjs")).settingsPanelDescriptors.map((entry) => entry.key));
    assert.deepEqual([...rendered].sort(), [...known].sort());
    for (const key of ["network.srt.latency_ms", "demux.ffmpeg.mode", "playback.sync.mode"]) {
      assert.equal(rendered.includes(key), false, key);
    }
  } finally {
    await close();
  }
});

test("a live toggle takes effect without a reload", async () => {
  await open();
  try {
    await row("abr.enabled").locator("input").uncheck();
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.deepEqual(await calls(), [["abr.enabled", false]]);
    assert.equal(await row("abr.enabled").getAttribute("data-state"), "applied");
    assert.equal(await row("abr.enabled").locator(".lux-setting__status").textContent(), "Applied");
    assert.equal(await row("abr.enabled").locator(".lux-setting__apply").getAttribute("data-apply"), "live");
  } finally {
    await close();
  }
});

test("a setting that needs a reload is marked and held back", async () => {
  await open();
  try {
    const keys = await page.evaluate(() => globalThis.panelTest.model.descriptors.filter((entry) => entry.apply === "next_load").map((entry) => entry.key));
    const key = keys.find((entry) => entry === "abr.max_height");
    await row(key).locator("input").fill("720");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.deepEqual(await calls(), []);
    assert.equal(await row(key).getAttribute("data-state"), "pending_next_load");
    assert.equal(await row(key).locator(".lux-setting__apply").textContent(), "Applies on the next load");
  } finally {
    await close();
  }
});

test("out-of-range input shows the schema message and is not applied", async () => {
  await open();
  try {
    const input = row("text.background_opacity_percent").locator("input[type=number]");
    await input.fill("250");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    const message = row("text.background_opacity_percent").locator(".lux-setting__message");
    assert.equal(await message.textContent(), "text.background_opacity_percent must be between 0 and 100 percent.");
    assert.equal(await message.isVisible(), true);
    assert.equal(await input.getAttribute("aria-invalid"), "true");
    assert.deepEqual(await calls(), []);
    await input.fill("40");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await message.isVisible(), false);
    assert.equal(await input.getAttribute("aria-invalid"), "false");
    assert.deepEqual(await calls(), [["text.background_opacity_percent", 40]]);
    assert.equal(await row("text.background_opacity_percent").locator("input[type=range]").inputValue(), "40");
  } finally {
    await close();
  }
});

test("the slider and the number box move together", async () => {
  await open();
  try {
    await row("text.background_opacity_percent").locator("input[type=range]").fill("20");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await row("text.background_opacity_percent").locator("input[type=number]").inputValue(), "20");
    assert.deepEqual(await calls(), [["text.background_opacity_percent", 20]]);
  } finally {
    await close();
  }
});

test("a colour and a list setting accept valid values and reject invalid ones", async () => {
  await open();
  try {
    await row("text.text_colour").locator("input").fill("#12ab34");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.deepEqual(await calls(), [["text.text_colour", "#12ab34"]]);
    const list = row("tracks.audio.preferred_languages").locator("input");
    await list.fill("en,,fr");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await row("tracks.audio.preferred_languages").locator(".lux-setting__message").isVisible(), true);
  } finally {
    await close();
  }
});

test("reset restores one key and reset all restores every key", async () => {
  await open();
  try {
    const reset = row("abr.enabled").locator(".lux-setting__reset");
    assert.equal(await reset.isDisabled(), true);
    await row("abr.enabled").locator("input").uncheck();
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await reset.isDisabled(), false);
    await reset.click();
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await row("abr.enabled").locator("input").isChecked(), true);
    assert.deepEqual((await calls()).at(-1), ["abr.enabled", true]);
    await row("abr.enabled").locator("input").uncheck();
    await row("text.background_opacity_percent").locator("input[type=number]").fill("10");
    await page.evaluate(() => globalThis.panelTest.model.settled());
    await page.locator(".lux-settings__reset-all").click();
    await page.evaluate(() => globalThis.panelTest.model.settled());
    assert.equal(await row("abr.enabled").locator("input").isChecked(), true);
    assert.equal(await row("text.background_opacity_percent").locator("input[type=number]").inputValue(), "75");
    assert.deepEqual(await page.evaluate(() => globalThis.panelTest.model.values()), {});
  } finally {
    await close();
  }
});

test("values persist across a reload and appear in a permalink", async () => {
  await open();
  try {
    await row("abr.enabled").locator("input").uncheck();
    await page.evaluate(() => globalThis.panelTest.model.settled());
    const link = await page.evaluate(() => globalThis.panelTest.model.permalink(globalThis.location.href));
    assert.match(link, /^http:\/\/127\.0\.0\.1:\d+\/#set\.abr\.enabled=false$/);
    await page.reload();
    await page.evaluate(async () => {
      const { SettingsModel, renderSettingsPanel } = await import("/settings_panel.mjs");
      const model = new SettingsModel({ storage: globalThis.localStorage, hash: globalThis.location.hash });
      renderSettingsPanel(model, document.getElementById("root"));
    });
    assert.equal(await row("abr.enabled").locator("input").isChecked(), false);
    const fresh = await context.newPage();
    try {
      await fresh.goto(link.replace(/#.*/, "") + "#set.abr.enabled=false&set.text.background_opacity_percent=33");
      await fresh.evaluate(async () => {
        const { SettingsModel, renderSettingsPanel } = await import("/settings_panel.mjs");
        const model = new SettingsModel({ storage: globalThis.localStorage, hash: globalThis.location.hash });
        renderSettingsPanel(model, document.getElementById("root"));
      });
      assert.equal(await fresh.locator('.lux-setting[data-key="text.background_opacity_percent"] input[type=number]').inputValue(), "33");
    } finally {
      await fresh.close();
    }
  } finally {
    await close();
  }
});
