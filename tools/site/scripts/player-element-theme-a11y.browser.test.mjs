import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { createRequire } from "node:module";
import { extname, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";

const types = new Map([
  [".mjs", "text/javascript"], [".css", "text/css"], [".svg", "image/svg+xml"], [".wasm", "application/wasm"],
  [".m3u8", "application/vnd.apple.mpegurl"], [".mp4", "video/mp4"], [".m4s", "video/iso.segment"], [".vtt", "text/vtt"],
]);
const routes = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/engine/", bindingsDirectory],
  ["/media/", resolve(repositoryRoot, "test/fixtures/web/hls_controls")],
];

const themeIndex = JSON.parse(readFileSync(resolve(repositoryRoot, "themes/index.json"), "utf8"));
const officialThemes = themeIndex.themes.map(({ id, path }) => ({
  id,
  name: path,
  layouts: JSON.parse(readFileSync(resolve(repositoryRoot, "themes", path, "theme.json"), "utf8")).layouts,
}));
const contract = JSON.parse(readFileSync(resolve(repositoryRoot, "design/contract/contract.json"), "utf8"));
const targetRanges = contract.dimensionRanges["target.minimum"];

const classes = [
  {
    name: "desktop", screen: "desktop", density: "desktop", settings: { "ui.spatial_navigation": "off" },
    context: { viewport: { width: 1000, height: 700 } }, size: { width: "800px", height: "450px" },
  },
  ...[360, 412].map((width) => ({
    name: "mobile", screen: `${width}px phone`, density: "phone", settings: { "ui.spatial_navigation": "off" },
    context: { viewport: { width, height: 780 }, hasTouch: true, isMobile: true }, size: { width: "100%", height: "" },
  })),
  {
    name: "tv", screen: "tv", density: "tv", settings: { "ui.spatial_navigation": "on" },
    context: { viewport: { width: 1280, height: 720 } }, size: { width: "1280px", height: "720px" },
  },
];

function variants(theme) {
  return classes.flatMap((layoutClass) => {
    const names = Object.entries(theme.layouts)
      .filter(([, layout]) => layout.classes.includes(layoutClass.name))
      .map(([name]) => name);
    assert.ok(names.length > 0, `${theme.name} has a ${layoutClass.name} layout`);
    return names.map((layout) => ({
      ...layoutClass,
      layout,
      settings: { ...layoutClass.settings, "ui.theme.id": theme.id, [`ui.layout.${layoutClass.name}`]: layout },
    }));
  });
}

let browser;
let server;
let origin;

before(async () => {
  if (skip) {
    return;
  }
  server = createServer(async (request, response) => {
    const path = decodeURIComponent(new URL(request.url, "http://localhost").pathname);
    if (path === "/") {
      response.writeHead(200, { "content-type": "text/html" }).end(
        "<!doctype html><html lang=\"en\"><head><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>theme accessibility</title><link rel=\"icon\" href=\"/web/generated/icons/play.svg\"><style>body { margin: 0; }</style></head><body><main><lux-player controls></lux-player></main></body></html>");
      return;
    }
    for (const [prefix, target] of routes) {
      if (path.startsWith(prefix)) {
        const file = resolve(target, path.slice(prefix.length));
        if (!file.startsWith(target + sep)) {
          break;
        }
        try {
          const body = await readFile(file);
          response.writeHead(200, { "content-type": types.get(extname(file)) ?? "application/octet-stream" }).end(body);
          return;
        } catch {
          break;
        }
      }
    }
    response.writeHead(404).end();
  });
  await new Promise((resolveListen, reject) => {
    server.once("error", reject);
    server.listen(0, "127.0.0.1", resolveListen);
  });
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await playwright.chromium.launch();
});

after(async () => {
  try {
    await browser?.close();
  } finally {
    server?.close();
  }
});

async function withPlayer(variant, scheme, body) {
  const context = await browser.newContext({ reducedMotion: "reduce", ...variant.context });
  try {
    const tab = await context.newPage();
    const problems = [];
    tab.on("pageerror", (error) => problems.push(String(error)));
    await tab.goto(`${origin}/`);
    await tab.addScriptTag({ path: createRequire(import.meta.url).resolve("axe-core/axe.min.js") });
    await tab.evaluate(async ({ settings, size, density, scheme: wanted }) => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { LuxPlayer } = await import("/web/lux.mjs");
      const { default: create } = await import("/engine/lux_web_bindings.mjs");
      const module = await create();
      const element = document.querySelector("lux-player");
      element.style.display = "block";
      element.style.width = size.width;
      element.style.height = size.height;
      element.setAttribute("data-lux-density", density);
      element.setAttribute("data-lux-scheme", wanted);
      defineLuxPlayer();
      const player = LuxPlayer.create(module, { video: element.videoElement });
      for (const [key, value] of Object.entries(settings)) {
        player.setSetting(key, value);
      }
      element.player = player;
      element.videoElement.muted = true;
      player.src = `${location.origin}/media/master_subtitles.m3u8`;
      globalThis.fixture = { element, player };
    }, { settings: variant.settings, size: variant.size, density: variant.density, scheme });
    await tab.waitForFunction(() => {
      const shadow = globalThis.fixture.element.shadowRoot;
      const seek = shadow.querySelector('[data-control="seek_bar"]');
      return shadow.querySelector(".region") !== null && seek !== null && !seek.disabled;
    });
    await body(tab);
    assert.deepEqual(problems, []);
  } finally {
    await context.close();
  }
}

function inspectTargets(tab, selector) {
  return tab.evaluate((wanted) => {
    const element = globalThis.fixture.element;
    const shadow = element.shadowRoot;
    const minimum = Number.parseFloat(getComputedStyle(element).getPropertyValue("--lux-target-minimum"));
    const nodes = [...shadow.querySelectorAll(wanted)]
      .filter((node) => node.getClientRects().length > 0 && getComputedStyle(node).visibility === "visible");
    const label = (node) => node.getAttribute("data-control") ?? node.getAttribute("part") ?? node.textContent.trim();
    const targets = nodes.map((node) => {
      if (node.closest(".menu") !== null) {
        node.scrollIntoView({ block: "nearest" });
      }
      const bounds = element.getBoundingClientRect();
      const box = node.getBoundingClientRect();
      const owner = node.matches('[data-control="seek_bar"]') ? node.closest(".seekbar") : node;
      const hit = shadow.elementFromPoint(box.x + box.width / 2, box.y + box.height / 2);
      return {
        label: label(node),
        name: (node.getAttribute("aria-label") ?? node.textContent).trim(),
        width: box.width,
        height: box.height,
        inside: box.left >= bounds.left - 0.5 && box.right <= bounds.right + 0.5
          && box.top >= bounds.top - 0.5 && box.bottom <= bounds.bottom + 0.5,
        reachable: hit !== null && owner.contains(hit),
      };
    });
    return { minimum, targets };
  }, selector);
}

function assertTargets({ minimum, targets }, density, where) {
  assert.ok(minimum >= targetRanges[density].minimum, `${where}: target.minimum is ${minimum}`);
  assert.ok(targets.length > 0, `${where}: has targets`);
  assert.deepEqual(targets.filter((target) => target.name === "").map((target) => target.label), [],
    `${where}: unnamed controls`);
  assert.deepEqual(targets.filter((target) => target.width < minimum - 0.5 || target.height < minimum - 0.5)
    .map((target) => `${target.label} ${target.width}x${target.height}`), [], `${where}: targets under ${minimum}`);
  assert.deepEqual(targets.filter((target) => !target.inside).map((target) => target.label), [],
    `${where}: controls outside the player`);
  assert.deepEqual(targets.filter((target) => !target.reachable).map((target) => target.label), [],
    `${where}: covered controls`);
}

async function openSettings(tab, where) {
  await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector('[data-control="settings"]').click());
  await tab.waitForFunction(() => [...globalThis.fixture.element.shadowRoot.querySelectorAll('.menu [role^="menuitem"]')]
    .some((node) => node.getClientRects().length > 0), null, { timeout: 5000 })
    .catch((error) => assert.fail(`${where}: the settings menu did not open: ${error.message}`));
}

async function forEachSubmenu(tab, where, body) {
  const submenus = await tab.evaluate(() => [...globalThis.fixture.element.shadowRoot
    .querySelectorAll('.menu [aria-haspopup="menu"]')].map((node) => node.dataset.index));
  assert.ok(submenus.length > 0, `${where}: the settings menu has submenus`);
  for (const index of submenus) {
    await tab.evaluate((wanted) => globalThis.fixture.element.shadowRoot
      .querySelector(`.menu [data-index="${wanted}"]`).click(), index);
    await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".menu .menu-back") !== null,
      null, { timeout: 5000 });
    await body(index);
    await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector(".menu .menu-back").click());
    await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".menu .menu-back") === null,
      null, { timeout: 5000 });
  }
}

async function openStats(tab) {
  await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector('[data-chrome="stats"]').click());
  await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".stats").getClientRects().length > 0,
    null, { timeout: 5000 });
}

async function enterPseudoFullscreen(tab) {
  await tab.evaluate(() => {
    globalThis.fixture.player.setSetting("ui.fullscreen.mode", "pseudo");
    return globalThis.fixture.element.requestFullscreen();
  });
  await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".frame").matches(":modal"),
    null, { timeout: 5000 });
}

async function leaveFullscreen(tab) {
  await tab.evaluate(() => globalThis.fixture.element.exitFullscreen());
  await tab.waitForFunction(() => !globalThis.fixture.element.shadowRoot.querySelector(".frame").open,
    null, { timeout: 5000 });
}

async function failToLoad(tab) {
  await tab.evaluate(() => {
    globalThis.fixture.player.src = `${location.origin}/media/missing.m3u8`;
  });
  await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".error").getClientRects().length > 0,
    null, { timeout: 15000 });
}

async function assertNoViolations(tab, where) {
  assert.deepEqual(await axeViolations(tab), [], where);
}

async function axeViolations(tab) {
  return tab.evaluate(async () => {
    const frame = globalThis.fixture.element.shadowRoot.querySelector(".frame");
    const accepted = (rule, node) => rule === "aria-allowed-role" && node.element === frame
      && frame.getAttribute("role") === "presentation";
    const { violations } = await globalThis.axe.run(document, { resultTypes: ["violations"], elementRef: true });
    return violations.flatMap((violation) => {
      const nodes = violation.nodes.filter((node) => !accepted(violation.id, node));
      return nodes.length === 0 ? []
        : [`${violation.id} (${violation.impact}): ${nodes.map((node) => node.target.join(" ")).join(", ")}`];
    });
  });
}

function enabledControls(tab) {
  return tab.evaluate(() => [...globalThis.fixture.element.shadowRoot.querySelectorAll("[data-control]")]
    .filter((node) => !node.disabled && node.getClientRects().length > 0
      && getComputedStyle(node).visibility === "visible")
    .map((node) => node.dataset.control)
    .sort());
}

function settled(tab) {
  return tab.evaluate(() => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(() => done()))));
}

function focusNode(tab, name) {
  return tab.evaluate((wanted) => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const node = shadow.querySelector(`[data-control="${wanted}"]`) ?? shadow.querySelector(`button[aria-label="${wanted}"]`);
    node.focus();
  }, name);
}

function focused(tab) {
  return tab.evaluate(() => {
    const node = globalThis.fixture.element.shadowRoot.activeElement;
    const style = node === null ? null : getComputedStyle(node);
    return {
      control: node?.dataset.control ?? null,
      node: node?.dataset.control ?? node?.getAttribute("aria-label") ?? null,
      ringed: style !== null && style.outlineStyle !== "none" && Number.parseFloat(style.outlineWidth) > 0,
    };
  });
}

async function reachedByTab(tab, expected) {
  await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector('[part="root"]').focus());
  const reached = new Set();
  const unringed = new Set();
  for (let step = 0; step < expected.length * 2 + 4; step += 1) {
    await tab.keyboard.press("Tab");
    const { control, ringed } = await focused(tab);
    if (control !== null) {
      reached.add(control);
      if (!ringed) {
        unringed.add(control);
      }
    }
  }
  return { reached: [...reached].sort(), unringed: [...unringed] };
}

async function reachedByArrows(tab) {
  const queue = ["play_pause"];
  const seen = new Set(queue);
  const controls = new Set(queue);
  while (queue.length > 0) {
    const from = queue.shift();
    for (const key of ["ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight"]) {
      await focusNode(tab, from);
      await settled(tab);
      await tab.keyboard.press(key);
      await settled(tab);
      const { node, control } = await focused(tab);
      if (node !== null && !seen.has(node)) {
        seen.add(node);
        queue.push(node);
        if (control !== null) {
          controls.add(control);
        }
      }
    }
  }
  return [...controls].sort();
}

for (const theme of officialThemes) {
  for (const variant of variants(theme)) {
    const where = `${theme.name} ${variant.layout} layout on a ${variant.screen}`;

    test(`${where}: controls are named, large enough and reachable`, { skip }, async () => {
      await withPlayer(variant, "dark", async (tab) => {
        assertTargets(await inspectTargets(tab, "[data-control]"), variant.density, where);

        const expected = await enabledControls(tab);
        assert.ok(expected.includes("play_pause") && expected.includes("settings"), `${where}: ${expected}`);
        const byTab = await reachedByTab(tab, expected);
        assert.deepEqual(byTab.reached, expected, `${where}: Tab order`);
        assert.deepEqual(byTab.unringed, [], `${where}: focus indicator`);
        if (variant.name === "tv") {
          assert.deepEqual(await reachedByArrows(tab), expected, `${where}: D-pad reach`);
        }

        await openSettings(tab, where);
        assertTargets(await inspectTargets(tab, '.menu [role^="menuitem"]'), variant.density, `${where} menu`);
        await forEachSubmenu(tab, where, async (index) => {
          assertTargets(await inspectTargets(tab, '.menu [role^="menuitem"], .menu .menu-back'), variant.density,
            `${where} submenu ${index}`);
        });
      });
    });

    for (const scheme of ["dark", "light"]) {
      test(`${where}: axe finds no violation in the ${scheme} scheme`, { skip }, async () => {
        await withPlayer(variant, scheme, async (tab) => {
          await assertNoViolations(tab, where);
          await openSettings(tab, where);
          await assertNoViolations(tab, `${where} menu`);
          await forEachSubmenu(tab, where, (index) => assertNoViolations(tab, `${where} submenu ${index}`));
        });
      });

      test(`${where}: axe finds no violation in other player states in the ${scheme} scheme`, { skip }, async () => {
        await withPlayer(variant, scheme, async (tab) => {
          await openStats(tab);
          await assertNoViolations(tab, `${where} statistics`);
          await enterPseudoFullscreen(tab);
          await assertNoViolations(tab, `${where} pseudo-fullscreen`);
          await leaveFullscreen(tab);
          await assertNoViolations(tab, `${where} after pseudo-fullscreen`);
          await failToLoad(tab);
          await assertNoViolations(tab, `${where} load error`);
        });
      });
    }
  }
}
