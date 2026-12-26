import {
  declarations, interpolateShape, interpolateValue, matchingShapes, mirroredTrack, partShapes, pathText,
  sampledKeyframes, segmentAt, staggerDelay, valueAt,
} from "./theme_motion.mjs";

const SVG_NAMESPACE = "http://www.w3.org/2000/svg";
const TRANSFORMS = Object.freeze({ translate: 0, rotate: 1, scale: 2 });
const OPPOSITES = Object.freeze({ "controls.show": "controls.hide", "controls.hide": "controls.show" });
const HELD = Object.freeze([{ visibility: "visible", opacity: 1 }, { visibility: "visible", opacity: 1 }]);
const SLOT_ICONS = Object.freeze({
  playPause: ["play", "pause"], fullscreenToggle: ["fullscreen_enter", "fullscreen_exit"],
  captionsToggle: ["captions"], loading: ["spinner"], buffering: ["spinner"], error: ["error"],
});

let clips = 0;

function geometryNodes(node) {
  if (typeof node.getTotalLength === "function") {
    return [node];
  }
  return [...node.querySelectorAll("path")].filter((path) => path.closest("clipPath") === null);
}

function transformGeometry(box, node, fraction) {
  let size;
  let point;
  if (node.ownerSVGElement) {
    const bounds = node.getBBox();
    size = [bounds.width, bounds.height];
    point = [bounds.x + fraction[0] * bounds.width, bounds.y + fraction[1] * bounds.height];
  } else {
    const outer = box.getBoundingClientRect();
    const own = node.getBoundingClientRect();
    size = [outer.width, outer.height];
    point = [outer.left + fraction[0] * outer.width - own.left, outer.top + fraction[1] * outer.height - own.top];
  }
  const style = node.ownerDocument.defaultView.getComputedStyle(node);
  const [x = 0, y = 0] = style.transformOrigin.split(" ").map(Number.parseFloat);
  return { size, origin: [point[0] - x, point[1] - y] };
}

function gradientStops(node, index) {
  const svg = node.ownerSVGElement ?? node;
  let gradient = null;
  if (node === svg) {
    gradient = svg.querySelector("linearGradient, radialGradient");
  } else {
    const paint = `${node.getAttribute("fill") ?? ""} ${node.getAttribute("stroke") ?? ""}`;
    const id = paint.match(/url\(#([^)]+)\)/)?.[1];
    gradient = id === undefined ? null : [...svg.querySelectorAll("[id]")].find((found) => found.id === id) ?? null;
  }
  const stop = gradient?.querySelectorAll("stop")[index];
  return stop === undefined ? [] : [stop];
}

export class ThemeAnimator {
  #view;
  #stage;
  #runs = new Map();
  #sequence = 0;
  #frame = null;

  constructor({ view, stage }) {
    this.#view = view;
    this.#stage = stage;
  }

  get running() {
    return [...this.#runs.keys()];
  }

  skip(section) {
    this.#sequence = Math.max(this.#sequence, ...section.starts.map((start) => start.sequence));
  }

  update(section, definitions, chromeVisible) {
    if (section === undefined) {
      return;
    }
    if (section.give_way) {
      for (const [slot, run] of this.#runs) {
        if (!run.loop) {
          this.cancel(slot);
        }
      }
    }
    for (const start of section.starts) {
      if (start.sequence <= this.#sequence) {
        continue;
      }
      this.#sequence = start.sequence;
      this.cancel(start.slot);
      this.cancel(OPPOSITES[start.slot]);
      const definition = definitions?.[start.slot];
      if (!start.at_end && definition !== undefined) {
        this.#play(start.slot, definition, start);
      }
    }
    if (chromeVisible !== undefined) {
      this.cancel(chromeVisible ? "controls.hide" : "controls.show");
    }
    this.#updateLoops(section.loops, definitions);
  }

  cancel(slot) {
    const run = this.#runs.get(slot);
    if (run === undefined) {
      return;
    }
    this.#runs.delete(slot);
    for (const animation of run.animations) {
      animation.cancel();
    }
    for (const job of run.jobs) {
      job.clock.cancel();
      job.restore();
    }
    for (const restore of run.restores) {
      restore();
    }
    this.#stage.release(slot);
  }

  stop() {
    for (const slot of [...this.#runs.keys()]) {
      this.cancel(slot);
    }
    if (this.#frame !== null) {
      this.#view.cancelAnimationFrame(this.#frame);
      this.#frame = null;
    }
  }

  reset() {
    this.stop();
    this.#sequence = 0;
  }

  #updateLoops(loops, definitions) {
    for (const [slot, run] of this.#runs) {
      if (run.nodes.some((node) => !node.isConnected)) {
        this.cancel(slot);
      }
    }
    const wanted = new Map(loops
      .filter((loop) => !loop.static_icon && definitions?.[loop.slot] !== undefined)
      .map((loop) => [loop.slot, definitions[loop.slot]]));
    for (const [slot, run] of this.#runs) {
      if (run.loop && wanted.get(slot) !== run.definition) {
        this.cancel(slot);
      }
    }
    for (const [slot, definition] of wanted) {
      if (!this.#runs.has(slot)) {
        this.#play(slot, definition, null);
      }
    }
  }

  #play(slot, definition, start) {
    const run = {
      loop: definition.loop, definition, animations: [], jobs: [], restores: [], nodes: [], targets: new Map(),
      trimmed: new Set(),
    };
    this.#runs.set(slot, run);
    try {
      this.#startRun(slot, definition, start, run);
    } catch (error) {
      this.cancel(slot);
      throw error;
    }
  }

  #startRun(slot, definition, start, run) {
    const timing = {
      duration: definition.duration_ms,
      iterations: definition.loop ? Infinity : 1,
      direction: definition.alternate ? "alternate" : start?.direction === "backwards" ? "reverse" : "normal",
      fill: "backwards",
    };
    const tracks = [...definition.tracks]
      .sort((first, second) => (TRANSFORMS[first.property] ?? 0) - (TRANSFORMS[second.property] ?? 0)
        || Number(second.property === "trim") - Number(first.property === "trim"))
      .map((track) => (start?.mirrored ? mirroredTrack(track) : track));
    if (slot === "controls.hide") {
      const total = definition.delay_ms + definition.duration_ms
        + Math.max(0, ...tracks.map((track) => staggerDelay(track.stagger_ms, this.#targets(run, slot, start, track.target).length - 1)));
      for (const node of this.#stage.holds()) {
        this.#animate(run, node, HELD, { duration: total, fill: "none" });
      }
    }
    const planned = tracks.flatMap((track) => this.#targets(run, slot, start, track.target).map((target, index) => ({
      target,
      track,
      delay: definition.delay_ms + staggerDelay(track.stagger_ms, index),
      pivots: Object.hasOwn(TRANSFORMS, track.property)
        ? (target.drawn ?? [target.node]).map((drawn) => [drawn, transformGeometry(target.node, drawn, track.origin)])
        : [],
    })));
    for (const { target, track, delay, pivots } of planned) {
      this.#track(run, slot, target, track, { ...timing, delay }, start, pivots);
    }
    if (run.animations.length === 0 && run.jobs.length === 0) {
      this.cancel(slot);
      return;
    }
    if (!run.loop) {
      const clocksOf = [...run.animations, ...run.jobs.map((job) => job.clock)];
      Promise.all(clocksOf.map((animation) => animation.finished)).then(() => {
        if (this.#runs.get(slot) === run) {
          this.cancel(slot);
        }
      }, () => {});
    }
    this.#evaluate();
  }

  #targets(run, slot, start, name) {
    let targets = run.targets.get(name);
    if (targets === undefined) {
      targets = this.#stage.targets(slot, start, name, run.definition);
      run.targets.set(name, targets);
      for (const target of targets) {
        run.nodes.push(target.node);
        if (target.restore) {
          run.restores.push(target.restore);
        }
      }
    }
    return targets;
  }

  #animate(run, node, keyframes, timing) {
    run.animations.push(node.animate(keyframes, timing));
  }

  #frames(run, node, track, timing, geometry, composite = "replace") {
    const keyframes = sampledKeyframes(track.keyframes,
      (from, to, amount) => interpolateValue(track.property, from, to, amount))
      .map(({ offset, value, easing }) => ({ offset, easing, ...declarations(track.property, value, geometry) }));
    this.#animate(run, node, keyframes, { ...timing, composite });
  }

  #script(run, node, timing, apply, restore) {
    const clock = node.animate([], timing);
    run.jobs.push({ clock, apply, restore });
  }

  #track(run, slot, target, track, timing, start, pivots) {
    const { node } = target;
    switch (track.property) {
      case "opacity":
        this.#frames(run, node, track, timing);
        break;
      case "translate":
      case "rotate":
      case "scale":
        for (const [drawn, geometry] of pivots) {
          this.#frames(run, drawn, track, timing, geometry, "add");
        }
        break;
      case "trim":
        for (const path of geometryNodes(node)) {
          run.trimmed.add(path);
          this.#frames(run, path, track, timing, { length: path.getTotalLength() });
        }
        break;
      case "dash_offset":
        for (const path of geometryNodes(node)) {
          this.#frames(run, path, track, timing, undefined, run.trimmed.has(path) ? "add" : "replace");
        }
        break;
      case "fill":
      case "stroke":
        for (const path of geometryNodes(node)) {
          if (this.#view.getComputedStyle(path)[track.property] !== "none") {
            this.#frames(run, path, track, timing);
          }
        }
        break;
      case "stop_color":
        for (const stop of gradientStops(node, track.stop)) {
          this.#frames(run, stop, track, timing);
        }
        break;
      case "stop_offset":
        for (const stop of gradientStops(node, track.stop)) {
          const before = stop.getAttribute("offset");
          this.#script(run, stop, timing,
            (position) => stop.setAttribute("offset", String(valueAt(track, position))),
            () => (before === null ? stop.removeAttribute("offset") : stop.setAttribute("offset", before)));
        }
        break;
      case "path":
        this.#morph(run, geometryNodes(node), track, timing, this.#shapesFor(slot, start, track));
        break;
      case "clip":
        this.#clip(run, node, track, timing, this.#shapesFor(slot, start, track));
        break;
      default:
    }
  }

  #endIcons(slot, start) {
    if (slot === "volume") {
      return { from: this.#stage.iconName(start?.from), to: this.#stage.iconName(start?.to) };
    }
    if (slot === "seek") {
      const drawn = start?.mirrored ? "seek_back" : "seek_forward";
      return { from: drawn, to: drawn };
    }
    const icons = SLOT_ICONS[slot] ?? [];
    return { from: icons[0], to: icons.at(-1) };
  }

  #shapesFor(slot, start, track) {
    const ends = this.#endIcons(slot, start);
    return track.keyframes.map(({ value }) => partShapes(value === "from" || value === "to"
      ? this.#stage.icon(ends[value])
      : this.#stage.drawing(value)));
  }

  #morph(run, paths, track, timing, sources) {
    for (const path of paths) {
      const part = path.getAttribute("data-part");
      const shapes = sources.map((source) => source.get(part));
      if (shapes.some((shape) => shape === undefined || !matchingShapes(shape, shapes[0]))) {
        continue;
      }
      this.#shape(run, path, track, timing, shapes);
    }
  }

  #shape(run, path, track, timing, shapes) {
    const keyframes = track.keyframes.map((keyframe, index) => ({ ...keyframe, value: shapes[index] }));
    const css = this.#view.CSS?.supports("d", "path(\"M0 0\")") === true;
    if (css) {
      this.#animate(run, path, sampledKeyframes(keyframes, interpolateShape)
        .map(({ offset, value, easing }) => ({ offset, easing, d: `path("${pathText(value)}")` })), timing);
      return;
    }
    const before = path.getAttribute("d");
    this.#script(run, path, timing, (position) => {
      const { index, amount } = segmentAt(keyframes, position);
      path.setAttribute("d", pathText(interpolateShape(keyframes[index].value, keyframes[index + 1].value, amount)));
    }, () => path.setAttribute("d", before));
  }

  #clip(run, node, track, timing, sources) {
    const document = node.ownerDocument;
    const svg = node.ownerSVGElement ?? node;
    clips += 1;
    const clip = document.createElementNS(SVG_NAMESPACE, "clipPath");
    clip.id = `lux-clip-${clips}`;
    const paths = [];
    for (const [part, first] of sources[0]) {
      const shapes = sources.map((source) => source.get(part));
      if (shapes.every((shape) => shape !== undefined && matchingShapes(shape, first))) {
        const path = document.createElementNS(SVG_NAMESPACE, "path");
        path.setAttribute("d", pathText(first));
        clip.append(path);
        paths.push({ path, shapes });
      }
    }
    if (paths.length === 0) {
      return;
    }
    const clipped = node === svg ? [...svg.children].filter((child) => !["defs", "clipPath"].includes(child.localName)) : [node];
    svg.append(clip);
    for (const element of clipped) {
      element.style.clipPath = `url(#${clip.id})`;
    }
    run.restores.push(() => {
      for (const element of clipped) {
        element.style.removeProperty("clip-path");
      }
      clip.remove();
    });
    for (const { path, shapes } of paths) {
      this.#shape(run, path, track, timing, shapes);
    }
  }

  #evaluate() {
    let pending = false;
    for (const run of this.#runs.values()) {
      for (const job of run.jobs) {
        const { progress } = job.clock.effect.getComputedTiming();
        if (progress === null) {
          job.restore();
        } else {
          job.apply(progress);
          pending = true;
        }
      }
    }
    if (pending && this.#frame === null) {
      this.#frame = this.#view.requestAnimationFrame(() => {
        this.#frame = null;
        this.#evaluate();
      });
    }
  }
}
