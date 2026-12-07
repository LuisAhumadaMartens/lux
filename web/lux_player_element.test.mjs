import assert from "node:assert/strict";
import { existsSync, readFileSync } from "node:fs";
import test from "node:test";

const source = readFileSync(new URL("./lux_player_element.mjs", import.meta.url), "utf8");
const style = source.match(/const STYLE = `([\s\S]*?)`;/)[1];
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

test("the stylesheet holds no literal lengths outside the screen-reader clip", () => {
  const allowed = /^\s+(width|height|margin): -?1px;$/;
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
    if (name === "--lux-icon") {
      continue;
    }
    assert.ok(tokens.includes(`${name}:`), `${name} is not a generated token`);
  }
});

test("the icons the element uses are shared icons", () => {
  const files = [...source.matchAll(/^\s+\w+: "([a-z_]+\.svg)",$/gm)].map((match) => match[1]);
  assert.ok(files.length >= 6);
  for (const file of files) {
    assert.ok(existsSync(new URL(`./generated/icons/${file}`, import.meta.url)), file);
    assert.ok(Object.values(icons).includes(file), file);
  }
});

test("the element reads only schema settings", () => {
  const keys = [...source.matchAll(/"(ui\.[a-z_.]+)"/g)].map((match) => match[1]);
  const generated = readFileSync(new URL("./generated/settings.mjs", import.meta.url), "utf8");
  assert.ok(keys.length > 0);
  for (const key of keys) {
    assert.ok(generated.includes(`"${key}"`), key);
  }
});
