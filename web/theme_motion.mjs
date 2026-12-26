import { cssColor } from "./theme_values.mjs";

export const MAX_STAGGER_MS = 400;

const BISECTION_STEPS = 48;
const COLOUR_CHANNELS = Object.freeze(["red", "green", "blue", "alpha"]);
const COLOUR_PROPERTIES = new Set(["fill", "stroke", "stop_color"]);
const NAMED_PROPERTIES = new Set(["path", "clip"]);

function cubicAt(first, second, parameter) {
  const inverse = 1 - parameter;
  return 3 * inverse * inverse * parameter * first + 3 * inverse * parameter * parameter * second
    + parameter * parameter * parameter;
}

export function easingProgress(easing, progress) {
  if (easing?.kind === "curve") {
    const [x1, y1, x2, y2] = easing.curve;
    if (progress <= 0) {
      return 0;
    }
    if (progress >= 1) {
      return 1;
    }
    let low = 0;
    let high = 1;
    for (let step = 0; step < BISECTION_STEPS; step += 1) {
      const middle = (low + high) / 2;
      if (cubicAt(x1, x2, middle) < progress) {
        low = middle;
      } else {
        high = middle;
      }
    }
    return cubicAt(y1, y2, (low + high) / 2);
  }
  if (easing?.kind === "samples" && easing.samples.length > 0) {
    const { samples } = easing;
    const position = Math.min(Math.max(progress, 0), 1) * (samples.length - 1);
    const index = Math.floor(position);
    if (index + 1 >= samples.length) {
      return samples.at(-1);
    }
    return samples[index] + (samples[index + 1] - samples[index]) * (position - index);
  }
  return progress;
}

export function easingCss(easing) {
  return easing?.kind === "curve" ? `cubic-bezier(${easing.curve.join(", ")})` : "linear";
}

function mix(from, to, amount) {
  return from + (to - from) * amount;
}

export function interpolateValue(property, from, to, amount) {
  if (COLOUR_PROPERTIES.has(property)) {
    return {
      space: from.space,
      ...Object.fromEntries(COLOUR_CHANNELS.map((channel) => [channel, mix(from[channel], to[channel], amount)])),
    };
  }
  if (NAMED_PROPERTIES.has(property)) {
    return amount < 1 ? from : to;
  }
  return Array.isArray(from) ? from.map((value, index) => mix(value, to[index], amount)) : mix(from, to, amount);
}

export function segmentAt(keyframes, position) {
  let index = 0;
  while (index + 2 < keyframes.length && position > keyframes[index + 1].offset) {
    index += 1;
  }
  const first = keyframes[index];
  const second = keyframes[index + 1];
  const span = second.offset - first.offset;
  const local = span <= 0 ? 1 : Math.min(Math.max((position - first.offset) / span, 0), 1);
  return { index, amount: easingProgress(first.easing, local) };
}

export function valueAt(track, position) {
  const { index, amount } = segmentAt(track.keyframes, position);
  return interpolateValue(track.property, track.keyframes[index].value, track.keyframes[index + 1].value, amount);
}

export function sampledKeyframes(keyframes, interpolate) {
  const result = [];
  keyframes.forEach((keyframe, index) => {
    const next = keyframes[index + 1];
    const { easing } = keyframe;
    if (next === undefined || easing?.kind !== "samples" || easing.samples.length < 3) {
      result.push({ offset: keyframe.offset, value: keyframe.value, easing: easingCss(easing) });
      return;
    }
    const last = easing.samples.length - 1;
    easing.samples.slice(0, last).forEach((sample, step) => {
      result.push({
        offset: mix(keyframe.offset, next.offset, step / last),
        value: step === 0 ? keyframe.value : interpolate(keyframe.value, next.value, sample),
        easing: "linear",
      });
    });
  });
  return result;
}

function cubicFromLine([x0, y0], [x, y]) {
  return [mix(x0, x, 1 / 3), mix(y0, y, 1 / 3), mix(x0, x, 2 / 3), mix(y0, y, 2 / 3), x, y];
}

export function shapeOf(commands) {
  const operations = [];
  const numbers = [];
  let current = [0, 0];
  let start = [0, 0];
  for (const [operation, ...values] of commands) {
    if (operation === "M") {
      current = [values[0], values[1]];
      start = current;
      operations.push("M");
      numbers.push(...current);
    } else if (operation === "L" || operation === "C") {
      const cubic = operation === "L" ? cubicFromLine(current, values) : values;
      current = [cubic[4], cubic[5]];
      operations.push("C");
      numbers.push(...cubic);
    } else if (operation === "Z") {
      current = start;
      operations.push("Z");
    }
  }
  return { operations: operations.join(""), numbers };
}

export function pathText({ operations, numbers }) {
  let used = 0;
  const take = (count) => numbers.slice(used, used += count).map((value) => Math.round(value * 1000) / 1000).join(" ");
  return [...operations].map((operation) => {
    if (operation === "M") {
      return `M${take(2)}`;
    }
    return operation === "C" ? `C${take(6)}` : "Z";
  }).join("");
}

export function matchingShapes(first, second) {
  return first.operations === second.operations;
}

export function interpolateShape(from, to, amount) {
  return {
    operations: from.operations,
    numbers: from.numbers.map((value, index) => mix(value, to.numbers[index], amount)),
  };
}

export function partShapes(drawing) {
  const shapes = new Map();
  let ordinal = 0;
  for (const node of drawing?.nodes ?? []) {
    if (Array.isArray(node.commands) && node.commands.length > 0) {
      shapes.set(node.attributes?.id ?? `#${ordinal}`, shapeOf(node.commands));
      ordinal += 1;
    }
  }
  return shapes;
}

export function staggerDelay(staggerMs, index) {
  return Math.min(staggerMs * index, MAX_STAGGER_MS);
}

export function mirroredTrack(track) {
  return {
    ...track,
    origin: [1 - track.origin[0], track.origin[1]],
    keyframes: track.property === "translate"
      ? track.keyframes.map((keyframe) => ({ ...keyframe, value: [-keyframe.value[0], keyframe.value[1]] }))
      : track.keyframes,
  };
}

export function transformText(property, value, { origin, size }) {
  if (property === "translate") {
    return `translate(${value[0] * size[0]}px, ${value[1] * size[1]}px)`;
  }
  const change = property === "rotate" ? `rotate(${value}deg)` : `scale(${value[0]}, ${value[1]})`;
  return `translate(${origin[0]}px, ${origin[1]}px) ${change} translate(${-origin[0]}px, ${-origin[1]}px)`;
}

export function declarations(property, value, geometry) {
  switch (property) {
    case "opacity":
      return { opacity: String(value) };
    case "translate":
    case "rotate":
    case "scale":
      return { transform: transformText(property, value, geometry), transformOrigin: "0 0" };
    case "trim": {
      const [start, end] = value.map((fraction) => Math.min(Math.max(fraction, 0), 1));
      const drawn = Math.max(end - start, 0) * geometry.length;
      return {
        strokeDasharray: `${drawn}px ${geometry.length * 2}px`,
        strokeDashoffset: `${-start * geometry.length}px`,
      };
    }
    case "dash_offset":
      return { strokeDashoffset: `${value}px` };
    case "fill":
      return { fill: cssColor(value) };
    case "stroke":
      return { stroke: cssColor(value) };
    case "stop_color":
      return { stopColor: cssColor(value) };
    default:
      return {};
  }
}
