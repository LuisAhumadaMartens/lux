import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { extname, join, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { pathToFileURL } from "node:url";
import { buildDemo, repositoryRoot } from "../demo/build.mjs";
import { buildPlayground } from "../playground/build.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const engine = process.env.LUX_PLAYGROUND_ENGINE || null;
const contentTypes = new Map([
  [".html", "text/html"],
  [".mjs", "text/javascript"],
  [".css", "text/css"],
  [".json", "application/json"],
  [".wasm", "application/wasm"],
  [".mp4", "video/mp4"],
  [".vtt", "text/vtt"],
  [".svg", "image/svg+xml"],
]);

let directory;
let server;
let browser;
let url;

before(async () => {
  directory = await mkdtemp(join(tmpdir(), "lux-playground-"));
  const site = join(directory, "lux");
  buildDemo({ output: join(site, "demo"), engine });
  buildPlayground({ output: join(site, "playground"), checker: engine });
  server = createServer(async (request, response) => {
    const { pathname } = new URL(request.url, "http://localhost");
    const file = resolve(directory, "." + pathname, pathname.endsWith("/") ? "index.html" : "");
    if (!file.startsWith(site + sep)) {
      response.writeHead(404).end();
      return;
    }
    try {
      const body = await readFile(file);
      const headers = {
        "content-type": contentTypes.get(extname(file)) ?? "application/octet-stream",
        "accept-ranges": "bytes",
      };
      const range = /^bytes=(\d+)-(\d*)$/.exec(request.headers.range ?? "");
      if (range === null) {
        response.writeHead(200, headers).end(body);
        return;
      }
      const start = Number(range[1]);
      const end = Math.min(range[2] === "" ? body.length - 1 : Number(range[2]), body.length - 1);
      if (start > end) {
        response.writeHead(416, { "content-range": `bytes */${body.length}` }).end();
        return;
      }
      response.writeHead(206, { ...headers, "content-range": `bytes ${start}-${end}/${body.length}` })
        .end(body.subarray(start, end + 1));
    } catch {
      response.writeHead(404).end();
    }
  });
  await new Promise((done, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", done);
  });
  url = `http://127.0.0.1:${server.address().port}/lux/playground/`;
  browser = await playwright[process.env.LUX_BROWSER ?? "chromium"].launch();
});

after(async () => {
  await browser?.close();
  if (server?.listening) {
    await new Promise((done) => server.close(done));
  }
  if (directory) {
    await rm(directory, { recursive: true });
  }
});

test("scheme and its legacy attribute override the system colour scheme on roots and hosts", async () => {
  const page = await browser.newPage({ colorScheme: "light" });
  try {
    await page.goto(url);
    const values = await page.evaluate(async () => {
      const cssUrl = document.querySelector('link[href$="design-tokens.css"]').href;
      const styles = new CSSStyleSheet();
      styles.replaceSync(await (await fetch(cssUrl)).text());
      const host = document.body.appendChild(document.createElement("div"));
      host.attachShadow({ mode: "open" }).adoptedStyleSheets = [styles];
      return [document.documentElement, host].map((element) => {
        const surface = () => getComputedStyle(element).getPropertyValue("--lux-color-surface-base").trim();
        const media = surface();
        element.setAttribute("data-lux-theme", "dark");
        const legacyDark = surface();
        element.setAttribute("data-lux-scheme", "light");
        const explicitLight = surface();
        element.setAttribute("data-lux-theme", "light");
        element.setAttribute("data-lux-scheme", "dark");
        const explicitDark = surface();
        element.removeAttribute("data-lux-theme");
        element.removeAttribute("data-lux-scheme");
        return { media, legacyDark, explicitLight, explicitDark };
      });
    });
    for (const { media, legacyDark, explicitLight, explicitDark } of values) {
      assert.notEqual(media, legacyDark);
      assert.equal(explicitLight, media);
      assert.equal(explicitDark, legacyDark);
    }
  } finally {
    await page.close();
  }
});

test("live edits update aliases, report contrast and round-trip on a prefixed site", async () => {
  const page = await browser.newPage({ colorScheme: "dark" });
  try {
    await page.goto(url);
    await page.getByText("Semantic · color", { exact: true }).click();
    const preview = page.locator("lux-player");
    const foreground = page.getByLabel("color.control.foreground", { exact: true });
    const background = page.getByLabel("color.control.background", { exact: true });
    const buttonContrast = page.getByRole("row").filter({ hasText: "player.button.foreground / player.button.background" });
    const { contrastPairs } = await page.evaluate(async () => (await fetch("tokens/contract.json")).json());
    const checked = contrastPairs.filter(({ role }) => role !== "exempt");
    assert.ok(checked.some(({ foreground }) => foreground === "player.focus.ring"));
    assert.equal(await page.locator("#contrast-pairs tr").count(), checked.length);
    assert.match(await page.getByRole("row").filter({ hasText: "player.focus.ring / color.surface.base" }).innerText(),
      /Meets 3:1 in preview/);
    assert.match(await buttonContrast.innerText(), /Meets 4\.5:1 in preview/);
    await foreground.fill("#ffffff");
    await background.fill("#ffffff");
    assert.equal(await preview.evaluate((element) =>
      getComputedStyle(element).getPropertyValue("--lux-player-button-background").trim()), "#ffffff");
    assert.match(await buttonContrast.innerText(), /1\.00:1\s+Below 4\.5:1/);

    await background.fill("invalid");
    assert.equal(await background.getAttribute("aria-invalid"), "true");
    const shared = await page.getByLabel("Share this preview").inputValue();
    assert.match(shared, /#color.control.background=%23ffffff/);
    await background.fill("#00000080");
    assert.match(await buttonContrast.innerText(), /Needs an opaque backdrop/);

    await page.goto(shared);
    await page.getByText("Semantic · color", { exact: true }).click();
    assert.equal(await background.inputValue(), "#ffffff");
    assert.match(await buttonContrast.innerText(), /Below 4\.5:1/);
    await page.getByRole("button", { name: "Reset overrides", exact: true }).click();
    assert.equal(await background.inputValue(), "");
    assert.equal(await page.getByLabel("Share this preview").inputValue(), url);
    assert.match(await buttonContrast.innerText(), /Meets 4\.5:1 in preview/);
  } finally {
    await page.close();
  }
});

for (const colorScheme of ["light", "dark"]) {
  test(`text over the video is reported with the colours drawn there in the ${colorScheme} scheme`, async () => {
    const page = await browser.newPage({ colorScheme });
    try {
      await page.goto(url);
      for (const pair of ["color.text.primary / color.surface.scrim", "color.text.secondary / color.surface.scrim",
        "player.captions.text / player.captions.window"]) {
        const row = page.getByRole("row").filter({ hasText: pair });
        await row.filter({ hasText: "Meets 4.5:1 in preview" }).waitFor({ state: "attached" });
      }
    } finally {
      await page.close();
    }
  });
}

test("large text preview follows the resolved size and weight", async () => {
  const page = await browser.newPage();
  try {
    await page.route("**/tokens/contract.json", async (route) => {
      const response = await route.fetch();
      const contract = await response.json();
      const pair = contract.contrastPairs.find(({ foreground }) => foreground === "color.text.primary");
      Object.assign(pair, {
        role: "large_text", fontSize: "typography.font_size.body", fontWeight: "typography.font_weight.medium",
      });
      await route.fulfill({ response, json: contract });
    });
    await page.goto(url);
    await page.getByText("Semantic · typography", { exact: true }).click();
    const size = page.getByLabel("typography.font_size.body", { exact: true });
    const weight = page.getByLabel("typography.font_weight.medium", { exact: true });
    const row = page.getByRole("row").filter({ hasText: "color.text.primary / color.surface.base" });
    await size.fill("18.66px");
    await weight.fill("699");
    assert.match(await row.innerText(), /4\.5:1 in preview/);
    await weight.fill("700");
    assert.match(await row.innerText(), /3:1 in preview/);
    await size.fill("18.65px");
    assert.match(await row.innerText(), /4\.5:1 in preview/);
    await size.fill("1.5rem");
    await weight.fill("400");
    assert.match(await row.innerText(), /3:1 in preview/);
  } finally {
    await page.close();
  }
});

test("shows shipped colours in OKLCH and accepts, previews and exports OKLCH edits", async () => {
  const page = await browser.newPage({ colorScheme: "dark" });
  try {
    await page.goto(url);
    await page.getByText("Semantic · color", { exact: true }).click();
    const preview = page.locator("lux-player");
    const foreground = page.getByLabel("color.control.foreground", { exact: true });
    const background = page.getByLabel("color.control.background", { exact: true });
    const buttonContrast = page.getByRole("row").filter({ hasText: "player.button.foreground / player.button.background" });
    assert.match(await page.getByLabel("color.accent.played", { exact: true }).getAttribute("placeholder"),
      /^rgb\(0% 58\.777% 99\.991%\)$/);
    assert.match(await background.getAttribute("placeholder"), /^oklch\(/);
    assert.equal(await page.getByLabel("Pick color.accent.played", { exact: true }).inputValue(), "#0096ff");
    assert.match(await buttonContrast.innerText(), /Meets 4\.5:1 in preview/);

    await foreground.fill("oklch(76% 0.27 220)");
    await background.fill("#484848");
    assert.match(await buttonContrast.innerText(), /4\.95:1\s+Meets 4\.5:1 in preview/);
    assert.equal(await page.getByRole("heading", { name: "sRGB contrast preview" }).isVisible(), true);
    assert.equal(await page.getByText("on the exported tokens to check the minimum across all gamuts and token contexts.").isVisible(), true);

    await foreground.fill("oklch(1 0 0)");
    await background.fill("oklch(100% 0 0)");
    assert.equal(await preview.evaluate((element) =>
      getComputedStyle(element).getPropertyValue("--lux-player-button-background").trim()), "oklch(100% 0 0)");
    assert.equal(await page.getByLabel("Pick color.control.background", { exact: true }).inputValue(), "#ffffff");
    assert.match(await buttonContrast.innerText(), /1\.00:1\s+Below 4\.5:1/);
    await background.fill("oklch(120% 0 0)");
    assert.equal(await background.getAttribute("aria-invalid"), "true");

    await background.fill("oklch(20% 0.04 260 / 50%)");
    assert.match(await buttonContrast.innerText(), /Needs an opaque backdrop/);
    const shared = await page.getByLabel("Share this preview").inputValue();
    await page.goto(shared);
    await page.getByText("Semantic · color", { exact: true }).click();
    assert.equal(await background.inputValue(), "oklch(20% 0.04 260 / 0.5)");
    const text = await page.getByLabel("Patch against the shipped tokens").inputValue();
    assert.match(text, /^\+\s+"colorSpace": "oklch",$/m);
    assert.match(text, /^\+\s+"components": \[0\.2, 0\.04, 260\],$/m);
    assert.match(text, /^\+\s+"alpha": 0\.5$/m);
  } finally {
    await page.close();
  }
});

test("exports edits as a patch and changed token files, and rejects an unexportable shadow", async () => {
  const page = await browser.newPage({ colorScheme: "dark" });
  try {
    await page.goto(url);
    const patch = page.getByLabel("Patch against the shipped tokens");
    const status = page.locator("#export-status");
    const copy = page.getByRole("button", { name: "Copy patch" });
    assert.equal(await patch.inputValue(), "");
    assert.equal(await copy.isDisabled(), true);
    assert.equal(await page.locator("#export-downloads").isHidden(), true);

    await page.getByText("Semantic · color", { exact: true }).click();
    await page.getByLabel("color.accent.played", { exact: true }).fill("#ff8800");
    assert.match(await status.innerText(), /^1 override ready\.$/);
    const text = await patch.inputValue();
    assert.match(text, /^diff --git a\/themes\/classic\/tokens\/primitives\.tokens\.json b\//);
    assert.match(text, /^\+\s+"hex": "#ff8800"$/m);
    assert.match(text, /^\+\s+"\$value": "\{playground\.color\.accent\.played\.value\}",$/m);
    const links = await page.locator("#export-files a").evaluateAll((anchors) =>
      anchors.map((anchor) => anchor.download));
    assert.deepEqual(links, ["lux-token-overrides.patch", "primitives.tokens.json", "semantic.tokens.json"]);
    const exported = await page.locator("#export-files a").nth(1).evaluate(async (anchor) =>
      (await fetch(anchor.href)).text());
    assert.equal(JSON.parse(exported).playground.color.accent.played.value.$value.hex, "#ff8800");

    await page.getByText("Component · player", { exact: true }).click();
    await page.getByLabel("player.seekbar.track", { exact: true }).fill("#223344");
    assert.match(await status.innerText(), /^2 overrides ready\.$/);
    assert.equal(await page.locator("#export-files a").count(), 4);

    await page.getByLabel("color.text.primary", { exact: true }).fill("#101010");
    assert.match(await status.innerText(), /3 overrides ready\. \d+ contrast pairs? (is|are) below the preview minimum/);

    await page.getByText("Semantic · elevation", { exact: true }).click();
    await page.getByLabel("elevation.raised", { exact: true }).fill("none");
    assert.match(await status.innerText(), /no DTCG form/);
    assert.equal(await patch.inputValue(), "");
    assert.equal(await copy.isDisabled(), true);

    await page.getByRole("button", { name: "Reset overrides", exact: true }).click();
    assert.equal(await patch.inputValue(), "");
    assert.equal(await page.locator("#export-downloads").isHidden(), true);
    assert.match(await status.innerText(), /Edit a token to export it/);
  } finally {
    await page.close();
  }
});

test("packaged Wasm preview plays captions, opens settings and renders a playback error", {
  skip: engine === null && "Set LUX_PLAYGROUND_ENGINE to a single-threaded Wasm release",
}, async () => {
  const page = await browser.newPage();
  try {
    await page.goto(url);
    await page.getByRole("button", { name: "Play sample with captions" }).click({ timeout: 10000 });
    await page.waitForFunction(() => document.querySelector("lux-player").videoElement.currentTime > 0.05,
      undefined, { timeout: 10000 });
    await page.getByText("Caption preview", { exact: true }).waitFor({ timeout: 5000 });
    await page.locator("lux-player").evaluate((element) => {
      element.pause();
      element.showControls();
    });
    await page.getByRole("button", { name: "Settings" }).click({ timeout: 5000 });
    await page.getByRole("menu", { name: "Settings" }).waitFor({ timeout: 5000 });
    await page.getByRole("button", { name: "Preview playback error" }).click();
    const error = page.locator("lux-player [part=error]");
    await error.waitFor({ timeout: 5000 });
    assert.match(await error.innerText(), /Playback error/);
    await page.getByRole("button", { name: "Play sample with captions" }).click();
    await error.waitFor({ state: "hidden", timeout: 5000 });
    await page.getByText("Caption preview", { exact: true }).waitFor({ timeout: 5000 });
  } catch (error) {
    const detail = await page.locator("lux-player").evaluate((element) => ({
      error: element.player?.error,
      status: element.player?.readyState,
      time: element.videoElement.currentTime,
      preview: document.getElementById("preview-status").textContent,
    }));
    throw new Error(`Preview state: ${JSON.stringify(detail)}`, { cause: error });
  } finally {
    await page.close();
  }
});

test("the theme checker says when this build has no module", { skip: engine !== null }, async () => {
  const page = await browser.newPage();
  try {
    await page.goto(url);
    await page.getByText("Theme checking is not available in this build.").waitFor();
    assert.equal(await page.getByLabel("Theme folder").isDisabled(), true);
  } finally {
    await page.close();
  }
});

test("a chosen theme folder and bundle are checked in the page", { skip: engine === null }, async () => {
  const page = await browser.newPage();
  try {
    await page.goto(url);
    const status = page.locator("#theme-check-status");
    await page.getByText("Nothing is uploaded.").waitFor();
    await page.getByLabel("Check as an official theme").check();
    await page.getByLabel("Theme folder").setInputFiles(join(repositoryRoot, "themes/classic"));
    await status.filter({ hasText: "classic is accepted" }).waitFor();

    await page.getByLabel("Theme bundle").setInputFiles(
      join(repositoryRoot, "test/fuzz/theme_bundle_fuzzer/corpus/minimal.lux"));
    await status.filter({ hasText: "minimal.lux is rejected" }).waitFor();
    assert.match(await page.locator("#theme-check-results").innerText(), /error \[theme\.manifest\.required\]/);
  } finally {
    await page.close();
  }
});
