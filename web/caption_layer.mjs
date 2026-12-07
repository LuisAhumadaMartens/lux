const fontFamilies = Object.freeze({
  monospace_serif: "\"Courier New\", Courier, monospace",
  proportional_serif: "Georgia, \"Times New Roman\", serif",
  monospace_sans: "\"Lucida Console\", Monaco, monospace",
  proportional_sans: "\"Helvetica Neue\", Arial, sans-serif",
  casual: "\"Comic Sans MS\", \"Chalkboard SE\", cursive",
  cursive: "\"Apple Chancery\", \"Snell Roundhand\", cursive",
});

const edgeShadows = Object.freeze({
  none: "none",
  raised: "1px 1px 0 var(--lux-player-captions-window), -1px -1px 0 var(--lux-player-captions-text)",
  depressed: "-1px -1px 0 var(--lux-player-captions-window), 1px 1px 0 var(--lux-player-captions-text)",
  uniform: "0 0 3px var(--lux-player-captions-window), 0 0 3px var(--lux-player-captions-window), 0 0 3px var(--lux-player-captions-window)",
  drop_shadow: "2px 2px 3px var(--lux-player-captions-window)",
});

const maxAvoidanceSteps = 64;
const anchorShift = Object.freeze({ start: 0, centre: 0.5, end: 1 });
const emptyPreferences = Object.freeze({});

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

function resolveColour(preferenceColour, preferenceOpacity, authorColour, token) {
  if (preferenceColour !== null && preferenceColour !== undefined) {
    return colourText(preferenceColour, preferenceOpacity ?? 1);
  }
  const base = authorColour ?? `var(${token})`;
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
    container.appendChild(this.safe);
    this.cues = new Map();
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
    const next = new Map();
    for (const cue of cues) {
      const signature = JSON.stringify([cue, preferences]);
      const key = cueKey(cue);
      const existing = this.cues.get(key);
      if (existing !== undefined && existing.signature === signature) {
        next.set(key, existing);
        continue;
      }
      next.set(key, this.buildCue(cue, preferences, signature, existing, lineNodes));
    }
    for (const [id, entry] of this.cues) {
      if (!next.has(id)) {
        entry.node.remove();
      }
    }
    this.cues = next;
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

  buildCue(cue, preferences, signature, existing, lineNodes) {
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
    style.setProperty("writing-mode", cue.writing_mode === "vertical_rl" ? "vertical-rl" : "horizontal-tb");
    style.setProperty("white-space", "pre-wrap");
    style.setProperty("overflow-wrap", "anywhere");
    style.setProperty("visibility", "hidden");
    style.setProperty("width", "max-content");
    const horizontalWriting = cue.writing_mode !== "vertical_rl";
    const extent = horizontalWriting ? cue.box.horizontal.extent : cue.box.vertical.extent;
    style.setProperty(horizontalWriting ? "max-width" : "max-height", `${extent ?? 100}%`);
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
        preferences.window_color, preferences.window_opacity, "transparent", "--lux-player-captions-window"));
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
      const signature = lineSignature([parts, preferences, cue.ruby]);
      let lineNode = reusable.get(signature)?.shift() ?? lineNodes.get(signature)?.shift();
      if (lineNode === undefined) {
        lineNode = this.buildLine(parts, preferences, cue.ruby);
      }
      node.appendChild(lineNode);
      lines.push({ signature, node: lineNode });
    }
    if (existing === undefined && cue.fade_in_us > 0 && typeof node.animate === "function") {
      node.animate([{ opacity: 0 }, { opacity: 1 }], { duration: cue.fade_in_us / 1000 });
    }
    return { node, signature, lines, cue };
  }

  buildLine(parts, preferences, ruby) {
    const line = this.document.createElement("div");
    line.style.setProperty("display", "block");
    if (parts.length === 0) {
      line.style.setProperty("min-height", "1.3em");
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
        style.setProperty("font-size", `${run.font_size * scale}px`);
      }
      if (preferences.font_family === null || preferences.font_family === undefined) {
        if (run.font_family !== null) {
          style.setProperty("font-family", run.font_family);
        }
      }
      style.setProperty("color", resolveColour(
        preferences.text_color, preferences.text_opacity,
        run.colour === null ? null : runColour(run.colour), "--lux-player-captions-text"));
      style.setProperty("background-color", resolveColour(
        preferences.background_color, preferences.background_opacity, null,
        "--lux-player-captions-window"));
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
    for (const entry of this.cues.values()) {
      const cue = entry.cue;
      const size = this.measure(entry.node);
      const rect = {
        x: this.axisStart(cue.box.horizontal, area.width, size.width, lineHeight),
        y: this.axisStart(cue.box.vertical, area.height, size.height, lineHeight),
        width: size.width,
        height: size.height,
      };
      rect.x = Math.min(Math.max(rect.x, 0), Math.max(0, area.width - rect.width));
      rect.y = Math.min(Math.max(rect.y, 0), Math.max(0, area.height - rect.height));
      const item = { entry, cue, rect };
      if (cue.placement === "flow") {
        if (limit !== null && rect.y + rect.height > limit) {
          rect.y = Math.max(0, limit - rect.height);
        }
        this.avoidOverlaps(item, placed, area, limit, lineHeight);
        placed.push(item);
      }
      items.push(item);
    }
    const offset = document.preferences?.position_offset_percent ?? 0;
    const delta = this.offsetDelta(items, offset, area, limit);
    for (const { entry, rect, cue } of items) {
      const y = cue.placement === "flow" ? rect.y + delta : rect.y;
      entry.node.style.setProperty("left", `${rect.x}px`);
      entry.node.style.setProperty("top", `${y}px`);
      entry.node.style.setProperty("visibility", "visible");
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
    const vertical = cue.writing_mode === "vertical_rl";
    const towardStart = vertical ||
      cue.box.vertical.from === "end" || cue.box.vertical.anchor === "end";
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
    this.safe.remove();
    this.source = null;
  }
}
