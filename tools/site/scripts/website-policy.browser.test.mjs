import assert from "node:assert/strict";
import { existsSync } from "node:fs";
import { readdir, readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, join, relative, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { pathToFileURL } from "node:url";

import { hasPolicy } from "./content-security-policy.mjs";

const siteDirectory = process.env.LUX_SITE_DIR ? resolve(process.env.LUX_SITE_DIR) : null;
const skip = siteDirectory === null && "set LUX_SITE_DIR to an assembled site";
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}
const withEngine = siteDirectory !== null && existsSync(join(siteDirectory, "playground/checker/lux_theme_check.wasm"));
const unpolicedRoutes = ["api/cpp/", "conformance/"];

const types = new Map([
  [".html", "text/html; charset=utf-8"], [".css", "text/css"], [".js", "text/javascript"], [".mjs", "text/javascript"],
  [".json", "application/json"], [".svg", "image/svg+xml"], [".png", "image/png"], [".ttf", "font/ttf"],
  [".woff2", "font/woff2"], [".wasm", "application/wasm"], [".mp4", "video/mp4"], [".webm", "video/webm"],
  [".vtt", "text/vtt"],
]);

let browser;
let server;
let origin;
let pages;

async function serve(request, response) {
  const file = resolve(join(siteDirectory, new URL(request.url, "http://site").pathname));
  if (file !== siteDirectory && !file.startsWith(siteDirectory + sep)) {
    response.writeHead(403).end();
    return;
  }
  const target = extname(file) === "" ? join(file, "index.html") : file;
  try {
    const body = await readFile(target);
    response.writeHead(200, { "content-type": types.get(extname(target)) ?? "application/octet-stream" }).end(body);
  } catch {
    response.writeHead(404).end();
  }
}

before(async () => {
  if (skip) return;
  const playwright = process.env.LUX_PLAYWRIGHT_PATH
    ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
    : await import("playwright");
  const entries = await readdir(siteDirectory, { withFileTypes: true, recursive: true });
  pages = entries
    .filter((entry) => entry.isFile() && entry.name.endsWith(".html"))
    .map((entry) => relative(siteDirectory, join(entry.parentPath, entry.name)).split(sep).join("/"))
    .filter((path) => !unpolicedRoutes.some((route) => path.startsWith(route)))
    .toSorted();
  server = createServer(serve);
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright[browserName].launch({ headless: true });
});

after(async () => {
  await browser?.close();
  server?.closeAllConnections();
  server?.close();
});

async function watched(options = {}) {
  const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, ...options });
  const violations = [];
  await context.exposeBinding("reportViolation", ({ page }, violation) => {
    violations.push(`${new URL(page.url()).pathname}: ${violation}`);
  });
  await context.addInitScript(() => {
    document.addEventListener("securitypolicyviolation", (event) => {
      globalThis.reportViolation(`${event.effectiveDirective} blocked ${event.blockedURI}`);
    });
  });
  const page = await context.newPage();
  const errors = [];
  page.on("pageerror", (error) => errors.push(`${new URL(page.url()).pathname}: ${error.message}`));
  return { context, page, violations, errors };
}

test("every published page carries a content security policy", { skip }, async () => {
  const unprotected = [];
  for (const path of pages) {
    if (!hasPolicy(await readFile(join(siteDirectory, path), "utf8"))) unprotected.push(path);
  }
  assert.ok(pages.length > 0);
  assert.deepEqual(unprotected, []);
});

test("no page is blocked by its own policy", { skip, timeout: 600_000 }, async () => {
  const { context, page, violations } = await watched();
  for (const path of pages) {
    await page.goto(`${origin}/${path.replace(/index\.html$/, "")}`, { waitUntil: "load" });
  }
  await context.close();
  assert.deepEqual(violations, []);
});

test("documentation search works under the policy", { skip }, async () => {
  const { context, page, violations, errors } = await watched();
  await page.goto(`${origin}/overview/`);
  const button = page.locator("button[data-open-modal]");
  const keys = await button.locator("kbd kbd").allTextContents();
  assert.ok(keys.length > 0);
  assert.equal(await button.getAttribute("aria-label"), ["Search", ...keys].join(" "));
  await button.click();
  await page.locator("#starlight__search input").fill("theme");
  await page.locator("#starlight__search .pagefind-ui__result-link").first().waitFor();
  await context.close();
  assert.deepEqual({ violations, errors }, { violations: [], errors: [] });
});

test("the playground loads its engine and checks a theme under its policy", { skip: skip || !withEngine }, async () => {
  const { context, page, violations, errors } = await watched();
  await page.goto(`${origin}/playground/`);
  await page.locator("#play-preview:not([disabled])").waitFor();
  await page.locator("#play-preview").click();
  await page.waitForFunction(() => document.getElementById("preview").currentTime > 0);
  await page.locator("#theme-bundle:not([disabled])").waitFor();
  await page.locator("#theme-bundle").setInputFiles(join(import.meta.dirname, "../../../themes/classic.lux"));
  await page.locator("#theme-check-status", { hasText: /pass|error|warning|problem/i }).waitFor();
  await context.close();
  assert.deepEqual({ violations, errors }, { violations: [], errors: [] });
});

test("the published demo starts and lists themes in each language", { skip }, async () => {
  const { context, page, violations, errors } = await watched();
  try {
    for (const [path, label] of [["demo/", "Theme"], ["es/demo/", "Diseño"], ["ca/demo/", "Tema"]]) {
      await page.goto(`${origin}/${path}`);
      const themes = page.getByRole("combobox", { name: label, exact: true });
      await themes.waitFor({ timeout: 5_000 });
      await page.locator("html[data-demo=ready]").waitFor({ timeout: 15_000 });
      assert.ok(await themes.locator("option").count() > 1, path);
    }
    assert.deepEqual({ violations, errors }, { violations: [], errors: [] });
  } finally {
    await context.close();
  }
});

test("website pages load the compressed font", { skip }, async () => {
  const { context, page, violations } = await watched();
  const fonts = [];
  page.on("response", (response) => {
    if (response.url().includes("/fonts/")) fonts.push(`${response.status()} ${new URL(response.url()).pathname}`);
  });
  await page.goto(`${origin}/guides/web/`);
  const faces = await page.evaluate(async () => (await document.fonts.load('400 16px "Open Sans"')).map(
    (face) => face.status));
  await context.close();
  assert.deepEqual(faces, ["loaded"]);
  assert.deepEqual(fonts, ["200 /fonts/open-sans/OpenSans.woff2"]);
  assert.deepEqual(violations, []);
});

test("the guide search placeholder fits its field", { skip }, async () => {
  const { context, page } = await watched();
  const clipped = [];
  for (const path of ["guides/web/", "es/guides/web/", "ca/guides/web/"]) {
    for (const width of [901, 1100, 1280]) {
      await page.setViewportSize({ width, height: 800 });
      await page.goto(`${origin}/${path}`);
      const spare = await page.evaluate(async () => {
        await document.fonts.ready;
        const input = document.getElementById("query");
        const measure = document.createElement("canvas").getContext("2d");
        measure.font = getComputedStyle(input).font;
        return input.clientWidth - measure.measureText(input.placeholder).width;
      });
      if (spare < 6) clipped.push(`${path} at ${width}px has ${Math.round(spare)}px to spare`);
    }
  }
  await context.close();
  assert.deepEqual(clipped, []);
});
