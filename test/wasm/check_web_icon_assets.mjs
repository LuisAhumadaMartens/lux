import assert from "node:assert/strict";
import { readFile, readdir, realpath } from "node:fs/promises";
import { pathToFileURL } from "node:url";

const [source, modulePath] = process.argv.slice(2);
const moduleUrl = pathToFileURL(await realpath(modulePath));
const { iconUrl } = await import(moduleUrl);
const iconsDir = new URL("./icons/", moduleUrl);
const tokens = JSON.parse(await readFile(new URL("tokens.json", iconsDir), "utf8"));
const { icons } = JSON.parse(await readFile(source, "utf8"));
const expected = {};
for (const { name, aliases = [], path } of icons) {
  const filename = `${name}.svg`;
  for (const key of [name, ...aliases]) {
    const token = `icon.${key}`;
    expected[token] = filename;
    const url = iconUrl(token);
    assert.equal(url.href, new URL(filename, iconsDir).href, token);
    assert.ok((await readFile(url, "utf8")).includes(`d="${path}"`), token);
  }
}
assert.deepEqual(tokens, expected);
assert.deepEqual(new Set(await readdir(iconsDir)), new Set(["tokens.json", ...Object.values(tokens)]));
for (const token of ["icon.unknown", "toString", "__proto__", "../play.svg"]) {
  assert.equal(iconUrl(token), null, token);
}
