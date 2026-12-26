const fontFamilies = Object.freeze({
  monospace_serif: "\"Courier New\", Courier, monospace",
  proportional_serif: "Georgia, \"Times New Roman\", serif",
  monospace_sans: "\"Lucida Console\", Monaco, monospace",
  proportional_sans: "\"Helvetica Neue\", Arial, sans-serif",
  casual: "\"Comic Sans MS\", \"Chalkboard SE\", cursive",
  cursive: "\"Apple Chancery\", \"Snell Roundhand\", cursive",
});

const textColour = "var(--lux-on-media-player-captions-text, var(--lux-player-captions-text))";
const windowColour = "var(--lux-player-captions-window)";

const edgeShadows = Object.freeze({
  none: "none",
  raised: `1px 1px 0 ${windowColour}, -1px -1px 0 ${textColour}`,
  depressed: `-1px -1px 0 ${windowColour}, 1px 1px 0 ${textColour}`,
  uniform: `0 0 3px ${windowColour}, 0 0 3px ${windowColour}, 0 0 3px ${windowColour}`,
  drop_shadow: `2px 2px 3px ${windowColour}`,
});

const maxAvoidanceSteps = 64;
const regionScrollSeconds = 0.433;
const anchorShift = Object.freeze({ start: 0, centre: 0.5, end: 1 });
const emptyPreferences = Object.freeze({});
const cssWritingModes = new Map([["vertical_rl", "vertical-rl"], ["vertical_lr", "vertical-lr"]]);

function isVertical(cue) {
  return cssWritingModes.has(cue.writing_mode);
}

function colourText(hex, opacity) {
  const red = Number.parseInt(hex.slice(1, 3), 16);
  const green = Number.parseInt(hex.slice(3, 5), 16);
  const blue = Number.parseInt(hex.slice(5, 7), 16);
  const alpha = opacity ?? 1;
  return `rgb(${red} ${green} ${blue} / ${alpha})`;
}

function runColour(hex) {
  const alpha = Number.parseInt(hex.slice(7, 9), 16) / 255;
  return colourText(hex.slice(0, 7), alpha);
}

function resolveRegionColour(preferenceColour, preferenceOpacity, authored) {
  const rgb = preferenceColour ?? authored.slice(0, 7);
  const alpha = preferenceOpacity ?? Number.parseInt(authored.slice(7, 9), 16) / 255;
  return colourText(rgb, alpha);
}

function resolveColour(preferenceColour, preferenceOpacity, authorColour, fallback) {
  if (preferenceColour !== null && preferenceColour !== undefined) {
    return colourText(preferenceColour, preferenceOpacity ?? 1);
  }
  const base = authorColour ?? fallback;
  if (preferenceOpacity === null || preferenceOpacity === undefined) {
    return base;
  }
  return `color-mix(in srgb, ${base} ${preferenceOpacity * 100}%, transparent)`;
}

function splitLines(runs) {
  const lines = [[]];
  for (const run of runs) {
    const parts = run.text.split("\n");
    parts.forEach((part, index) => {
      if (index > 0) {
        lines.push([]);
      }
      if (part !== "") {
        lines[lines.length - 1].push({ ...run, text: part });
      }
    });
  }
  return lines;
}

function lineSignature(line) {
  return JSON.stringify(line);
}

function cueKey(cue) {
  return `${cue.track}:${cue.id}`;
}

function intersects(a, b) {
  return a.x < b.x + b.width && b.x < a.x + a.width &&
    a.y < b.y + b.height && b.y < a.y + a.height;
}

const frameHeightVariable = "--lux-caption-frame-height";

function defaultMeasure(node) {
  return { width: node.offsetWidth, height: node.offsetHeight };
}

export class CaptionLayer {
  constructor(container, options = {}) {
    this.container = container;
    this.document = options.document ?? container.ownerDocument;
    this.measure = options.measure ?? defaultMeasure;
    this.size = options.size ?? (() => ({
      width: container.clientWidth,
      height: container.clientHeight,
    }));
    this.lineHeightOverride = options.lineHeight ?? null;
    this.requestFrame = options.requestFrame ??
      (typeof globalThis.requestAnimationFrame === "function"
        ? (callback) => globalThis.requestAnimationFrame(callback)
        : null);
    this.cancelFrame = options.cancelFrame ??
      (typeof globalThis.cancelAnimationFrame === "function"
        ? (token) => globalThis.cancelAnimationFrame(token)
        : null);
    this.source = options.source ?? null;
    this.safe = this.document.createElement("div");
    this.safe.setAttribute("data-caption-safe-area", "");
    this.safe.style.setProperty("position", "absolute");
    this.safe.style.setProperty("pointer-events", "none");
    this.safe.style.setProperty("box-sizing", "border-box");
    this.regionLayer = this.document.createElement("div");
    this.regionLayer.setAttribute("data-caption-regions", "");
    this.regionLayer.style.setProperty("position", "absolute");
    this.regionLayer.style.setProperty("pointer-events", "none");
    this.regionLayer.style.setProperty("box-sizing", "border-box");
    container.appendChild(this.regionLayer);
    container.appendChild(this.safe);
    this.cues = new Map();
    this.regions = new Map();
    this.painted = null;
    this.paintedVersion = null;
    this.controlsTop = null;
    this.showing = false;
    this.frameToken = null;
    this.framePending = false;
    this.disposed = false;
    this.runFrame = () => {
      this.framePending = false;
      this.frameToken = null;
      if (!this.showing || this.disposed) {
        return;
      }
      try {
        this.refresh();
      } finally {
        this.scheduleFrame();
      }
    };
    this.resizeObserver = null;
    if (options.observeResize !== false && typeof globalThis.ResizeObserver === "function") {
      this.resizeObserver = new globalThis.ResizeObserver(() => this.relayout());
      this.resizeObserver.observe(container);
    }
  }

  setSource(source) {
    this.source = source;
    this.paintedVersion = null;
  }

  setShowing(showing) {
    if (this.disposed || this.showing === showing) {
      return;
    }
    this.showing = showing;
    if (showing) {
      this.paintedVersion = null;
      this.scheduleFrame();
      return;
    }
    if (this.framePending && this.cancelFrame !== null) {
      this.cancelFrame(this.frameToken);
    }
    this.framePending = false;
    this.frameToken = null;
    this.paintedVersion = null;
    this.clear();
  }

  scheduleFrame() {
    if (this.framePending || this.requestFrame === null) {
      return;
    }
    this.framePending = true;
    this.frameToken = this.requestFrame(this.runFrame);
  }

  refresh() {
    if (this.source === null) {
      return;
    }
    const frame = this.source.take();
    if (frame.version === this.paintedVersion) {
      return;
    }
    this.paint(this.source.read());
    this.paintedVersion = frame.version;
  }

  setControlsTop(top) {
    const resolved = typeof top === "number" && Number.isFinite(top) ? top : null;
    if (resolved === this.controlsTop) {
      return;
    }
    this.controlsTop = resolved;
    this.relayout();
  }

  clear() {
    for (const entry of this.cues.values()) {
      entry.node.remove();
    }
    this.cues.clear();
    for (const node of this.regions.values()) {
      node.remove();
    }
    this.regions.clear();
    this.painted = null;
  }

  paint(document) {
    if (this.disposed) {
      return;
    }
    this.painted = document;
    const preferences = document.preferences ?? emptyPreferences;
    const cues = preferences.enabled === false ? [] : document.cues;
    const inset = document.safe_area.inset_percent;
    for (const edge of ["top", "right", "bottom", "left"]) {
      this.safe.style.setProperty(edge, `${inset}%`);
      this.regionLayer.style.setProperty(edge, `${inset}%`);
    }
    const lineNodes = new Map();
    const keep = new Set(cues.map(cueKey));
    for (const [id, entry] of this.cues) {
      if (keep.has(id)) {
        continue;
      }
      for (const line of entry.lines) {
        const pool = lineNodes.get(line.signature) ?? [];
        pool.push(line.node);
        lineNodes.set(line.signature, pool);
      }
    }
    const flows = new Map();
    for (const flow of document.region_flows ?? []) {
      flows.set(`${flow.track}:${flow.region}`, flow);
    }
    const next = new Map();
    for (const cue of cues) {
      const flow = cue.region === null ? null : flows.get(`${cue.track}:${cue.region}`) ?? null;
      const signature = JSON.stringify([cue, preferences, flow]);
      const key = cueKey(cue);
      const existing = this.cues.get(key);
      if (existing !== undefined && existing.signature === signature) {
        next.set(key, existing);
        continue;
      }
      next.set(key, this.buildCue(cue, preferences, signature, existing, lineNodes, flow));
    }
    for (const [id, entry] of this.cues) {
      if (!next.has(id)) {
        entry.node.remove();
      }
    }
    this.cues = next;
    this.paintRegions(preferences.enabled === false ? [] : document.region_backgrounds ?? [], preferences);
    let previous = null;
    for (const entry of next.values()) {
      if (previous === null) {
        if (this.safe.firstChild !== entry.node) {
          this.safe.insertBefore(entry.node, this.safe.firstChild);
        }
      } else if (previous.nextSibling !== entry.node) {
        this.safe.insertBefore(entry.node, previous.nextSibling);
      }
      previous = entry.node;
    }
    this.relayout();
  }

  paintRegions(backgrounds, preferences) {
    const next = new Map();
    for (const background of backgrounds) {
      const key = `${background.track}:${background.region}`;
      const node = this.regions.get(key) ?? this.document.createElement("div");
      node.setAttribute("data-caption-region-background", background.region);
      const style = node.style;
      style.setProperty("position", "absolute");
      style.setProperty("box-sizing", "border-box");
      style.setProperty("left", `${background.x}%`);
      style.setProperty("top", `${background.y}%`);
      style.setProperty("width", `${background.width}%`);
      style.setProperty("height", `${background.height}%`);
      style.setProperty("background-color", resolveRegionColour(
        preferences.window_color, preferences.window_opacity, background.colour));
      next.set(key, node);
    }
    for (const [key, node] of this.regions) {
      if (!next.has(key)) {
        node.remove();
      }
    }
    let previousNode = null;
    for (const node of next.values()) {
      const expected = previousNode === null ? this.regionLayer.firstChild : previousNode.nextSibling;
      if (node.parentNode !== this.regionLayer || expected !== node) {
        this.regionLayer.insertBefore(node, expected);
      }
      previousNode = node;
    }
    this.regions = next;
  }

  buildCue(cue, preferences, signature, existing, lineNodes, flow) {
    const node = existing?.node ?? this.document.createElement("div");
    const style = node.style;
    node.setAttribute("data-caption-cue", cue.id);
    if (cue.region !== null) {
      node.setAttribute("data-caption-region", cue.region);
    }
    style.setProperty("position", "absolute");
    style.setProperty("box-sizing", "border-box");
    style.setProperty("margin", "0");
    style.setProperty("padding", "0");
    style.setProperty("left", "0");
    style.setProperty("top", "0");
    style.setProperty("text-align", cue.text_align === "centre" ? "center" : cue.text_align);
    style.setProperty("direction", cue.direction);
    style.setProperty("writing-mode", cssWritingModes.get(cue.writing_mode) ?? "horizontal-tb");
    style.setProperty("white-space", "pre-wrap");
    style.setProperty("overflow-wrap", "anywhere");
    style.setProperty("visibility", "hidden");
    if (flow === null) {
      style.setProperty("width", "max-content");
      style.removeProperty("transition");
      style.removeProperty("clip-path");
      const horizontalWriting = !isVertical(cue);
      const extent = horizontalWriting ? cue.box.horizontal.extent : cue.box.vertical.extent;
      style.removeProperty(horizontalWriting ? "max-height" : "max-width");
      style.setProperty(horizontalWriting ? "max-width" : "max-height", `${extent ?? 100}%`);
    } else {
      style.setProperty("width", `${flow.width}%`);
      style.removeProperty("max-width");
      style.removeProperty("max-height");
      if (flow.scroll) {
        style.setProperty(
          "transition",
          `top ${regionScrollSeconds}s linear, clip-path ${regionScrollSeconds}s linear`,
        );
      } else {
        style.removeProperty("transition");
      }
    }
    const scale = preferences.font_size_scale ?? 1;
    style.setProperty(
      "font-size",
      scale === 1
        ? "var(--lux-player-captions-font_size)"
        : `calc(var(--lux-player-captions-font_size) * ${scale})`,
    );
    style.setProperty("line-height", "1.3");
    if (preferences.font_family !== null && preferences.font_family !== undefined) {
      if (preferences.font_family === "small_caps") {
        style.setProperty("font-variant", "small-caps");
        style.removeProperty("font-family");
      } else if (preferences.font_family === "default") {
        style.removeProperty("font-family");
        style.removeProperty("font-variant");
      } else {
        style.setProperty("font-family", fontFamilies[preferences.font_family]);
        style.removeProperty("font-variant");
      }
    } else {
      style.removeProperty("font-family");
      style.removeProperty("font-variant");
    }
    if (preferences.window_color !== null && preferences.window_color !== undefined ||
        preferences.window_opacity !== null && preferences.window_opacity !== undefined) {
      style.setProperty("background-color", resolveColour(
        preferences.window_color, preferences.window_opacity, "transparent", windowColour));
    } else {
      style.removeProperty("background-color");
    }
    if (preferences.edge_style !== null && preferences.edge_style !== undefined) {
      style.setProperty("text-shadow", edgeShadows[preferences.edge_style]);
    } else {
      style.removeProperty("text-shadow");
    }
    const lines = [];
    const oldLines = existing?.lines ?? [];
    for (const old of oldLines) {
      old.node.remove();
    }
    const reusable = new Map();
    for (const old of oldLines) {
      const pool = reusable.get(old.signature) ?? [];
      pool.push(old.node);
      reusable.set(old.signature, pool);
    }
    for (const parts of splitLines(cue.runs)) {
      const basis = cue.font_size_basis_height > 0 ? cue.font_size_basis_height : 0;
      const pitch = basis > 0 && cue.line_height > 0 ? cue.line_height : 0;
      const signature = lineSignature([parts, preferences, cue.ruby, basis, pitch]);
      let lineNode = reusable.get(signature)?.shift() ?? lineNodes.get(signature)?.shift();
      if (lineNode === undefined) {
        lineNode = this.buildLine(parts, preferences, cue.ruby, basis, pitch);
      }
      node.appendChild(lineNode);
      lines.push({ signature, node: lineNode });
    }
    if (existing === undefined && cue.fade_in_us > 0 && typeof node.animate === "function") {
      node.animate([{ opacity: 0 }, { opacity: 1 }], { duration: cue.fade_in_us / 1000 });
    }
    return { node, signature, lines, cue, flow };
  }

  buildLine(parts, preferences, ruby, basis, pitch) {
    const line = this.document.createElement("div");
    line.style.setProperty("display", "block");
    if (pitch > 0) {
      const scale = preferences.font_size_scale ?? 1;
      line.style.setProperty(
        "line-height",
        `calc(var(${frameHeightVariable}, 0px) * ${(pitch * scale) / basis})`,
      );
    }
    if (parts.length === 0) {
      line.style.setProperty("min-height", pitch > 0 ? line.style.getPropertyValue("line-height") : "1.3em");
    }
    const scale = preferences.font_size_scale ?? 1;
    for (const run of parts) {
      const span = this.document.createElement("span");
      span.textContent = run.text;
      const style = span.style;
      if (run.bold) {
        style.setProperty("font-weight", "bold");
      }
      if (run.italic) {
        style.setProperty("font-style", "italic");
      }
      if (run.underline) {
        style.setProperty("text-decoration", "underline");
      }
      if (run.voice !== "") {
        span.setAttribute("data-voice", run.voice);
      }
      if (run.language !== "") {
        span.setAttribute("lang", run.language);
      }
      if (run.classes.length > 0) {
        span.setAttribute("data-class", run.classes.join(" "));
      }
      if (run.font_size > 0) {
        style.setProperty(
          "font-size",
          basis > 0
            ? `calc(var(${frameHeightVariable}, 0px) * ${(run.font_size * scale) / basis})`
            : `${run.font_size * scale}px`,
        );
      }
      if (preferences.font_family === null || preferences.font_family === undefined) {
        if (run.font_family !== null) {
          style.setProperty("font-family", run.font_family);
        }
      }
      style.setProperty("color", resolveColour(
        preferences.text_color, preferences.text_opacity,
        run.colour === null ? null : runColour(run.colour), textColour));
      style.setProperty("background-color", resolveColour(
        preferences.background_color, preferences.background_opacity,
        run.background === null || run.background === undefined ? null : runColour(run.background),
        windowColour));
      line.appendChild(span);
    }
    if (ruby !== null && ruby !== undefined) {
      const wrapper = this.document.createElement("ruby");
      while (line.firstChild !== null && line.firstChild !== undefined) {
        wrapper.appendChild(line.firstChild);
      }
      const annotation = this.document.createElement("rt");
      annotation.textContent = ruby;
      wrapper.appendChild(annotation);
      line.appendChild(wrapper);
    }
    return line;
  }

  relayout() {
    if (this.disposed || this.painted === null) {
      return;
    }
    const document = this.painted;
    const { width: fullWidth, height: fullHeight } = this.size();
    this.safe.style.setProperty(frameHeightVariable, `${fullHeight}px`);
    const inset = document.safe_area.inset_percent / 100;
    const area = {
      width: fullWidth * (1 - 2 * inset),
      height: fullHeight * (1 - 2 * inset),
    };
    const limit = document.avoid_controls && this.controlsTop !== null
      ? this.controlsTop - fullHeight * inset
      : null;
    const lineHeight = this.lineHeight();
    const placed = [];
    const items = [];
    const stacks = new Map();
    for (const entry of this.cues.values()) {
      const cue = entry.cue;
      const size = this.measure(entry.node);
      if (entry.flow !== null) {
        const item = {
          entry,
          cue,
          rect: { x: 0, y: 0, width: size.width, height: size.height },
          home: { x: 0, y: 0 },
          clip: null,
        };
        const key = `${cue.track}:${cue.region}`;
        const stack = stacks.get(key) ?? { flow: entry.flow, members: [] };
        stack.members.push(item);
        stacks.set(key, stack);
        items.push(item);
        continue;
      }
      const rect = {
        x: this.axisStart(cue.box.horizontal, area.width, size.width, lineHeight),
        y: this.axisStart(cue.box.vertical, area.height, size.height, lineHeight),
        width: size.width,
        height: size.height,
      };
      rect.x = Math.min(Math.max(rect.x, 0), Math.max(0, area.width - rect.width));
      rect.y = Math.min(Math.max(rect.y, 0), Math.max(0, area.height - rect.height));
      const item = { entry, cue, rect, home: { x: rect.x, y: rect.y }, clip: null };
      if (cue.placement === "flow") {
        if (limit !== null && rect.y + rect.height > limit) {
          rect.y = Math.max(0, limit - rect.height);
        }
        this.avoidOverlaps(item, placed, area, limit, lineHeight);
        placed.push(item);
      }
      items.push(item);
    }
    for (const stack of stacks.values()) {
      this.stackRegion(stack, area);
    }
    const offset = document.preferences?.position_offset_percent ?? 0;
    const delta = this.offsetDelta(items, offset, area, limit);
    const shifted = new Set();
    for (const item of items) {
      const { entry, rect, cue, home } = item;
      const y = cue.placement === "flow" ? rect.y + delta : rect.y;
      entry.node.style.setProperty("left", `${rect.x}px`);
      entry.node.style.setProperty("top", `${y}px`);
      entry.node.style.setProperty("visibility", "visible");
      if (item.clip === null) {
        entry.node.style.removeProperty("clip-path");
      } else {
        const clip = item.clip;
        const top = Math.max(0, clip.y + delta - y);
        const bottom = Math.max(0, y + rect.height - (clip.y + delta + clip.height));
        const left = Math.max(0, clip.x - rect.x);
        const right = Math.max(0, rect.x + rect.width - (clip.x + clip.width));
        entry.node.style.setProperty("clip-path", `inset(${top}px ${right}px ${bottom}px ${left}px)`);
      }
      const key = `${cue.track}:${cue.region}`;
      const background = cue.region === null ? undefined : this.regions.get(key);
      if (background !== undefined && !shifted.has(key)) {
        shifted.add(key);
        background.style.setProperty("transform", `translate(${rect.x - home.x}px, ${y - home.y}px)`);
      }
    }
  }

  stackRegion(stack, area) {
    const { flow, members } = stack;
    const region = {
      x: area.width * flow.x / 100,
      y: area.height * flow.y / 100,
      width: area.width * flow.width / 100,
      height: area.height * flow.height / 100,
    };
    let bottom = region.y + region.height;
    for (let index = members.length - 1; index >= 0; index -= 1) {
      const item = members[index];
      item.rect.x = region.x;
      item.rect.y = bottom - item.rect.height;
      item.clip = region;
      bottom -= item.rect.height;
    }
  }

  lineHeight() {
    if (this.lineHeightOverride !== null) {
      return this.lineHeightOverride();
    }
    const view = this.document.defaultView;
    if (view === null || view === undefined || typeof view.getComputedStyle !== "function") {
      return 0;
    }
    const first = this.cues.values().next().value;
    if (first === undefined) {
      return 0;
    }
    const style = view.getComputedStyle(first.node);
    const size = Number.parseFloat(style.fontSize);
    return Number.isFinite(size) ? size * 1.3 : 0;
  }

  axisStart(axis, extent, size, lineHeight) {
    const position = axis.unit === "lines"
      ? axis.offset * lineHeight
      : extent * axis.offset / 100;
    const shift = size * anchorShift[axis.anchor];
    return axis.from === "end" ? extent - position - size : position - shift;
  }

  avoidOverlaps(item, placed, area, limit, lineHeight) {
    const { cue, rect } = item;
    const vertical = isVertical(cue);
    const towardStart = vertical
      ? cue.writing_mode === "vertical_rl"
      : cue.box.vertical.from === "end" || cue.box.vertical.anchor === "end";
    const collides = (candidate) => placed.some((other) =>
      (cue.region === null || other.cue.region === null || cue.region === other.cue.region) &&
      intersects(candidate, other.rect));
    const low = 0;
    const high = vertical
      ? Math.max(0, area.width - rect.width)
      : Math.max(low, Math.min(area.height - rect.height, limit === null ? Infinity : limit - rect.height));
    const axis = vertical ? "x" : "y";
    const extent = vertical ? "width" : "height";
    const search = (towardLow) => {
      const candidate = { ...rect };
      for (let step = 0; step < maxAvoidanceSteps; step += 1) {
        const blocker = placed.find((other) =>
          (cue.region === null || other.cue.region === null || cue.region === other.cue.region) &&
          intersects(candidate, other.rect));
        if (blocker === undefined) {
          return candidate;
        }
        const target = towardLow
          ? blocker.rect[axis] - candidate[extent]
          : blocker.rect[axis] + blocker.rect[extent];
        const clamped = Math.min(Math.max(target, low), high);
        if (clamped === candidate[axis]) {
          return null;
        }
        candidate[axis] = clamped;
      }
      return null;
    };
    if (!collides(rect)) {
      return;
    }
    const found = search(towardStart) ?? search(!towardStart);
    if (found !== null) {
      rect.x = found.x;
      rect.y = found.y;
    }
  }

  offsetDelta(items, offset, area, limit) {
    if (offset === 0 || !Number.isFinite(offset) || items.length === 0 ||
        offset < -50 || offset > 50) {
      return 0;
    }
    const flow = items.filter((item) => item.cue.placement === "flow");
    if (flow.length === 0) {
      return 0;
    }
    const requested = area.height * offset / 100;
    const top = Math.min(...flow.map((item) => item.rect.y));
    const bottom = Math.max(...flow.map((item) => item.rect.y + item.rect.height));
    const topDelta = -top;
    const bottomDelta = Math.min(area.height, limit ?? area.height) - bottom;
    if (topDelta <= bottomDelta) {
      return Math.min(Math.max(requested, topDelta), bottomDelta);
    }
    return Math.min(Math.max(requested, Math.min(0, bottomDelta)), Math.max(0, topDelta));
  }

  dispose() {
    if (this.disposed) {
      return;
    }
    this.setShowing(false);
    this.disposed = true;
    this.resizeObserver?.disconnect();
    this.regionLayer.remove();
    this.safe.remove();
    this.source = null;
  }
}
