import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import { extname, resolve, sep } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { decodePng } from "./png-pixels.mjs";

const playwright = process.env.LUX_PLAYWRIGHT_PATH
  ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
  : await import("playwright");

const repositoryRoot = resolve(fileURLToPath(new URL("../../..", import.meta.url)));
const bindingsDirectory = resolve(repositoryRoot, process.env.LUX_WASM_BINDINGS_DIR ?? "build/wasm-release/web");
const skip = process.env.LUX_TEST_WASM_BINDINGS !== "1" && "needs the wasm-release module; set LUX_TEST_WASM_BINDINGS=1";

const types = new Map([[".mjs", "text/javascript"], [".css", "text/css"], [".svg", "image/svg+xml"], [".wasm", "application/wasm"]]);
const routes = [
  ["/web/", resolve(repositoryRoot, "web")],
  ["/engine/", bindingsDirectory],
  ["/scripts/", resolve(repositoryRoot, "tools/site/scripts")],
];
const designTokens = resolve(repositoryRoot, "antumbra/generated/design-tokens.css");
const contentSecurityPolicy = "default-src 'self'; style-src 'self'; img-src 'self'; script-src 'self' 'wasm-unsafe-eval'";

const fontFile = resolve(repositoryRoot, "antumbra/desktop_ui/fonts/Inter-Regular.ttf");
const fontlessPolicy = "default-src 'none'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; img-src 'self'; connect-src 'self'";

const CLASSIC = "cat.lux.theme.classic";
const INLINE = "cat.lux.theme.inline";
const EDGE = "cat.lux.theme.edge";

let browser;
let server;
let origin;

function page(body) {
  return `<!doctype html><html lang="en"><head><meta name="viewport" content="width=device-width, initial-scale=1"><title>theme</title>${body}</head><body><lux-player controls></lux-player></body></html>`;
}

before(async () => {
  if (skip) {
    return;
  }
  server = createServer(async (request, response) => {
    const path = decodeURIComponent(new URL(request.url, "http://localhost").pathname);
    if (path === "/" || path === "/strict" || path === "/fontless") {
      const headers = { "content-type": "text/html" };
      if (path === "/strict") {
        headers["content-security-policy"] = contentSecurityPolicy;
      } else if (path === "/fontless") {
        headers["content-security-policy"] = fontlessPolicy;
      }
      response.writeHead(200, headers).end(page("<link rel=\"icon\" href=\"/web/generated/icons/play.svg\">"));
      return;
    }
    if (path === "/design-tokens.css") {
      response.writeHead(200, { "content-type": "text/css" }).end(await readFile(designTokens));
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

async function withPlayer(options, body) {
  const { path = "/", settings = {}, context: contextOptions = {}, emulate = null, attributes = {},
    size = { width: 800, height: 450 }, playback = null, font = null, discreteFontTransition = true } = options;
  const context = await browser.newContext({ colorScheme: "dark", viewport: { width: 1000, height: 700 }, ...contextOptions });
  try {
    const tab = await context.newPage();
    if (emulate !== null) {
      const session = await context.newCDPSession(tab);
      await session.send("Emulation.setEmulatedMedia", { features: emulate });
    }
    const problems = [];
    tab.on("pageerror", (error) => problems.push(String(error)));
    if (!discreteFontTransition) {
      await tab.addInitScript(() => {
        const supports = CSS.supports.bind(CSS);
        CSS.supports = (...args) => args[0] === "transition-behavior" ? false : supports(...args);
      });
    }
    await tab.addInitScript(() => {
      globalThis.violations = [];
      document.addEventListener("securitypolicyviolation", (event) => {
        globalThis.violations.push(`${event.violatedDirective} ${event.blockedURI}`);
      });
    });
    await tab.goto(`${origin}${path}`);
    await tab.evaluate(async ({ values, hostAttributes, hostSize, shared, bundled }) => {
      const { defineLuxPlayer } = await import("/web/lux_player_element.mjs");
      const { LuxPlayer } = await import("/web/lux.mjs");
      const { default: create } = await import("/engine/lux_web_bindings.mjs");
      const module = await create();
      const element = document.querySelector("lux-player");
      element.style.display = "block";
      element.style.width = `${hostSize.width}px`;
      element.style.height = `${hostSize.height}px`;
      for (const [name, value] of Object.entries(hostAttributes)) {
        element.setAttribute(name, value);
      }
      defineLuxPlayer();
      const errors = [];
      element.addEventListener("uierror", (event) => errors.push(String(event.detail.error)));
      if (bundled !== null) {
        const create = element.uiFactory;
        element.uiFactory = (target, uiOptions) => {
          const ui = create(target, uiOptions);
          const read = ui.section.bind(ui);
          ui.section = (name) => {
            const section = read(name);
            if (name === "theme_fonts") {
              return { fonts: { ui: { family: "Bundled", faces: [{ data: bundled, style: "normal", weight: [400, 400] }] } } };
            }
            if (name !== "theme_tokens") {
              return section;
            }
            const tokens = structuredClone(section);
            tokens.tokens["typography.font_family.ui"].value = ["ui", "inherit", "system"];
            return tokens;
          };
          return ui;
        };
      }
      const player = LuxPlayer.create(module, { video: element.videoElement });
      for (const [key, value] of Object.entries(values)) {
        player.setSetting(key, value);
      }
      if (shared === null) {
        element.player = player;
      } else {
        const { LuxUi } = await import("/web/lux_ui.mjs");
        const { FakeMediaPlayer } = await import("/scripts/fake-media-player.mjs");
        const { FakeLuxUi, defaultSections } = await import("/scripts/fake-ui.mjs");
        const microseconds = (seconds) => seconds * 1_000_000;
        const sections = defaultSections({
          layout: shared.layout, duration: microseconds(shared.duration), position: microseconds(shared.position),
          fraction: shared.position / shared.duration, elapsed: shared.position, total: shared.duration,
        });
        const fixedNames = ["controls", "menu", "seek_bar", "focus", "announcements", "modes"];
        class SharedStateUi extends FakeLuxUi {
          constructor(media, uiOptions) {
            super(media, uiOptions, sections);
            this.engineUi = LuxUi.create(player, uiOptions);
            this.engineUi.addEventListener("frame", (event) => {
              this.dispatchEvent(new CustomEvent("frame", { detail: event.detail }));
            });
          }

          takeFrame() {
            const fixed = super.takeFrame();
            const themed = this.engineUi.takeFrame();
            return { ...themed, changed: themed.changed | fixed.changed };
          }

          section(name) {
            return fixedNames.includes(name) ? super.section(name) : this.engineUi.section(name);
          }

          reportContexts(contexts) {
            this.engineUi.reportContexts(contexts);
          }

          reportGamut(gamut) {
            this.engineUi.reportGamut(gamut);
          }

          dispose() {
            this.engineUi.dispose();
            super.dispose();
          }
        }
        const media = new FakeMediaPlayer();
        media.getSetting = (key) => player.getSetting(key);
        media.duration = shared.duration;
        media.currentTime = shared.position;
        element.uiFactory = (source, uiOptions) => new SharedStateUi(source, uiOptions);
        element.player = media;
      }
      globalThis.fixture = { element, player, errors };
    }, { values: settings, hostAttributes: attributes, hostSize: size, shared: playback, bundled: font });
    await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".region") !== null);
    await body(tab);
    assert.deepEqual(await tab.evaluate(() => globalThis.fixture.errors), []);
    assert.deepEqual(await tab.evaluate(() => globalThis.violations), []);
    assert.deepEqual(problems, []);
  } finally {
    await context.close();
  }
}

function layoutSnapshot(tab) {
  return tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const controls = (node) => [...node.querySelectorAll("[data-control]")]
      .filter((control) => !control.hidden)
      .map((control) => control.dataset.control);
    const describe = (item) => {
      const grows = item.classList.contains("grow") ? "*" : "";
      if (item.classList.contains("progress")) {
        return `progress${grows}(${controls(item).join(" ")})`;
      }
      if (item.dataset.slot !== undefined) {
        return `${item.dataset.slot}${grows}(${controls(item).join(" ")})`;
      }
      if (item.classList.contains("custom")) {
        return "chrome";
      }
      if (item.dataset.control !== undefined) {
        return item.dataset.control;
      }
      return `${item.getAttribute("part") ?? item.className.split(" ")[0]}${grows}`;
    };
    return Object.fromEntries([...shadow.querySelectorAll(".region")].map((region) => [
      region.dataset.region,
      [...region.querySelectorAll(":scope > .row")].map((row) => [...row.children].filter((item) => !item.hidden).map(describe)),
    ]));
  });
}

const layouts = [
  {
    name: "classic two_row",
    settings: {},
    expected: {
      bottom: [
        ["progress*(seek_bar)"],
        ["leading(play_pause mute volume)", "time", "spacer*", "chrome", "trailing(settings fullscreen)"],
      ],
    },
  },
  {
    name: "classic two_row_tv",
    settings: { "ui.spatial_navigation": "on" },
    expected: {
      top: [["title"]],
      bottom: [
        ["progress*(seek_bar)"],
        ["leading(play_pause)", "time", "spacer*", "chrome", "trailing(settings mute volume fullscreen)"],
      ],
    },
  },
  {
    name: "inline",
    settings: { "ui.theme.id": INLINE },
    expected: {
      bottom: [
        ["leading(play_pause mute volume)", "time", "progress*(seek_bar)", "time time-secondary", "chrome",
          "trailing(settings fullscreen)"],
      ],
    },
  },
  {
    name: "edge",
    settings: { "ui.theme.id": EDGE },
    expected: {
      bottom: [["leading(play_pause mute volume)", "spacer*", "time time-secondary", "chrome", "trailing(settings fullscreen)"]],
      edge: [["progress*(seek_bar)"]],
    },
  },
  {
    name: "edge hybrid",
    settings: { "ui.theme.id": EDGE, "ui.layout.mobile": "hybrid" },
    context: { hasTouch: true, isMobile: true, viewport: { width: 900, height: 700 } },
    expected: {
      top: [["title", "spacer*", "top_trailing(settings volume)"]],
      centre: [["centre(play_pause)"]],
      bottom: [["leading()", "spacer*", "time time-secondary", "chrome", "trailing(mute fullscreen)"]],
      edge: [["progress*(seek_bar)"]],
    },
  },
];

for (const layout of layouts) {
  test(`draws the rows of the ${layout.name} layout`, { skip }, async () => {
    await withPlayer(layout, async (tab) => {
      assert.deepEqual(await layoutSnapshot(tab), layout.expected);
    });
  });
}

test("centres the centre region of the hybrid layout", { skip }, async () => {
  await withPlayer(layouts.find((layout) => layout.name === "edge hybrid"), async (tab) => {
    const offset = await tab.evaluate(() => {
      const element = globalThis.fixture.element;
      const bounds = element.getBoundingClientRect();
      const button = element.shadowRoot.querySelector('[data-region="centre"] [data-control="play_pause"]')
        .getBoundingClientRect();
      return Math.abs((button.left + button.right) / 2 - (bounds.left + bounds.right) / 2);
    });
    assert.ok(offset < 1, `play is ${offset}px from the middle`);
  });
});

function computedProperties(tab, names) {
  return tab.evaluate((wanted) => {
    const style = getComputedStyle(globalThis.fixture.element);
    return wanted.map((name) => style.getPropertyValue(name).trim());
  }, names);
}

test("gives the default theme the colours of the generated design tokens", { skip }, async () => {
  const css = await readFile(designTokens, "utf8");
  const declared = [...new Set([...css.matchAll(/(--lux-(?:color|player)-[a-z0-9-]+):/g)].map((match) => match[1]))];
  await withPlayer({}, async (tab) => {
    const compared = await tab.evaluate(async (names) => {
      const element = globalThis.fixture.element;
      const themed = getComputedStyle(element);
      const published = names.map((name) => [name, themed.getPropertyValue(name).trim()])
        .filter(([, value]) => value.startsWith("rgb("));
      const link = document.createElement("link");
      link.rel = "stylesheet";
      link.href = "/design-tokens.css";
      const loaded = new Promise((resolveLoad) => link.addEventListener("load", resolveLoad));
      document.head.append(link);
      await loaded;
      const probe = document.createElement("span");
      document.body.append(probe);
      const surface = document.createElement("canvas").getContext("2d", { willReadFrequently: true });
      const paint = (value) => {
        probe.style.color = value;
        surface.clearRect(0, 0, 1, 1);
        surface.fillStyle = getComputedStyle(probe).color;
        surface.fillRect(0, 0, 1, 1);
        return [...surface.getImageData(0, 0, 1, 1).data];
      };
      return published.map(([name, value]) => ({ name, generated: paint(`var(${name})`), themed: paint(value) }));
    }, declared);
    assert.ok(compared.length > 20, `compared ${compared.length} colours`);
    assert.ok(compared.some(({ name }) => name === "--lux-player-seekbar-played"));
    assert.deepEqual(compared.filter(({ generated, themed }) =>
      generated.some((channel, index) => Math.abs(channel - themed[index]) > 1)), []);
  });
});

test("draws theme icons as SVG elements", { skip }, async () => {
  await withPlayer({}, async (tab) => {
    const icon = await tab.evaluate(() => {
      const node = globalThis.fixture.element.shadowRoot.querySelector('[data-control="play_pause"] .icon');
      return {
        drawn: node.hasAttribute("data-drawn"),
        namespace: node.firstElementChild?.namespaceURI,
        paths: node.querySelectorAll("path").length,
        width: node.firstElementChild?.getBoundingClientRect().width,
      };
    });
    assert.equal(icon.drawn, true);
    assert.equal(icon.namespace, "http://www.w3.org/2000/svg");
    assert.ok(icon.paths > 0);
    assert.ok(icon.width > 0);
  });
});

test("draws a surface's decoration along the top of its region", { skip }, async () => {
  const decorations = (tab) => tab.evaluate(() => [...globalThis.fixture.element.shadowRoot.querySelectorAll(".decoration")]
    .map((node) => {
      const region = node.parentElement.getBoundingClientRect();
      const picture = node.firstElementChild.getBoundingClientRect();
      return {
        region: node.parentElement.dataset.region,
        spans: Math.round(picture.width) === Math.round(region.width),
        top: Math.round(picture.top - region.top),
        height: Math.round(picture.height),
      };
    }));
  await withPlayer({ settings: { "ui.theme.id": EDGE } }, async (tab) => {
    assert.deepEqual(await decorations(tab), [{ region: "bottom", spans: true, top: 0, height: 4 }]);
  });
  await withPlayer({}, async (tab) => {
    assert.deepEqual(await decorations(tab), []);
  });
});

test("renders every official theme under a strict content security policy", { skip }, async () => {
  for (const settings of [{}, { "ui.theme.id": INLINE }, { "ui.theme.id": EDGE }]) {
    await withPlayer({ path: "/strict", settings }, async (tab) => {
      assert.equal(await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector("style")), null);
      assert.ok((await computedProperties(tab, ["--lux-color-accent-played"]))[0].startsWith("rgb("));
    });
  }
});

test("emits Display P3 colours only for a Display P3 screen", { skip }, async () => {
  await withPlayer({ emulate: [{ name: "color-gamut", value: "p3" }] }, async (tab) => {
    await tab.waitForFunction(() => getComputedStyle(globalThis.fixture.element)
      .getPropertyValue("--lux-color-accent-played").trim().startsWith("color(display-p3 "));
  });
  await withPlayer({ emulate: [{ name: "color-gamut", value: "srgb" }] }, async (tab) => {
    assert.ok((await computedProperties(tab, ["--lux-color-accent-played"]))[0].startsWith("rgb("));
  });
});

test("lets a page style on the host outrank a theme token", { skip }, async () => {
  await withPlayer({}, async (tab) => {
    const accent = await tab.evaluate(() => {
      const sheet = new CSSStyleSheet();
      sheet.replaceSync("lux-player { --lux-player-seekbar-played: rgb(1, 2, 3); }");
      document.adoptedStyleSheets = [sheet];
      const element = globalThis.fixture.element;
      const played = element.shadowRoot.querySelector(".played");
      return {
        token: getComputedStyle(element).getPropertyValue("--lux-player-seekbar-played").trim(),
        painted: getComputedStyle(played).backgroundColor,
      };
    });
    assert.deepEqual(accent, { token: "rgb(1, 2, 3)", painted: "rgb(1, 2, 3)" });
  });
});

test("leaves the page's root tokens in charge with page-tokens", { skip }, async () => {
  await withPlayer({ attributes: { "page-tokens": "" } }, async (tab) => {
    const accent = await tab.evaluate(async () => {
      const link = document.createElement("link");
      link.rel = "stylesheet";
      link.href = "/design-tokens.css";
      const loaded = new Promise((resolveLoad) => link.addEventListener("load", resolveLoad));
      document.head.append(link);
      await loaded;
      document.documentElement.style.setProperty("--lux-color-accent-played", "rgb(4, 5, 6)");
      const element = globalThis.fixture.element;
      const read = () => getComputedStyle(element).getPropertyValue("--lux-color-accent-played").trim();
      const kept = read();
      element.removeAttribute("page-tokens");
      const themed = read();
      return { kept, themed: themed === kept };
    });
    assert.deepEqual(accent, { kept: "rgb(4, 5, 6)", themed: false });
  });
});

function drawnColours(tab) {
  return tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const properties = ["color", "backgroundColor", "borderTopColor", "outlineColor", "fill"];
    const paint = (node) => {
      const style = getComputedStyle(node);
      return properties.map((property) => style[property]).join(" | ");
    };
    const hosts = shadow.querySelectorAll(".controls, .region-host, .captions, .spinner, .ad-band, .stats, .rotate-hint");
    const over = [...hosts].flatMap((host) => [host, ...host.querySelectorAll("*")]);
    const tokens = getComputedStyle(shadow.querySelector(".captions"));
    const named = (node) => `${node.getAttribute("part") ?? node.getAttribute("class") ?? node.localName}: ${paint(node)}`;
    return {
      over: over.filter((node) => node.closest("[data-panel]") === null).map(named),
      panelText: [...shadow.querySelectorAll(".region[data-panel]")].map((node) => getComputedStyle(node).color),
      menuText: getComputedStyle(shadow.querySelector("[part=menu]")).color,
      captions: tokens.getPropertyValue("--lux-player-captions-text").trim(),
      focusRing: tokens.getPropertyValue("--lux-player-focus-ring").trim(),
      menu: paint(shadow.querySelector("[part=menu]")),
    };
  });
}

async function coloursIn(scheme, id, stylesheet) {
  let colours;
  await withPlayer({ settings: { "ui.theme.id": id }, context: { colorScheme: scheme, reducedMotion: "reduce" } }, async (tab) => {
    if (stylesheet) {
      await tab.evaluate(async () => {
        const link = document.createElement("link");
        link.rel = "stylesheet";
        link.href = "/design-tokens.css";
        const loaded = new Promise((resolveLoad) => link.addEventListener("load", resolveLoad));
        document.head.append(link);
        await loaded;
      });
    }
    colours = await drawnColours(tab);
  });
  return colours;
}

for (const id of ["cat.lux.theme.classic", INLINE, EDGE]) {
  for (const stylesheet of [false, true]) {
    test(`draws outside panels in the dark scheme of ${id} when the page is light, ${stylesheet ? "with" : "without"} the token style sheet`, { skip }, async () => {
      const dark = await coloursIn("dark", id, stylesheet);
      const light = await coloursIn("light", id, stylesheet);
      assert.ok(dark.over.length > 8, `only ${dark.over.length} nodes were read`);
      assert.deepEqual(light.over, dark.over);
      assert.equal(light.captions, dark.captions);
      assert.equal(light.focusRing, dark.focusRing);
      assert.notEqual(light.menu, dark.menu);
      assert.equal(light.panelText.length > 0, id === EDGE);
      for (const drawn of [dark, light]) {
        assert.deepEqual(drawn.panelText, drawn.panelText.map(() => drawn.menuText));
      }
    });
  }
}

test("follows a scheme change on the host", { skip }, async () => {
  await withPlayer({}, async (tab) => {
    const [dark] = await computedProperties(tab, ["--lux-color-surface-base"]);
    await tab.evaluate(() => globalThis.fixture.element.setAttribute("data-lux-scheme", "light"));
    await tab.waitForFunction((before) => getComputedStyle(globalThis.fixture.element)
      .getPropertyValue("--lux-color-surface-base").trim() !== before, dark);
  });
});

test("goes back to the built-in structure when the player is removed", { skip }, async () => {
  await withPlayer({ settings: { "ui.theme.id": EDGE } }, async (tab) => {
    const state = await tab.evaluate(() => {
      const element = globalThis.fixture.element;
      element.player = null;
      const shadow = element.shadowRoot;
      return {
        regions: shadow.querySelectorAll(".region").length,
        bar: shadow.querySelectorAll(".controls > .bar").length,
        accent: getComputedStyle(element).getPropertyValue("--lux-color-accent-played").trim(),
      };
    });
    assert.deepEqual(state, { regions: 0, bar: 1, accent: "" });
  });
});

function fontState(tab) {
  return tab.evaluate(async () => {
    const element = globalThis.fixture.element;
    await document.fonts.ready;
    const shadow = element.shadowRoot;
    const family = (selector) => getComputedStyle(shadow.querySelector(selector)).fontFamily;
    return {
      faces: [...document.fonts].filter((face) => face.family.includes("lux-theme-font-")).map((face) => face.status),
      host: getComputedStyle(element).fontFamily,
      time: family(".time"),
      menu: family(".menu"),
      captions: family(".captions"),
      overlay: family(".overlay"),
    };
  });
}

async function timeFonts(tab) {
  const session = await tab.context().newCDPSession(tab);
  await session.send("DOM.enable");
  await session.send("CSS.enable");
  const { root } = await session.send("DOM.getDocument", { depth: -1, pierce: true });
  const pending = [root];
  while (pending.length > 0) {
    const node = pending.pop();
    const attributes = node.attributes ?? [];
    if (attributes[attributes.indexOf("part") + 1] === "time" && attributes.includes("part")) {
      const { fonts } = await session.send("CSS.getPlatformFontsForNode", { nodeId: node.nodeId });
      return fonts.map(({ isCustomFont }) => isCustomFont);
    }
    pending.push(...node.children ?? [], ...node.shadowRoots ?? []);
  }
  return [];
}

test("draws interface text in a bundled font under a policy with no font-src", { skip }, async () => {
  const font = (await readFile(fontFile)).toString("base64");
  await withPlayer({ path: "/fontless", font }, async (tab) => {
    const state = await fontState(tab);
    assert.deepEqual(state.faces, ["loaded"]);
    assert.match(state.time, /^"?lux-theme-font-[0-9a-z]+-\d+-0"?, /);
    assert.ok(state.time.endsWith(`, ${state.host}, system-ui`), state.time);
    assert.equal(state.menu, state.time);
    assert.equal(state.captions, state.host);
    assert.equal(state.overlay, state.host);
    assert.deepEqual(await timeFonts(tab), [true]);
  });
});

test("falls back to the page font when the browser cannot read a bundled font", { skip }, async () => {
  const font = Buffer.from("not a font").toString("base64");
  await withPlayer({ path: "/fontless", font }, async (tab) => {
    await tab.waitForFunction(() => ![...document.fonts].some((face) => face.family.includes("lux-theme-font-")));
    assert.deepEqual(await timeFonts(tab), [false]);
  });
});

test("follows the page font and releases its bundled font with the element", { skip }, async () => {
  const font = (await readFile(fontFile)).toString("base64");
  await withPlayer({ font }, async (tab) => {
    await tab.evaluate(() => {
      globalThis.fixture.element.style.fontFamily = "monospace";
    });
    await tab.waitForFunction(() => getComputedStyle(globalThis.fixture.element.shadowRoot.querySelector(".time"))
      .fontFamily.endsWith(", monospace, system-ui"));
    const counts = await tab.evaluate(() => {
      const element = globalThis.fixture.element;
      const count = () => [...document.fonts].filter((face) => face.family.includes("lux-theme-font-")).length;
      const parent = element.parentNode;
      const seen = [count()];
      element.remove();
      seen.push(count());
      parent.append(element);
      seen.push(count());
      element.player = null;
      seen.push(count());
      return seen;
    });
    assert.deepEqual(counts, [1, 0, 1, 0]);
  });
});

async function assertSameSizeFontChange(tab, changeAncestor = false) {
  const ending = (family) => tab.waitForFunction((expectedFamily) => {
    const element = globalThis.fixture.element;
    const host = getComputedStyle(element).fontFamily;
    const time = getComputedStyle(element.shadowRoot.querySelector(".time")).fontFamily;
    return host.includes(expectedFamily) && time.endsWith(`, ${host}, system-ui`);
  }, family);
  const probeSize = (family) => tab.evaluate(({ value, ancestor }) => {
    const element = globalThis.fixture.element;
    const target = ancestor ? element.parentElement : element;
    target.style.fontFamily = `serif, "${value}"`;
    const box = element.shadowRoot.querySelector(".inherited-probe").getBoundingClientRect();
    return [box.width, box.height];
  }, { value: family, ancestor: changeAncestor });
  const first = await probeSize("Lux Absent First");
  await ending("Lux Absent First");
  const second = await probeSize("Lux Absent Second");
  assert.deepEqual(second, first);
  await ending("Lux Absent Second");
}

test("follows a page font change that keeps the size of the probe", { skip }, async () => {
  const font = (await readFile(fontFile)).toString("base64");
  await withPlayer({ font }, assertSameSizeFontChange);
});

test("follows a same-size page font change without discrete transitions", { skip }, async () => {
  const font = (await readFile(fontFile)).toString("base64");
  await withPlayer({ font, discreteFontTransition: false }, async (tab) => {
    await tab.evaluate(() => {
      globalThis.fixture.element.shadowRoot.querySelector(".inherited-probe").style.transition = "none";
    });
    await assertSameSizeFontChange(tab, true);
    await assertSameSizeFontChange(tab);
  });
});

test("moves its bundled font into the document that adopts the element", { skip }, async () => {
  const font = (await readFile(fontFile)).toString("base64");
  await withPlayer({ font }, async (tab) => {
    const seen = await tab.evaluate(async () => {
      const element = globalThis.fixture.element;
      const count = (target) => [...target.fonts].filter((face) => face.family.includes("lux-theme-font-")).length;
      const counts = () => [count(document), count(frame.contentDocument)];
      const family = () => element.ownerDocument.defaultView
        .getComputedStyle(element.shadowRoot.querySelector(".time")).fontFamily;
      const parent = element.parentNode;
      const frame = document.createElement("iframe");
      parent.append(frame);
      const steps = [[...counts(), family()]];
      frame.contentDocument.body.append(element);
      await frame.contentDocument.fonts.ready;
      steps.push([...counts(), family()]);
      parent.append(element);
      await document.fonts.ready;
      steps.push([...counts(), family()]);
      frame.remove();
      return steps;
    });
    assert.deepEqual(seen.map(([outer, inner]) => [outer, inner]), [[1, 0], [0, 1], [1, 0]]);
    const names = seen.map(([, , family]) => /^"?(lux-theme-font-[0-9a-z]+-\d+-0)"?, /.exec(family)?.[1]);
    assert.equal(new Set(names).size, 3, JSON.stringify(seen));
    assert.ok(!names.includes(undefined), JSON.stringify(seen));
  });
});

test("leaves interface text alone for a theme with no bundled font", { skip }, async () => {
  await withPlayer({}, async (tab) => {
    const state = await fontState(tab);
    assert.deepEqual(state.faces, []);
    assert.equal(state.time, state.host);
    assert.equal(state.menu, state.host);
  });
});

const frames = [
  {
    name: "desktop", size: { width: 640, height: 360 }, density: "desktop", settings: {},
    context: { viewport: { width: 640, height: 360 } },
  },
  {
    name: "mobile", size: { width: 384, height: 216 }, density: "phone", settings: {},
    context: { hasTouch: true, isMobile: true, viewport: { width: 384, height: 216 } },
  },
  {
    name: "tv", size: { width: 960, height: 540 }, density: "tv", settings: { "ui.spatial_navigation": "on" },
    context: { viewport: { width: 960, height: 540 } },
  },
];

function inFrame(frame, theme, duration = 600) {
  return {
    settings: { "ui.theme.id": theme, ...frame.settings },
    context: frame.context,
    size: frame.size,
    attributes: { "data-lux-density": frame.density },
    playback: { layout: frame.name, duration, position: duration / 2 },
  };
}

function geometry(tab) {
  return tab.evaluate(async () => {
    const settle = () => new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done)));
    await settle();
    await settle();
    const element = globalThis.fixture.element;
    const shadow = element.shadowRoot;
    const host = element.getBoundingClientRect();
    const shown = [...shadow.querySelectorAll("button, input.volume, .time, .seekbar")]
      .filter((node) => node.getClientRects().length > 0 && node.getBoundingClientRect().width > 0
        && getComputedStyle(node).visibility !== "hidden")
      .map((node) => ({ name: node.dataset.control ?? node.dataset.chrome ?? node.className, box: node.getBoundingClientRect() }));
    const clipped = shown.filter(({ box }) => box.left < host.left - 0.5 || box.right > host.right + 0.5
      || box.top < host.top - 0.5 || box.bottom > host.bottom + 0.5).map(({ name }) => name);
    const overlaps = shown.flatMap((first, index) => shown.slice(index + 1)
      .filter((second) => Math.min(first.box.right, second.box.right) - Math.max(first.box.left, second.box.left) > 0.5
        && Math.min(first.box.bottom, second.box.bottom) - Math.max(first.box.top, second.box.top) > 0.5)
      .map((second) => `${first.name}+${second.name}`));
    const centre = (node) => {
      const box = node.getBoundingClientRect();
      return (box.top + box.bottom) / 2;
    };
    const seek = shadow.querySelector(".seekbar input");
    const seekBox = seek.getBoundingClientRect();
    const thumbCentre = (seekBox.top + Number.parseFloat(getComputedStyle(seek).paddingTop) + seekBox.bottom) / 2;
    return {
      clipped,
      overlaps,
      seekWidth: shadow.querySelector(".seekbar").getBoundingClientRect().width,
      thumbOffset: Math.abs(thumbCentre - centre(shadow.querySelector(".seekbar .track"))),
      thumbRoom: host.bottom - thumbCentre,
    };
  });
}

function drawnTheme(tab) {
  return tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const tokens = shadow.adoptedStyleSheets[1].cssRules[0].style;
    return {
      tokens: [...tokens].sort().map((name) => [name, tokens.getPropertyValue(name)]),
      regions: [...shadow.querySelectorAll(".region")].map((region) => [region.dataset.region, region.style.backgroundColor]),
      decorations: [...shadow.querySelectorAll(".decoration")].map((node) => node.parentElement.dataset.region),
      icons: [...shadow.querySelectorAll(".controls [data-control]:not([hidden]) [data-icon]")]
        .map((node) => [node.dataset.icon, node.innerHTML.replaceAll(/lux-icon-\d+-/g, "")]),
    };
  });
}

for (const theme of [CLASSIC, INLINE, EDGE]) {
  for (const frame of frames) {
    test(`keeps every ${frame.name} control of ${theme} usable`, { skip }, async () => {
      for (const duration of [600, 9000]) {
        await withPlayer(inFrame(frame, theme, duration), async (tab) => {
          const measured = await geometry(tab);
          assert.deepEqual({ clipped: measured.clipped, overlaps: measured.overlaps }, { clipped: [], overlaps: [] });
          assert.ok(measured.seekWidth >= 132, `the seek bar is ${measured.seekWidth}px wide`);
          assert.ok(measured.thumbOffset <= 0.5, `the thumb is ${measured.thumbOffset}px off its track`);
          assert.ok(measured.thumbRoom >= 8, `the thumb has ${measured.thumbRoom}px below its centre`);
        });
      }
    });
  }
}

function linkDesignTokens(tab) {
  return tab.evaluate(() => new Promise((loaded, failed) => {
    const link = document.createElement("link");
    link.rel = "stylesheet";
    link.href = "/design-tokens.css";
    link.addEventListener("load", () => loaded());
    link.addEventListener("error", () => failed(new Error("design-tokens.css did not load")));
    document.head.append(link);
  }));
}

function overVideoColours(tab) {
  return tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const root = shadow.querySelector(".root");
    root.focus({ focusVisible: true });
    const probes = ["seek-feedback", "spinner"].map((name) => {
      const probe = document.createElement("div");
      probe.className = name;
      probe.setAttribute("data-drawn", "");
      root.append(probe);
      return probe;
    });
    const styleOf = (node) => node === null ? null : getComputedStyle(node);
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = 1;
    const painter = canvas.getContext("2d", { willReadFrequently: true });
    const pixels = (value) => value === undefined ? null : value.match(/(?:rgba?|oklch|color)\([^)]*\)/g).map((colour) => {
      painter.clearRect(0, 0, 1, 1);
      painter.fillStyle = colour;
      painter.fillRect(0, 0, 1, 1);
      return painter.getImageData(0, 0, 1, 1).data.join(" ");
    });
    const colours = {
      seekFeedback: pixels(styleOf(probes[0]).color),
      spinner: pixels(styleOf(probes[1]).color),
      focusRing: pixels(styleOf(root).outlineColor),
      volume: pixels(styleOf(shadow.querySelector(".controls input.volume"))?.backgroundImage),
      topRegion: pixels(styleOf(shadow.querySelector(".region[data-region=\"top\"]"))?.color),
    };
    for (const probe of probes) {
      probe.remove();
    }
    return colours;
  });
}

for (const [frame, theme, part] of [[frames[0], CLASSIC, "volume"], [frames[1], EDGE, "topRegion"]]) {
  test(`draws over the video in the same ${frame.name} colours in both schemes`, { skip }, async () => {
    const drawn = {};
    for (const colorScheme of ["dark", "light"]) {
      const options = inFrame(frame, theme);
      await withPlayer({ ...options, context: { ...options.context, colorScheme } }, async (tab) => {
        await linkDesignTokens(tab);
        drawn[colorScheme] = await overVideoColours(tab);
      });
    }
    assert.notEqual(drawn.dark[part], null, `${frame.name} shows no ${part}`);
    assert.deepEqual(drawn.light, drawn.dark);
  });
}

function timeContrasts(tab) {
  return tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const canvas = document.createElement("canvas");
    canvas.width = canvas.height = 1;
    const painter = canvas.getContext("2d", { willReadFrequently: true });
    const stacked = (colours) => {
      painter.clearRect(0, 0, 1, 1);
      for (const colour of colours) {
        painter.fillStyle = colour;
        painter.fillRect(0, 0, 1, 1);
      }
      return Array.from(painter.getImageData(0, 0, 1, 1).data.slice(0, 3), (channel) => channel / 255);
    };
    const luminance = (rgb) => {
      const [red, green, blue] = rgb.map((value) => value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4);
      return red * 0.2126 + green * 0.7152 + blue * 0.0722;
    };
    return [...shadow.querySelectorAll(".time")].filter((time) => time.getClientRects().length > 0).map((time) => {
      const backgrounds = [];
      for (let node = time; node instanceof Element; node = node.parentElement) {
        const surfaces = node.querySelectorAll(":scope > .region-backdrop, :scope > .glass > .glass-tint");
        backgrounds.unshift(getComputedStyle(node).backgroundColor,
          ...[...surfaces].map((surface) => getComputedStyle(surface).backgroundColor));
      }
      return Math.min(...["#000000", "#ffffff"].map((picture) => {
        const under = [picture, ...backgrounds];
        const [text, behind] = [stacked([...under, getComputedStyle(time).color]), stacked(under)].map(luminance);
        return (Math.max(text, behind) + 0.05) / (Math.min(text, behind) + 0.05);
      }));
    });
  });
}

for (const theme of [CLASSIC, INLINE, EDGE]) {
  for (const colorScheme of ["dark", "light"]) {
    test(`keeps the time readable on the surfaces of ${theme} in the ${colorScheme} scheme`, { skip }, async () => {
      for (const frame of frames.slice(0, 2)) {
        const options = inFrame(frame, theme);
        await withPlayer({ ...options, context: { ...options.context, colorScheme } }, async (tab) => {
          await linkDesignTokens(tab);
          const ratios = await timeContrasts(tab);
          assert.ok(ratios.length > 0, `${frame.name} shows no time`);
          assert.ok(Math.min(...ratios) >= 4.5, `${frame.name} time is ${Math.min(...ratios).toFixed(2)}:1`);
        });
      }
    });
  }
}

test("folds the centre controls of a short player into the bottom row and restores them", { skip }, async () => {
  const [, mobile] = frames;
  await withPlayer(inFrame(mobile, EDGE), async (tab) => {
    const place = () => tab.evaluate(async () => {
      await new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done)));
      await new Promise((done) => requestAnimationFrame(() => requestAnimationFrame(done)));
      const shadow = globalThis.fixture.element.shadowRoot;
      const button = shadow.querySelector('[data-control="play_pause"]');
      return { region: button.closest(".region").dataset.region, focused: shadow.activeElement === button };
    });
    const resize = (width, height) => tab.evaluate((size) => {
      globalThis.fixture.element.style.width = `${size.width}px`;
      globalThis.fixture.element.style.height = `${size.height}px`;
    }, { width, height });
    await tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelector('[data-control="play_pause"]').focus());
    assert.deepEqual(await place(), { region: "bottom", focused: true });
    await tab.setViewportSize({ width: 800, height: 450 });
    await resize(800, 450);
    assert.deepEqual(await place(), { region: "centre", focused: true });
    await tab.setViewportSize({ width: 384, height: 216 });
    await resize(384, 216);
    assert.deepEqual(await place(), { region: "bottom", focused: true });
    await tab.evaluate(() => {
      const style = document.createElement("style");
      style.textContent = '.region[data-region="bottom"] [data-control="play_pause"] { flex: 0 0 100%; }';
      globalThis.fixture.element.shadowRoot.append(style);
    });
    const heights = [240, 256, 272, 288, 304, 320, 336, 352, 368, 384];
    const growing = new Map();
    for (const height of heights) {
      await resize(384, height);
      growing.set(height, await place());
    }
    assert.deepEqual(growing.get(heights.at(-1)), { region: "centre", focused: true });
    for (const height of heights.toReversed()) {
      await resize(384, height);
      assert.deepEqual(await place(), growing.get(height), `at ${height}px`);
    }
  });
});

test("moves the progress bar to its own row when the other controls leave it no room", { skip }, async () => {
  const [desktop] = frames;
  const narrow = {
    ...inFrame(desktop, INLINE),
    size: { width: 480, height: 270 },
    context: { viewport: { width: 480, height: 270 } },
  };
  await withPlayer(narrow, async (tab) => {
    const measured = await geometry(tab);
    assert.deepEqual({ clipped: measured.clipped, overlaps: measured.overlaps }, { clipped: [], overlaps: [] });
    assert.equal(measured.seekWidth, 448);
    const above = await tab.evaluate(() => {
      const shadow = globalThis.fixture.element.shadowRoot;
      return shadow.querySelector(".seekbar").getBoundingClientRect().bottom
        <= shadow.querySelector('[data-control="play_pause"]').getBoundingClientRect().top;
    });
    assert.ok(above);
  });
});

test("follows a live theme switch while idle without rebuilding the controls", { skip }, async () => {
  const choose = (id, options = []) => ({ "ui.theme.id": id, "ui.theme.options": options });
  const sequence = [
    choose(CLASSIC), choose(INLINE), choose(EDGE), choose(CLASSIC), choose(EDGE), choose(INLINE), choose(CLASSIC),
    choose(EDGE, ["accent=amber"]), choose(EDGE), choose(EDGE, ["accent=amber"]), choose(CLASSIC),
  ];
  const fresh = new Map();
  for (const settings of sequence) {
    const key = JSON.stringify(settings);
    if (!fresh.has(key)) {
      await withPlayer({ settings }, async (tab) => {
        fresh.set(key, { layout: await layoutSnapshot(tab), drawn: await drawnTheme(tab) });
      });
    }
  }
  const newlyDrawn = (settings) => fresh.get(JSON.stringify(settings));
  assert.notDeepEqual(newlyDrawn(choose(CLASSIC)).layout, newlyDrawn(choose(EDGE)).layout);
  assert.notDeepEqual(newlyDrawn(choose(EDGE)).drawn.tokens, newlyDrawn(choose(EDGE, ["accent=amber"])).drawn.tokens);
  await withPlayer({ settings: sequence[0] }, async (tab) => {
    await tab.evaluate(() => {
      const { element, player } = globalThis.fixture;
      globalThis.kept = { ui: player.ui, play: element.shadowRoot.querySelector('[data-control="play_pause"]') };
    });
    for (const settings of sequence.slice(1)) {
      await tab.evaluate((values) => {
        for (const [key, value] of Object.entries(values)) {
          globalThis.fixture.player.setSetting(key, value);
        }
      }, settings);
      await tab.evaluate(() => new Promise((settled) => requestAnimationFrame(
        () => requestAnimationFrame(() => settled()))));
      assert.deepEqual({ layout: await layoutSnapshot(tab), drawn: await drawnTheme(tab) }, newlyDrawn(settings),
        JSON.stringify(settings));
    }
    assert.deepEqual(await tab.evaluate(() => {
      const { element, player } = globalThis.fixture;
      return {
        ui: player.ui === globalThis.kept.ui,
        play: element.shadowRoot.querySelector('[data-control="play_pause"]') === globalThis.kept.play,
      };
    }), { ui: true, play: true });
  });
});

test("applies 400 theme properties within the switch budget", { skip }, async (t) => {
  const budget = process.env.LUX_THEME_SWITCH_STRICT === "1" ? 1 : 8;
  await withPlayer({}, async (tab) => {
    const measured = await tab.evaluate(async () => {
      const { element, player } = globalThis.fixture;
      const { LuxUiThemeSection } = await import("/web/lux_ui.mjs");
      const shadow = element.shadowRoot;
      const names = Array.from({ length: 400 }, (_, index) => `budget.colour_${index}`);
      const themes = [0, 1].map((variant) => ({
        tokens: Object.fromEntries(names.map((name, index) => [name, {
          type: "color",
          value: { space: "srgb", red: (index % 100) / 100, green: variant, blue: 0.5, alpha: 1 },
        }])),
      }));
      const probes = Array.from({ length: 200 }, (_, index) => {
        const probe = document.createElement("span");
        probe.style.color = `var(--lux-budget-colour_${index})`;
        shadow.append(probe);
        return probe;
      });
      const ui = player.ui;
      const section = ui.section.bind(ui);
      let variant = 0;
      ui.section = (name) => (name === "theme_tokens" ? themes[variant] : section(name));
      const frame = { changed: 1 << LuxUiThemeSection.THEME_TOKENS };
      const apply = () => {
        variant = 1 - variant;
        ui.dispatchEvent(new CustomEvent("frame", { detail: frame }));
        return probes.map((probe) => getComputedStyle(probe).color);
      };
      apply();
      const switches = 50;
      const startedAt = performance.now();
      for (let index = 0; index < switches; index += 1) {
        apply();
      }
      const milliseconds = (performance.now() - startedAt) / switches;
      const colours = [apply()[1], apply()[1]];
      ui.section = section;
      return { milliseconds, colours };
    });
    assert.notEqual(measured.colours[0], measured.colours[1]);
    t.diagnostic(`${measured.milliseconds.toFixed(3)} ms a switch of 400 properties and 200 elements`);
    assert.ok(measured.milliseconds <= budget, `${measured.milliseconds} ms is over ${budget} ms`);
  });
});

const GLASS = { "ui.theme.id": EDGE, "ui.surface.glass.enabled": true };

function dockState(tab) {
  return tab.evaluate(() => {
    const region = globalThis.fixture.element.shadowRoot.querySelector(".region[data-region=\"bottom\"]");
    const layer = region.querySelector(":scope > .glass");
    return {
      glass: region.hasAttribute("data-glass"),
      filter: layer === null ? null : getComputedStyle(layer).backdropFilter,
      layers: layer === null ? [] : [...layer.children].map((child) => child.className),
      background: getComputedStyle(region).backgroundColor,
    };
  });
}

async function assertSolidDock(tab, message) {
  await tab.waitForFunction(() => !globalThis.fixture.element.shadowRoot.querySelector(".glass"));
  const state = await dockState(tab);
  assert.equal(state.glass, false, message);
  assert.notEqual(state.background, "rgba(0, 0, 0, 0)", message);
}

async function assertGlassDock(tab, message) {
  await tab.waitForFunction(() => globalThis.fixture.element.shadowRoot.querySelector(".glass") !== null);
  assert.deepEqual(await dockState(tab), {
    glass: true,
    filter: "blur(24px) saturate(1.6)",
    layers: ["glass-noise", "glass-tint"],
    background: "rgba(0, 0, 0, 0)",
  }, message);
}

async function stripeContrast(tab) {
  const row = await tab.evaluate(() => {
    const shadow = globalThis.fixture.element.shadowRoot;
    const region = shadow.querySelector(".region[data-region=\"bottom\"]").getBoundingClientRect();
    return { x: region.left + region.width / 4, y: region.top + 8, width: region.width / 2 };
  });
  const image = decodePng(await tab.screenshot({
    scale: "css", caret: "initial", clip: { x: row.x, y: row.y, width: row.width, height: 1 },
  }));
  const reds = Array.from({ length: image.width }, (_, x) => image.pixel(x, 0)[0]);
  return Math.max(...reds) - Math.min(...reds);
}

function stripeVideo(tab) {
  return tab.evaluate(() => {
    const canvas = globalThis.fixture.element.canvasElement;
    canvas.hidden = false;
    canvas.width = 800;
    canvas.height = 450;
    const painter = canvas.getContext("2d");
    for (let x = 0; x < 800; x += 20) {
      painter.fillStyle = "#fff";
      painter.fillRect(x, 0, 10, 450);
      painter.fillStyle = "#000";
      painter.fillRect(x + 10, 0, 10, 450);
    }
  });
}

test("blurs the picture behind a glass surface", { skip }, async () => {
  await withPlayer({ path: "/strict", settings: GLASS }, async (tab) => {
    await assertGlassDock(tab, "edge");
    await stripeVideo(tab);
    await tab.evaluate(() => {
      globalThis.fixture.element.shadowRoot.querySelector(".glass-tint").style.setProperty("background-color",
        "transparent");
    });
    const blurred = await stripeContrast(tab);
    await tab.evaluate(() => {
      globalThis.fixture.element.shadowRoot.querySelector(".glass").style.setProperty("backdrop-filter", "none");
    });
    const sharp = await stripeContrast(tab);
    assert.ok(sharp > 200, `stripes behind the dock: ${sharp}`);
    assert.ok(blurred < sharp / 4, `the backdrop filter leaves ${blurred} of ${sharp}`);
    await tab.evaluate(() => globalThis.fixture.element.setAttribute("data-lux-contrast", "high"));
    await assertSolidDock(tab, "high contrast");
    assert.equal(await stripeContrast(tab), 0);
  });
});

test("draws no glass for a theme without a glass surface or with page tokens", { skip }, async () => {
  const layers = (tab) => tab.evaluate(() => globalThis.fixture.element.shadowRoot.querySelectorAll(".glass").length);
  await withPlayer({ settings: { "ui.surface.glass.enabled": true } }, async (tab) => {
    assert.equal(await layers(tab), 0);
  });
  await withPlayer({ settings: GLASS, attributes: { "page-tokens": "" } }, async (tab) => {
    assert.equal(await layers(tab), 0);
  });
});

test("follows a change of the glass setting at the next update", { skip }, async () => {
  await withPlayer({ settings: GLASS }, async (tab) => {
    await assertGlassDock(tab, "before");
    await tab.evaluate(() => {
      globalThis.fixture.player.setSetting("ui.surface.glass.enabled", false);
      globalThis.fixture.element.setAttribute("poster", "");
    });
    await assertSolidDock(tab, "turned off");
  });
});

test("keeps glass solid while the setting or the low-memory profile asks", { skip }, async () => {
  for (const settings of [{ "ui.surface.glass.enabled": false }, { "perf.profile": "low_memory" }]) {
    await withPlayer({ settings: { ...GLASS, ...settings } }, async (tab) => {
      await assertSolidDock(tab, JSON.stringify(settings));
    });
  }
});

test("switches glass to solid for reduced transparency and back", { skip }, async () => {
  await withPlayer({ settings: GLASS }, async (tab) => {
    const session = await tab.context().newCDPSession(tab);
    const transparency = (value) => session.send("Emulation.setEmulatedMedia", {
      features: [{ name: "prefers-reduced-transparency", value }],
    });
    await assertGlassDock(tab, "before");
    await transparency("reduce");
    await assertSolidDock(tab, "reduced");
    await transparency("no-preference");
    await assertGlassDock(tab, "after");
  });
});

test("is solid from the first protected event until the next load", { skip }, async () => {
  await withPlayer({ settings: GLASS }, async (tab) => {
    await assertGlassDock(tab, "clear");
    const sequence = await tab.evaluate(() => {
      const element = globalThis.fixture.element;
      const glass = () => element.shadowRoot.querySelectorAll(".glass").length;
      element.videoElement.dispatchEvent(new Event("encrypted"));
      const protectedGlass = glass();
      element.videoElement.dispatchEvent(new Event("emptied"));
      return [protectedGlass, glass()];
    });
    assert.deepEqual(sequence, [0, 1]);
  });
});
