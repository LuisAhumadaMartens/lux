export const CONTEXT_ATTRIBUTES = Object.freeze([
  "data-lux-scheme", "data-lux-theme", "data-lux-contrast", "data-lux-density", "data-lux-motion",
  "data-lux-dynamic-range",
]);

export const CONTEXT_QUERIES = Object.freeze([
  "(prefers-color-scheme: light)", "(prefers-contrast: more)", "(prefers-reduced-motion: reduce)",
  "(color-gamut: p3)", "(color-gamut: rec2020)",
]);

const COLOUR_SPACES = new Set(["display-p3", "rec2020"]);
const TOKEN_NAME = /^[A-Za-z0-9_.-]+$/;

function round(value) {
  return Math.round(value * 100000) / 100000;
}

export function cssColor({ space, red, green, blue, alpha }) {
  const opacity = alpha < 1 ? ` / ${round(alpha)}` : "";
  if (COLOUR_SPACES.has(space)) {
    return `color(${space} ${round(red)} ${round(green)} ${round(blue)}${opacity})`;
  }
  return `rgb(${round(red * 100)}% ${round(green * 100)}% ${round(blue * 100)}%${opacity})`;
}

function cssShadow(layer) {
  const inset = layer.inset ? "inset " : "";
  return `${inset}${layer.offsetX}px ${layer.offsetY}px ${layer.blur}px ${layer.spread}px ${cssColor(layer.color)}`;
}

function cssFontFamily(entries, { families = new Map(), inherited = "" } = {}) {
  const names = entries.map((entry) => {
    if (entry === "system") {
      return "system-ui";
    }
    if (entry === "inherit") {
      return inherited;
    }
    return families.has(entry) ? JSON.stringify(families.get(entry)) : "";
  }).filter((name) => name !== "");
  return names.length === 0 ? "inherit" : names.join(", ");
}

const VALUE_WRITERS = Object.freeze({
  color: cssColor,
  dimension: (value) => `${value}px`,
  duration: (value) => `${value}ms`,
  number: String,
  fontWeight: String,
  fontFamily: cssFontFamily,
  cubicBezier: (points) => `cubic-bezier(${points.join(", ")})`,
  shadow: (layers) => (layers.length === 0 ? "none" : layers.map(cssShadow).join(", ")),
});

export function propertyName(token) {
  return `--lux-${token.replaceAll(".", "-")}`;
}

export function tokenProperties(tokens, fonts) {
  return Object.entries(tokens ?? {})
    .filter(([name, token]) => TOKEN_NAME.test(name) && Object.hasOwn(VALUE_WRITERS, token.type))
    .map(([name, token]) => [propertyName(name), VALUE_WRITERS[token.type](token.value, fonts)]);
}

export function surfaceColor(surface) {
  if (surface === undefined) {
    return null;
  }
  const colour = surface.kind === "glass" ? surface.fallback : surface.color;
  return colour === undefined ? null : cssColor(colour);
}

export function preferredGamut(matches, supports) {
  if (matches("(color-gamut: rec2020)") && supports("color", "color(rec2020 0 0 0)")) {
    return "REC2020";
  }
  if (matches("(color-gamut: p3)") && supports("color", "color(display-p3 0 0 0)")) {
    return "DISPLAY_P3";
  }
  return "SRGB";
}

export function themeContexts({ attribute, matches, motion = null }) {
  const scheme = attribute("data-lux-scheme") ?? attribute("data-lux-theme")
    ?? (matches("(prefers-color-scheme: light)") ? "light" : "dark");
  const contrast = attribute("data-lux-contrast")
    ?? (matches("(prefers-contrast: more)") ? "high" : "normal");
  const density = attribute("data-lux-density");
  const reduced = motion ?? attribute("data-lux-motion")
    ?? (matches("(prefers-reduced-motion: reduce)") ? "reduced" : "full");
  return {
    scheme: scheme === "light" ? "light" : "dark",
    contrast: contrast === "high" ? "high" : "standard",
    density: ["desktop", "phone", "tablet", "tv"].includes(density) ? density : "desktop",
    motion: reduced === "reduced" ? "reduced" : "full",
    dynamicRange: attribute("data-lux-dynamic-range") === "hdr" ? "hdr" : "sdr",
  };
}

export function clockTexts({ mode, position, duration, combined, format }) {
  const elapsed = format(position);
  const total = format(duration);
  const remaining = `-${format(Math.max(duration - position, 0))}`;
  const farEnd = mode === "split_remaining" ? remaining : total;
  switch (mode) {
    case "elapsed_remaining":
      return { primary: `${elapsed} / ${remaining}`, secondary: "" };
    case "split_total":
    case "split_remaining":
      return combined
        ? { primary: `${elapsed} / ${farEnd}`, secondary: "" }
        : { primary: elapsed, secondary: farEnd };
    case "remaining":
      return { primary: remaining, secondary: "" };
    default:
      return { primary: `${elapsed} / ${total}`, secondary: "" };
  }
}
