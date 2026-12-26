import assert from "node:assert/strict";
import { test } from "node:test";

import { themeIcon } from "./theme_icons.mjs";
import { growingItem, layoutKey } from "./theme_layout.mjs";
import {
  clockTexts, cssColor, preferredGamut, propertyName, surfaceColor, themeContexts, tokenProperties,
} from "./theme_values.mjs";

const blue = { space: "srgb", red: 0, green: 0.5, blue: 1, alpha: 1 };

test("writes sRGB colours as rgb() and wide colours as color()", () => {
  assert.equal(cssColor(blue), "rgb(0% 50% 100%)");
  assert.equal(cssColor({ ...blue, alpha: 0.5 }), "rgb(0% 50% 100% / 0.5)");
  assert.equal(cssColor({ ...blue, space: "display-p3" }), "color(display-p3 0 0.5 1)");
  assert.equal(cssColor({ ...blue, space: "rec2020", alpha: 0.25 }), "color(rec2020 0 0.5 1 / 0.25)");
});

test("turns tokens into custom properties and drops what it cannot write safely", () => {
  assert.equal(propertyName("player.button.radius"), "--lux-player-button-radius");
  assert.deepEqual(tokenProperties({
    "spacing.small": { type: "dimension", value: 8 },
    "motion.duration.short": { type: "duration", value: 120 },
    "opacity.disabled": { type: "number", value: 0.4 },
    "typography.font_family.ui": { type: "fontFamily", value: ["absent", "inherit", "system"] },
    "motion.easing.standard": { type: "cubicBezier", value: [0.2, 0, 0, 1] },
    "elevation.raised": { type: "shadow", value: [] },
    "elevation.panel": {
      type: "shadow", value: [{ inset: true, offsetX: 0, offsetY: 2, blur: 4, spread: 0, color: blue }],
    },
    "color.accent": { type: "color", value: blue },
    "unknown.kind": { type: "gradient", value: [] },
    "bad;name": { type: "number", value: 1 },
  }), [
    ["--lux-spacing-small", "8px"],
    ["--lux-motion-duration-short", "120ms"],
    ["--lux-opacity-disabled", "0.4"],
    ["--lux-typography-font_family-ui", "system-ui"],
    ["--lux-motion-easing-standard", "cubic-bezier(0.2, 0, 0, 1)"],
    ["--lux-elevation-raised", "none"],
    ["--lux-elevation-panel", "inset 0px 2px 4px 0px rgb(0% 50% 100%)"],
    ["--lux-color-accent", "rgb(0% 50% 100%)"],
  ]);
  assert.deepEqual(tokenProperties(undefined), []);
});

test("names a bundled font, then the page font, and never a font the theme could not bundle", () => {
  const families = new Map([["hebrew", "lux-theme-font-1-0"]]);
  const write = (value, fonts) => tokenProperties({ "font.ui": { type: "fontFamily", value } }, fonts)[0][1];
  const fonts = { families, inherited: "Georgia, serif" };
  assert.equal(write(["hebrew", "inherit", "system"], fonts), "\"lux-theme-font-1-0\", Georgia, serif, system-ui");
  assert.equal(write(["skipped", "hebrew", "system"], fonts), "\"lux-theme-font-1-0\", system-ui");
  assert.equal(write(["Arial"], fonts), "inherit");
});

test("paints a surface with its colour, or the fallback of glass", () => {
  assert.equal(surfaceColor(undefined), null);
  assert.equal(surfaceColor({ kind: "none" }), null);
  assert.equal(surfaceColor({ kind: "solid", color: blue }), "rgb(0% 50% 100%)");
  assert.equal(surfaceColor({ kind: "glass", color: blue, fallback: { ...blue, red: 1 } }), "rgb(100% 50% 100%)");
});

test("picks the widest gamut the screen and the style engine both support", () => {
  const screen = (...queries) => (query) => queries.includes(query);
  const all = () => true;
  assert.equal(preferredGamut(screen(), all), "SRGB");
  assert.equal(preferredGamut(screen("(color-gamut: p3)"), all), "DISPLAY_P3");
  assert.equal(preferredGamut(screen("(color-gamut: p3)", "(color-gamut: rec2020)"), all), "REC2020");
  assert.equal(preferredGamut(screen("(color-gamut: p3)"), () => false), "SRGB");
});

test("lets data attributes outrank media queries and settings outrank both", () => {
  const attributes = (values) => (name) => values[name] ?? null;
  assert.deepEqual(themeContexts({ attribute: attributes({}), matches: () => false }),
    { scheme: "dark", contrast: "standard", density: "desktop", motion: "full", dynamicRange: "sdr" });
  assert.deepEqual(themeContexts({ attribute: attributes({}), matches: () => true }),
    { scheme: "light", contrast: "high", density: "desktop", motion: "reduced", dynamicRange: "sdr" });
  assert.deepEqual(themeContexts({
    attribute: attributes({
      "data-lux-theme": "dark", "data-lux-contrast": "normal", "data-lux-density": "tv",
      "data-lux-motion": "reduced", "data-lux-dynamic-range": "hdr",
    }),
    matches: () => true,
    motion: "full",
  }), { scheme: "dark", contrast: "standard", density: "tv", motion: "full", dynamicRange: "hdr" });
});

test("writes the clock for each time mode, on one side or two", () => {
  const texts = (mode, combined) => clockTexts({ mode, position: 10, duration: 60, combined, format: String });
  assert.deepEqual(texts("elapsed_total", true), { primary: "10 / 60", secondary: "" });
  assert.deepEqual(texts("elapsed_remaining", true), { primary: "10 / -50", secondary: "" });
  assert.deepEqual(texts("split_total", true), { primary: "10 / 60", secondary: "" });
  assert.deepEqual(texts("split_total", false), { primary: "10", secondary: "60" });
  assert.deepEqual(texts("split_remaining", false), { primary: "10", secondary: "-50" });
  assert.deepEqual(texts("remaining", false), { primary: "-50", secondary: "" });
});

test("grows the flagged item of a row, or else its scrubber", () => {
  assert.equal(growingItem([{ item: "progress" }, { item: "spacer", grow: true }]), 1);
  assert.equal(growingItem([{ item: "slot" }, { item: "progress" }]), 1);
  assert.equal(growingItem([{ item: "slot" }]), -1);
});

test("keys a layout by its structure and not by its controls", () => {
  const regions = (controls, grow) => [{ region: "bottom", rows: [[{ item: "slot", slot: "leading", controls, grow }]] }];
  assert.equal(layoutKey(regions(["mute"], false)), layoutKey(regions([], false)));
  assert.notEqual(layoutKey(regions([], false)), layoutKey(regions([], true)));
});

function fakeDocument() {
  const create = (namespace, tagName) => ({
    namespace,
    tagName,
    attributes: {},
    children: [],
    styles: {},
    style: { setProperty(name, value) { this.owner.styles[name] = value; }, owner: null },
    setAttribute(name, value) { this.attributes[name] = String(value); },
    getAttribute(name) { return this.attributes[name] ?? null; },
    append(child) { this.children.push(child); },
  });
  return {
    createElementNS(namespace, tagName) {
      const node = create(namespace, tagName);
      node.style.owner = node;
      return node;
    },
  };
}

test("builds an icon from allowed elements and attributes only", () => {
  const icon = themeIcon(fakeDocument(), {
    view_box: [0, 0, 24, 24],
    nodes: [
      { element: "svg", parent: null, attributes: { onload: "steal()" } },
      { element: "linearGradient", parent: 0, attributes: { id: "shade" } },
      { element: "stop", parent: 1, attributes: { "stop-color": "black", "data-token": "color.accent" } },
      { element: "script", parent: 0, attributes: {} },
      { element: "path", parent: 3, attributes: {} },
      {
        element: "circle", parent: 0,
        attributes: { fill: "url(#shade)", stroke: "url(https://example.test/x)", href: "https://example.test/x" },
        commands: [["M", 1, 2], ["L", 3, 4], ["Z"]],
      },
      { element: "rect", parent: 0, attributes: { fill: "none", stroke: "black", "data-token": "color.accent" } },
      {
        element: "line", parent: 0,
        attributes: { fill: "URL(https://example.test/x)", stroke: "u\\72l(https://example.test/x)" },
      },
    ],
  });
  assert.deepEqual(icon.attributes, { viewBox: "0 0 24 24", "aria-hidden": "true", focusable: "false" });
  assert.deepEqual(icon.children.map((child) => child.tagName), ["linearGradient", "path", "rect", "line"]);
  const [gradient, path, rect, line] = icon.children;
  assert.deepEqual(line.attributes, {});
  const prefix = gradient.attributes.id.slice(0, -"shade".length);
  assert.match(prefix, /^lux-icon-\d+-$/);
  assert.deepEqual(path.attributes, { fill: `url(#${prefix}shade)`, d: ["M1 2", "L3 4", "Z"].join(""), "data-part": "#0" });
  assert.deepEqual(gradient.children[0].styles, { "stop-color": "var(--lux-color-accent)" });
  assert.deepEqual(rect.styles, { stroke: "var(--lux-color-accent)" });
});

test("returns no icon for a drawing without a usable root", () => {
  assert.equal(themeIcon(fakeDocument(), undefined), null);
  assert.equal(themeIcon(fakeDocument(), { view_box: [0, 0, 1, 1], nodes: [] }), null);
  assert.equal(themeIcon(fakeDocument(), { view_box: [0, 0, 1, 1], nodes: [{ element: "image", parent: null }] }), null);
});
