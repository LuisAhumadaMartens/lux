import assert from "node:assert/strict";
import { existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");
const browserName = process.env.LUX_BROWSER || "chromium";
if (!["chromium", "firefox", "webkit"].includes(browserName)) {
  throw new Error(`Unsupported browser: ${browserName}`);
}

const repositoryRoot = fileURLToPath(new URL("../../../", import.meta.url));
const goldenDirectory = resolve(repositoryRoot, "test/umbra/ui/golden");
const snapshotDirectory = resolve(repositoryRoot, "test/web/ui_aria");
const update = process.env.LUX_UPDATE_ARIA === "1";
const types = new Map([[".mjs", "text/javascript"], [".css", "text/css"], [".svg", "image/svg+xml"], [".json", "application/json"]]);
const routes = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/fake.mjs", resolve(repositoryRoot, "tools/site/scripts/fake-media-player.mjs")],
  ["/fake-ui.mjs", resolve(repositoryRoot, "tools/site/scripts/fake-ui.mjs")],
  ["/tokens.css", resolve(repositoryRoot, "antumbra/generated/design-tokens.css")],
];

const goldens = readdirSync(goldenDirectory).filter((name) => name.endsWith(".json")).sort().map((name) => name.slice(0, -5));

let browser;
let server;
let origin;

before(async () => {
  server = createServer(async (request, response) => {
    const path = request.url.split("?")[0];
    for (const [prefix, target] of routes) {
      if (path === prefix || (prefix.endsWith("/") && path.startsWith(prefix))) {
        const file = prefix.endsWith("/") ? resolve(target, path.slice(prefix.length)) : target;
        if (file.startsWith(target)) {
          try {
            response.writeHead(200, { "content-type": types.get(extname(file)) ?? "application/octet-stream" }).end(await readFile(file));
            return;
          } catch {
            break;
          }
        }
      }
    }
    response.writeHead(200, { "content-type": "text/html" }).end(
      "<!doctype html><html lang=\"en\"><head><title>golden</title><link rel=\"stylesheet\" href=\"/tokens.css\"></head><body></body></html>");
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

async function snapshotOf(viewModel) {
  const context = await browser.newContext({ viewport: { width: 900, height: 600 }, reducedMotion: "reduce" });
  try {
    const page = await context.newPage();
    await page.goto(`${origin}/`);
    await page.evaluate(async (sections) => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { FakeMediaPlayer } = await import("/fake.mjs");
      const { FakeLuxUi } = await import("/fake-ui.mjs");
      defineLuxPlayer();
      document.body.innerHTML = "<lux-player id=\"p\" controls style=\"display:block;width:640px\"></lux-player>";
      const element = document.getElementById("p");
      element.uiFactory = (player, options) => {
        const ui = new FakeLuxUi(player, options, sections);
        ui.clock = sections.seek_bar.playhead.anchor_us;
        return ui;
      };
      element.player = new FakeMediaPlayer({ "ui.pip.enabled": false });
    }, viewModel);
    return `${await page.locator("lux-player").ariaSnapshot()}\n`;
  } finally {
    await context.close();
  }
}

test("every golden scenario has a recorded ARIA snapshot and every snapshot has a scenario", () => {
  if (update) {
    mkdirSync(snapshotDirectory, { recursive: true });
    return;
  }
  const recorded = existsSync(snapshotDirectory) ? readdirSync(snapshotDirectory).map((name) => name.replace(/\.aria\.yml$/, "")).sort() : [];
  assert.deepEqual(recorded, goldens);
});

for (const name of goldens) {
  test(`the element renders the ${name} scenario to its recorded ARIA snapshot`, async () => {
    const scenario = JSON.parse(readFileSync(resolve(goldenDirectory, `${name}.json`), "utf8"));
    const actual = await snapshotOf(scenario.view_model);
    const file = resolve(snapshotDirectory, `${name}.aria.yml`);
    if (update) {
      writeFileSync(file, actual);
      return;
    }
    assert.equal(actual, readFileSync(file, "utf8"));
  });
}
