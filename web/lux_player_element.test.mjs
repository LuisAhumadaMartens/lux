import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import test from "node:test";
import { GLASS_STYLE } from "./glass_surface.mjs";

const source = readFileSync(new URL("./lux_player_element.mjs", import.meta.url), "utf8");
const style = source.match(/const STYLE = `([\s\S]*?)`;/)[1].replace("${GLASS_STYLE}", () => GLASS_STYLE);
const icons = JSON.parse(readFileSync(new URL("./generated/icons/tokens.json", import.meta.url), "utf8"));

function declarations(css) {
  return css.split("\n").filter((line) => /^\s+[a-z-]+:/.test(line));
}

test("the stylesheet holds no literal colours", () => {
  for (const line of declarations(style)) {
    assert.ok(!/#[0-9a-fA-F]{3,8}\b/.test(line), line);
    assert.ok(!/\b(rgb|rgba|hsl|hsla|hwb|lab|lch|oklab|oklch|color)\(/.test(line), line);
    assert.ok(!/:\s*(white|black|red|green|blue|gray|grey|yellow|orange|purple)\b/.test(line), line);
  }
});

test("the stylesheet holds no literal lengths outside the screen-reader clip and the viewport units", () => {
  const allowed = /^\s+(width|height|margin): -?1px;$|^\s+(width|height): 100(vw|vh|dvh);$/;
  for (const line of declarations(style)) {
    const stripped = line.replace(/var\([^)]*\)/g, "");
    if (/\d(px|rem|em|vh|vw|pt)\b/.test(stripped)) {
      assert.match(line, allowed, line);
    }
  }
});

test("every colour and size reaches the stylesheet through a token", () => {
  const names = new Set([...style.matchAll(/var\((--lux-[a-z0-9_-]+)/g)].map((match) => match[1]));
  const tokens = readFileSync(new URL("../antumbra/generated/design-tokens.css", import.meta.url), "utf8");
  for (const name of names) {
    if (name === "--lux-icon" || name === "--lux-ad-controls-inset" || name === "--lux-ad-reserved" || name === "--lux-video-fill" || name === "--lux-volume-level") {
      continue;
    }
    assert.ok(tokens.includes(`${name}:`), `${name} is not a generated token`);
  }
});

test("the icons the element uses are shared icons", () => {
  const entries = [...source.matchAll(/^\s+"(icon\.[a-z_]+)": "([a-z_]+\.svg)",$/gm)].map((match) => [match[1], match[2]]);
  assert.ok(entries.length >= 6);
  for (const [token, file] of entries) {
    assert.ok(existsSync(new URL(`./generated/icons/${file}`, import.meta.url)), file);
    assert.equal(icons[token], file, token);
  }
});

test("the element creates no timer", () => {
  assert.doesNotMatch(source, /\b(setTimeout|setInterval|clearTimeout|clearInterval)\b/);
});

test("the element reads playback state only for the statistics overlay and its public getters", () => {
  const stripped = source
    .replace(/  get (paused|currentTime|duration|volume|muted)\(\) \{[\s\S]*?\n  \}\n/g, "")
    .replace(/  set (currentTime|volume)\(value\) \{[\s\S]*?\n  \}\n/g, "")
    .replace(/  #renderStats\(\) \{[\s\S]*?\n  \}\n/, "")
    .replace(/  #renderChrome\(\) \{[\s\S]*?\n  \}\n/, "");
  assert.doesNotMatch(stripped, /player\??\.(paused|ended|seeking|readyState|buffered|seekable|duration|currentTime|error|volume)\b/);
});

test("the element reads only schema settings", () => {
  const keys = [...source.matchAll(/"(ui\.[a-z_.]+)"/g)].map((match) => match[1]);
  const generated = readFileSync(new URL("./generated/settings.mjs", import.meta.url), "utf8");
  assert.ok(keys.length > 0);
  for (const key of keys) {
    assert.ok(generated.includes(`"${key}"`), key);
  }
});

test("the element forwards every event the SDK player raises", async () => {
  globalThis.HTMLElement ??= class extends EventTarget {};
  const { FORWARDED_EVENTS } = await import("./lux_player_element.mjs");
  const spec = JSON.parse(readFileSync(new URL("./bindings.json", import.meta.url), "utf8"));
  assert.deepEqual([...FORWARDED_EVENTS], spec.events);
});

test("the element exposes the live attributes of the player", () => {
  for (const member of ["isAtLiveEdge", "liveLatency", "targetLatency"]) {
    assert.match(source, new RegExp(`  get ${member}\\(\\) \\{`), member);
  }
  assert.match(source, /  seekToLive\(\) \{/);
});

test("the element exposes the ad timeline of the player", () => {
  for (const member of ["contentTime", "adBreaks", "currentAdBreak", "currentAdBreakTime"]) {
    assert.match(source, new RegExp(`  get ${member}\\(\\) \\{`), member);
  }
  assert.match(source, /  seekToContentTime\(seconds\) \{/);
  assert.match(source, /  setStitchedAdBreaks\(breaks\) \{/);
  assert.match(source, /  setServerGuidedAdBreaks\(breaks\) \{/);
  assert.match(source, /  setClientSideAdBreaks\(breaks\) \{/);
  assert.match(source, /  reportClientSideAdBreak\(id, time\) \{/);
  assert.match(source, /  endClientSideAdBreak\(\) \{/);
  assert.match(source, /  setTimedMetadataListener\(listener\) \{/);
  assert.match(source, /  canSkipAdBreak\(\) \{/);
  assert.match(source, /  skipAdBreak\(\) \{/);
  assert.match(source, /  setAdRestrictionListener\(listener\) \{/);
  assert.match(source, /  setAdTimeMapping\(mapping\) \{/);
});

test("the element keeps registered video effects to itself and filters again when one arrives", () => {
  const method = source.match(/  registerVideoEffect\(effect\) \{([\s\S]*?)\n  \}\n/)[1];
  assert.match(method, /ambientEffectRegistration\(effect\)/);
  assert.match(method, /this\.#videoEffects\.set\(entry\.name, entry\)/);
  assert.match(method, /this\.#ambient\?\.refresh\(\)/);
  assert.match(method, /return status;/);
  assert.match(source, /\n  #videoEffects = new Map\(\);\n/);
  assert.match(source, /effects: \(\) => this\.#videoEffects,/);
  assert.doesNotMatch(source, /\n(const|let) [a-zA-Z]*[eE]ffects = new Map\(\)/);
  const typings = readFileSync(new URL("./lux_player_element.d.mts", import.meta.url), "utf8");
  assert.match(typings, /  registerVideoEffect\(effect: LuxVideoEffect\): LuxVideoEffectStatus;/);
  for (const status of ["registered", "invalid_name", "invalid_parameters", "unsupported_passes", "missing_shader"]) {
    assert.ok(typings.includes(`"${status}"`), status);
  }
});

test("the motion preference maps to the design token motion context", async () => {
  globalThis.HTMLElement ??= class {};
  const { motionContext } = await import("./lux_player_element.mjs");
  assert.equal(motionContext("always"), "reduced");
  assert.equal(motionContext("never"), "full");
  assert.equal(motionContext("platform"), null);
  assert.equal(motionContext(undefined), null);
});

test("the stylesheet removes the controls' transition only in the reduced motion context", () => {
  assert.match(style, /@media \(prefers-reduced-motion: reduce\) \{\n  \.root:not\(\[data-motion\]\) \.controls/);
  assert.match(style, /\n\.root\[data-motion="reduced"\] \{\n  --lux-motion-duration-short: var\(--lux-motion-duration-instant\);/);
  assert.match(style, /\n\.root\[data-motion="reduced"\] \.controls/);
  assert.ok(source.includes('motionContext(this.#setting("ui.motion.reduce"))'));
});
