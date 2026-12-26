import assert from "node:assert/strict";
import { test } from "node:test";

import {
  declarations, easingCss, easingProgress, interpolateShape, interpolateValue, matchingShapes, mirroredTrack,
  partShapes, pathText, sampledKeyframes, shapeOf, staggerDelay, valueAt,
} from "./theme_motion.mjs";

function near(actual, expected, tolerance = 1e-6) {
  assert.ok(Math.abs(actual - expected) <= tolerance, `${actual} is not ${expected}`);
}

const keyframes = (values, easing = { kind: "linear" }) =>
  values.map((value, index) => ({ offset: index / (values.length - 1), value, easing }));

test("eases as the resolver does", () => {
  near(easingProgress({ kind: "linear" }, 0.3), 0.3);
  const curve = { kind: "curve", curve: [0.25, 0.1, 0.25, 1] };
  near(easingProgress(curve, 0.5), 0.8024, 1e-4);
  assert.equal(easingProgress(curve, -1), 0);
  assert.equal(easingProgress(curve, 2), 1);
  const spring = { kind: "samples", samples: [0, 0.5, 1.2, 1] };
  near(easingProgress(spring, 0.5), 0.85);
  near(easingProgress(spring, 2 / 3), 1.2);
  assert.equal(easingProgress(spring, 1), 1);
  assert.equal(easingCss(curve), "cubic-bezier(0.25, 0.1, 0.25, 1)");
  assert.equal(easingCss(spring), "linear");
});

test("reads a track at any position of its keyframes", () => {
  const track = { property: "translate", keyframes: [
    { offset: 0, value: [0, 1], easing: { kind: "linear" } },
    { offset: 0.5, value: [1, 0], easing: { kind: "linear" } },
    { offset: 1, value: [2, 0], easing: { kind: "linear" } },
  ] };
  assert.deepEqual(valueAt(track, 0.25), [0.5, 0.5]);
  assert.deepEqual(valueAt(track, 0.75), [1.5, 0]);
  assert.deepEqual(valueAt(track, 1), [2, 0]);
  const colour = (red) => ({ space: "display-p3", red, green: 0, blue: 0, alpha: 1 });
  assert.deepEqual(interpolateValue("fill", colour(0), colour(1), 0.25), colour(0.25));
});

test("turns a sampled easing into linear keyframes", () => {
  const sampled = sampledKeyframes(keyframes([0, 10], { kind: "samples", samples: [0, 1.5, 1] }),
    (from, to, amount) => interpolateValue("opacity", from, to, amount));
  assert.deepEqual(sampled.map(({ offset, value, easing }) => [offset, value, easing]),
    [[0, 0, "linear"], [0.5, 15, "linear"], [1, 10, "linear"]]);
});

test("normalises outlines so that lines and curves morph into each other", () => {
  const line = shapeOf([["M", 0, 0], ["L", 3, 0], ["Z"]]);
  const cubic = shapeOf([["M", 0, 0], ["C", 0, 3, 3, 3, 3, 0], ["Z"]]);
  assert.equal(line.operations, "MCZ");
  assert.ok(matchingShapes(line, cubic));
  assert.equal(pathText(line), ["M0 0", "C1 0 2 0 3 0", "Z"].join(""));
  assert.equal(pathText(interpolateShape(line, cubic, 0.5)), ["M0 0", "C0.5 1.5 2.5 1.5 3 0", "Z"].join(""));
});

test("names parts by identifier, else by their order among shapes", () => {
  const shapes = partShapes({ nodes: [
    { element: "svg", attributes: {} },
    { element: "path", attributes: {}, commands: [["M", 0, 0]] },
    { element: "path", attributes: { id: "arc" }, commands: [["M", 1, 1]] },
    { element: "path", attributes: {}, commands: [["M", 2, 2]] },
  ] });
  assert.deepEqual([...shapes.keys()], ["#0", "arc", "#2"]);
  assert.equal(partShapes(undefined).size, 0);
});

test("caps a stagger and mirrors horizontal offsets and origins", () => {
  assert.equal(staggerDelay(100, 2), 200);
  assert.equal(staggerDelay(100, 9), 400);
  const mirrored = mirroredTrack({ property: "translate", origin: [0.2, 0.3], keyframes: keyframes([[0.5, 1], [0, 0]]) });
  assert.deepEqual(mirrored.origin, [0.8, 0.3]);
  assert.deepEqual(mirrored.keyframes[0].value, [-0.5, 1]);
  const turned = { property: "rotate", origin: [0, 0], keyframes: keyframes([90, 0]) };
  assert.equal(mirroredTrack(turned).keyframes, turned.keyframes);
});

test("writes each property as a CSS declaration", () => {
  const geometry = { size: [100, 50], origin: [10, 20], length: 40 };
  assert.deepEqual(declarations("translate", [0.5, -1], geometry),
    { transform: "translate(50px, -50px)", transformOrigin: "0 0" });
  assert.equal(declarations("scale", [2, 1], geometry).transform,
    "translate(10px, 20px) scale(2, 1) translate(-10px, -20px)");
  assert.deepEqual(declarations("trim", [0.25, 0.75], geometry),
    { strokeDasharray: "20px 80px", strokeDashoffset: "-10px" });
  assert.deepEqual(declarations("stroke", { space: "srgb", red: 1, green: 0, blue: 0, alpha: 1 }),
    { stroke: "rgb(100% 0% 0%)" });
});
