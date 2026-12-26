import { AMBIENT_MAX_OPERATIONS, AMBIENT_NOISE_TILE, ambientLowMemory, ambientNoiseTile } from "./ambient_fill.mjs";
import { cssColor } from "./theme_values.mjs";

export const GLASS_MAX_BLUR_PIXELS = 64;
export const GLASS_MAX_BLUR_PERCENT = 25;
export const GLASS_QUERIES = Object.freeze([
  "(prefers-reduced-transparency: reduce)", "(prefers-contrast: more)", "(forced-colors: active)",
]);

export const GLASS_STYLE = `.region[data-glass] {
  isolation: isolate;
}
.region[data-glass]:is([data-region="bottom"], [data-region="edge"]) {
  position: relative;
}
.glass {
  position: absolute;
  inset: 0;
  z-index: -1;
  overflow: hidden;
  border-radius: inherit;
  pointer-events: none;
}
.glass > * {
  position: absolute;
  inset: 0;
  width: 100%;
  height: 100%;
}`;

const functionKinds = new Set(["brightness", "contrast", "saturate", "opacity"]);
const layerKinds = new Set(["tint", "vignette", "noise"]);

function round(value) {
  return Math.round(value * 1000) / 1000;
}

function clamped(value, limit) {
  return Number.isFinite(value) ? Math.min(Math.max(value, 0), limit) : 0;
}

function blurOf(operation) {
  return operation.radius_px === undefined
    ? { unit: "percent", amount: clamped(operation.radius_percent, GLASS_MAX_BLUR_PERCENT) }
    : { unit: "px", amount: clamped(operation.radius_px, GLASS_MAX_BLUR_PIXELS) };
}

function scaledAlpha(colour, amount) {
  return cssColor({ ...colour, alpha: clamped(colour.alpha, 1) * amount });
}

export function glassRecipe(surface, filters) {
  if (surface?.kind !== "glass" || typeof surface.filter !== "string") return null;
  const listed = filters !== null && typeof filters === "object" && Object.hasOwn(filters, surface.filter)
    ? filters[surface.filter]?.operations : undefined;
  if (!Array.isArray(listed) || listed.length === 0 || listed.length > AMBIENT_MAX_OPERATIONS) return null;
  const recipe = { blur: null, functions: [], layers: [] };
  for (const [index, operation] of listed.entries()) {
    const kind = operation?.op;
    const amount = Number.isFinite(operation?.amount) ? operation.amount : 1;
    if (kind === "blur" && index === 0) {
      recipe.blur = blurOf(operation);
    } else if (functionKinds.has(kind) && recipe.layers.length === 0) {
      recipe.functions.push(`${kind}(${round(amount)})`);
    } else if (kind === "tint" && operation.color !== undefined) {
      recipe.layers.push({ kind, colour: scaledAlpha(operation.color, clamped(amount, 1)) });
    } else if (layerKinds.has(kind) && kind !== "tint") {
      recipe.layers.push({ kind, amount: clamped(amount, 1) });
    } else {
      return null;
    }
  }
  if (surface.tint !== undefined) {
    recipe.layers.push({ kind: "tint", colour: cssColor(surface.tint) });
  }
  return recipe;
}

export function glassBackdropFilter({ blur, functions }, box) {
  const parts = [];
  if (blur !== null) {
    const shorter = Math.max(Math.min(box.width, box.height), 0);
    const radius = blur.unit === "px" ? blur.amount : blur.amount / 100 * shorter;
    if (radius > 0) parts.push(`blur(${round(radius)}px)`);
  }
  parts.push(...functions);
  return parts.length === 0 ? "none" : parts.join(" ");
}

export function glassNoiseTexels(amount) {
  const tile = ambientNoiseTile();
  const texels = new Uint8ClampedArray(tile.length * 4);
  for (const [index, sample] of tile.entries()) {
    const offset = sample / 255 * 2 - 1;
    const channel = offset > 0 ? 255 : 0;
    texels.set([channel, channel, channel, Math.round(Math.min(2 * amount * Math.abs(offset), 1) * 255)], index * 4);
  }
  return texels;
}

export class GlassSurfaces {
  #video;
  #host;
  #environment;
  #regions = new Map();
  #protected = false;
  #drawn = false;
  #suspended = false;
  #queries = [];
  #resizeObserver = null;
  #videoListeners;

  constructor({ video, setting, highContrast }, environment = {}) {
    this.#video = video;
    this.#host = { setting, highContrast };
    this.#environment = {
      document: globalThis.document,
      matchMedia: globalThis.matchMedia?.bind(globalThis),
      ResizeObserver: globalThis.ResizeObserver,
      supports: (property, value) => globalThis.CSS?.supports(property, value) === true,
      devicePixelRatio: () => globalThis.devicePixelRatio,
      deviceMemory: () => globalThis.navigator?.deviceMemory,
      ...environment,
    };
    const protect = () => {
      this.#protected = true;
      this.refresh();
    };
    const unload = () => {
      this.#protected = false;
      this.refresh();
    };
    this.#videoListeners = [["encrypted", protect], ["webkitneedkey", protect], ["emptied", unload]];
    for (const [type, listener] of this.#videoListeners) {
      video.addEventListener(type, listener);
    }
  }

  get drawn() {
    return this.#drawn;
  }

  show(entries) {
    const wanted = new Map(entries.map((entry) => [entry.node, entry]));
    for (const [node, region] of this.#regions) {
      if (!wanted.has(node)) {
        this.#remove(node, region);
        this.#resizeObserver?.unobserve(node);
        this.#regions.delete(node);
      }
    }
    for (const [node, { recipe, fallback }] of wanted) {
      const previous = this.#regions.get(node);
      if (previous !== undefined) this.#remove(node, previous);
      this.#regions.set(node, { recipe, fallback, layer: null, noise: [], size: "" });
      this.#resizeObserver?.observe(node);
    }
    this.#watch();
    this.#draw();
  }

  refresh() {
    if (this.#regions.size > 0 && this.#allowed() !== this.#drawn) this.#draw();
  }

  suspend() {
    this.#suspended = true;
    this.#unwatch();
  }

  resume() {
    if (!this.#suspended) return;
    this.#suspended = false;
    this.#watch();
    this.#draw();
  }

  #watch() {
    if (this.#suspended || this.#regions.size === 0) {
      this.#unwatch();
      return;
    }
    const { matchMedia, ResizeObserver } = this.#environment;
    if (this.#queries.length === 0 && matchMedia) {
      this.#queries = GLASS_QUERIES.map((query) => {
        const list = matchMedia(query);
        const listener = () => this.refresh();
        list.addEventListener?.("change", listener);
        return { list, listener };
      });
    }
    if (this.#resizeObserver === null && ResizeObserver) {
      this.#resizeObserver = new ResizeObserver((entries) => {
        for (const { target } of entries) {
          this.#resize(target);
        }
      });
      for (const node of this.#regions.keys()) {
        this.#resizeObserver.observe(node);
      }
    }
  }

  #unwatch() {
    for (const { list, listener } of this.#queries) {
      list.removeEventListener?.("change", listener);
    }
    this.#queries = [];
    this.#resizeObserver?.disconnect();
    this.#resizeObserver = null;
  }

  #allowed() {
    const { setting, highContrast } = this.#host;
    const { supports, matchMedia, deviceMemory } = this.#environment;
    return (supports("backdrop-filter", "blur(1px)") || supports("-webkit-backdrop-filter", "blur(1px)"))
      && setting("ui.surface.glass.enabled") !== false
      && !ambientLowMemory(setting("perf.profile"), deviceMemory())
      && !highContrast()
      && !this.#protected && !this.#video.mediaKeys && !this.#video.webkitKeys
      && !GLASS_QUERIES.some((query) => matchMedia?.(query).matches === true);
  }

  #draw() {
    this.#drawn = this.#regions.size > 0 && this.#allowed();
    for (const [node, region] of this.#regions) {
      if (!this.#drawn) {
        this.#remove(node, region);
        if (region.fallback === null) node.style.removeProperty("background-color");
        else node.style.setProperty("background-color", region.fallback);
        continue;
      }
      node.style.removeProperty("background-color");
      if (region.layer === null) this.#mount(node, region);
      this.#resize(node);
    }
  }

  #mount(node, region) {
    const { document } = this.#environment;
    const layer = document.createElement("div");
    layer.setAttribute("class", "glass");
    layer.setAttribute("aria-hidden", "true");
    for (const { kind, colour, amount } of region.recipe.layers) {
      const child = document.createElement(kind === "noise" ? "canvas" : "div");
      child.setAttribute("class", `glass-${kind}`);
      if (kind === "tint") {
        child.style.setProperty("background-color", colour);
      } else if (kind === "vignette") {
        child.style.setProperty("background-image",
          `radial-gradient(farthest-corner, transparent 50%, rgb(0 0 0 / ${round(amount)}))`);
      } else {
        region.noise.push({ canvas: child, amount });
      }
      layer.append(child);
    }
    const host = node.querySelector(":scope > .region-backdrop") ?? node;
    host.prepend(layer);
    node.setAttribute("data-glass", "");
    region.layer = layer;
  }

  #remove(node, region) {
    region.layer?.remove();
    region.layer = null;
    region.noise = [];
    region.size = "";
    node.removeAttribute("data-glass");
  }

  #resize(node) {
    const region = this.#regions.get(node);
    if (region === undefined || region.layer === null) return;
    const box = { width: node.offsetWidth, height: node.offsetHeight };
    const ratio = this.#environment.devicePixelRatio() || 1;
    const size = `${box.width}x${box.height}@${ratio}`;
    if (size === region.size) return;
    region.size = size;
    const filter = glassBackdropFilter(region.recipe, box);
    region.layer.style.setProperty("-webkit-backdrop-filter", filter);
    region.layer.style.setProperty("backdrop-filter", filter);
    for (const { canvas, amount } of region.noise) {
      this.#paintNoise(canvas, amount, Math.round(box.width * ratio), Math.round(box.height * ratio));
    }
  }

  #paintNoise(canvas, amount, width, height) {
    canvas.width = width;
    canvas.height = height;
    const context = width > 0 && height > 0 ? canvas.getContext("2d") : null;
    if (context === null) return;
    const tile = this.#environment.document.createElement("canvas");
    tile.width = AMBIENT_NOISE_TILE;
    tile.height = AMBIENT_NOISE_TILE;
    const painter = tile.getContext("2d");
    const image = painter.createImageData(AMBIENT_NOISE_TILE, AMBIENT_NOISE_TILE);
    image.data.set(glassNoiseTexels(amount));
    painter.putImageData(image, 0, 0);
    context.fillStyle = context.createPattern(tile, "repeat");
    context.fillRect(0, 0, width, height);
  }
}
