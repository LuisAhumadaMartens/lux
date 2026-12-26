import assert from "node:assert/strict";
import { test } from "node:test";

import { ThemeFonts } from "./theme_fonts.mjs";

const bytes = [0, 1, 0, 0, 255, 128];
const data = Buffer.from(bytes).toString("base64");

function fakeDocument({ failing = false } = {}) {
  const created = [];
  class FontFace {
    constructor(family, source, faceDescriptors) {
      this.family = family;
      this.source = source;
      this.descriptors = faceDescriptors;
      this.loaded = failing ? Promise.reject(new Error("not a font")) : Promise.resolve(this);
      created.push(this);
    }
  }
  return { defaultView: { FontFace }, fonts: new Set(), created };
}

test("registers the sanitised bytes of every face under a private family name", () => {
  const document = fakeDocument();
  const themeFonts = new ThemeFonts();
  themeFonts.load(document, {
    hebrew: { family: "Noto Sans Hebrew", faces: [
      { data, style: "normal", weight: [400, 400] },
      { data, style: "italic", weight: [100, 900] },
    ] },
    title: { family: "Title", faces: [{ data }] },
  });
  const [regular, italic, title] = document.created;
  assert.deepEqual([...regular.source], bytes);
  assert.deepEqual(regular.descriptors, { style: "normal", weight: "400" });
  assert.deepEqual(italic.descriptors, { style: "italic", weight: "100 900" });
  assert.deepEqual(title.descriptors, { style: "normal", weight: "normal" });
  assert.equal(regular.family, italic.family);
  assert.notEqual(regular.family, title.family);
  assert.match(regular.family, /^lux-theme-font-[0-9a-z]+-\d+-0$/);
  assert.deepEqual([...themeFonts.families], [["hebrew", regular.family], ["title", title.family]]);
  assert.deepEqual([...document.fonts], [regular, italic, title]);
});

test("gives two players different family names", () => {
  const document = fakeDocument();
  const fonts = { ui: { family: "Shared", faces: [{ data }] } };
  const first = new ThemeFonts();
  const second = new ThemeFonts();
  first.load(document, fonts);
  second.load(document, fonts);
  assert.notEqual(first.families.get("ui"), second.families.get("ui"));
  first.clear();
  assert.equal(document.fonts.size, 1);
});

test("gives two copies of the module different family names in one document", async () => {
  const document = fakeDocument();
  const fonts = { ui: { family: "Shared", faces: [{ data }] } };
  const names = [];
  for (const copy of ["first", "second"]) {
    const { ThemeFonts: Copy } = await import(`./theme_fonts.mjs?copy=${copy}`);
    const themeFonts = new Copy();
    themeFonts.load(document, fonts);
    names.push(themeFonts.families.get("ui"));
  }
  assert.equal(document.fonts.size, 2);
  assert.match(names[0], /^lux-theme-font-[0-9a-z]+-1-0$/);
  assert.match(names[1], /^lux-theme-font-[0-9a-z]+-1-0$/);
  assert.notEqual(names[0], names[1]);
});

test("skips a face without usable bytes and names no family for it", () => {
  const document = fakeDocument();
  const themeFonts = new ThemeFonts();
  themeFonts.load(document, {
    broken: { family: "Broken", faces: [{ data: "***" }, { data: "" }, {}] },
    empty: { family: "Empty" },
  });
  assert.equal(document.fonts.size, 0);
  assert.equal(themeFonts.families.size, 0);
  themeFonts.load(document, undefined);
  assert.equal(themeFonts.families.size, 0);
});

test("drops a face the browser cannot read", async () => {
  const document = fakeDocument({ failing: true });
  const themeFonts = new ThemeFonts();
  themeFonts.load(document, { ui: { family: "Bad", faces: [{ data }] } });
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(document.fonts.size, 0);
  themeFonts.resume();
  assert.equal(document.fonts.size, 0);
});

test("takes its faces out of the document while suspended and for good when cleared", () => {
  const document = fakeDocument();
  const themeFonts = new ThemeFonts();
  themeFonts.load(document, { ui: { family: "Ui", faces: [{ data }] } });
  themeFonts.suspend();
  assert.equal(document.fonts.size, 0);
  themeFonts.resume();
  assert.equal(document.fonts.size, 1);
  themeFonts.load(document, { ui: { family: "Ui", faces: [{ data }] } });
  assert.equal(document.fonts.size, 1);
  themeFonts.clear();
  assert.equal(document.fonts.size, 0);
  assert.equal(themeFonts.families.size, 0);
});

test("does nothing in a document without font loading", () => {
  const themeFonts = new ThemeFonts();
  themeFonts.load({ defaultView: {} }, { ui: { family: "Ui", faces: [{ data }] } });
  themeFonts.resume();
  themeFonts.suspend();
  assert.equal(themeFonts.families.size, 0);
});
