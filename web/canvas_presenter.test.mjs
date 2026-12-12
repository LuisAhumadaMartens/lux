import assert from "node:assert/strict";
import { test } from "node:test";
import { CanvasPresenter } from "./canvas_presenter.mjs";
import { FrameRegistry } from "./webcodecs_decoder.mjs";

function makeGl() {
  const allocations = { programs: [], textures: [] };
  const calls = { clear: [], drawArrays: [], texImage2D: [], viewport: [] };
  const gl = {
    CLAMP_TO_EDGE: 0x812f,
    COLOR_BUFFER_BIT: 0x4000,
    COMPILE_STATUS: 0x8b81,
    FRAGMENT_SHADER: 0x8b30,
    LINEAR: 0x2601,
    LINK_STATUS: 0x8b82,
    NO_ERROR: 0,
    RGBA: 0x1908,
    TEXTURE0: 0x84c0,
    TEXTURE_2D: 0x0de1,
    TEXTURE_MAG_FILTER: 0x2800,
    TEXTURE_MIN_FILTER: 0x2801,
    TEXTURE_WRAP_S: 0x2802,
    TEXTURE_WRAP_T: 0x2803,
    TRIANGLE_STRIP: 0x0005,
    UNPACK_FLIP_Y_WEBGL: 0x9240,
    UNSIGNED_BYTE: 0x1401,
    VERTEX_SHADER: 0x8b31,
    activeTexture() {},
    attachShader() {},
    bindTexture() {},
    clearColor() {},
    compileShader() {},
    createProgram() {
      const program = {};
      allocations.programs.push(program);
      return program;
    },
    createShader() {
      return {};
    },
    createTexture() {
      const texture = {};
      allocations.textures.push(texture);
      return texture;
    },
    deleteProgram() {},
    deleteShader() {},
    deleteTexture() {},
    getProgramParameter() {
      return true;
    },
    getShaderParameter() {
      return true;
    },
    getUniformLocation() {
      return {};
    },
    getError() {
      return this.NO_ERROR;
    },
    isContextLost() {
      return false;
    },
    linkProgram() {},
    pixelStorei() {},
    shaderSource() {},
    texParameteri() {},
    uniform1i() {},
    useProgram() {},
  };
  for (const [name, argsList] of Object.entries(calls)) {
    gl[name] = (...args) => argsList.push(args);
  }
  return { gl, allocations, calls };
}

function makeHarness({ webgl = true } = {}) {
  const { gl, allocations, calls } = makeGl();
  const drawn2d = [];
  const filled2d = [];
  const contexts = [];
  const context2d = {
    drawImage: (...args) => drawn2d.push(args),
    fillRect: (...args) => filled2d.push(args),
  };
  const canvas = new EventTarget();
  let box = { width: 320, height: 240 };
  let dpr = 2;
  Object.defineProperties(gl, {
    drawingBufferWidth: { get: () => canvas.width },
    drawingBufferHeight: { get: () => canvas.height },
  });
  Object.defineProperties(canvas, {
    clientWidth: { get: () => box.width },
    clientHeight: { get: () => box.height },
  });
  canvas.getBoundingClientRect = () => box;
  canvas.width = 300;
  canvas.height = 150;
  canvas.getContext = (type) => {
    contexts.push(type);
    if (type === "webgl2") return webgl ? gl : null;
    if (type === "2d") return context2d;
    return null;
  };

  let observeResize;
  class FakeResizeObserver {
    constructor(callback) {
      observeResize = callback;
    }
    observe(target) {
      assert.equal(target, canvas);
    }
    disconnect() {
      observeResize = undefined;
    }
  }

  const registry = new FrameRegistry();
  const pending = new Map();
  const ticks = [];
  let requestId = 0;
  let drawOnRestore;
  let restores = 0;
  const presenter = new CanvasPresenter({
    canvas,
    frameRegistry: registry,
    onTick: (...args) => ticks.push(args),
    onRestored() {
      restores += 1;
      drawOnRestore?.();
    },
    requestAnimationFrame(callback) {
      const id = requestId++;
      pending.set(id, callback);
      return id;
    },
    cancelAnimationFrame: (id) => pending.delete(id),
    ResizeObserver: FakeResizeObserver,
    devicePixelRatio: () => dpr,
  });

  return {
    allocations,
    calls,
    canvas,
    contexts,
    drawn2d,
    filled2d,
    gl,
    pending,
    presenter,
    registry,
    ticks,
    get restores() {
      return restores;
    },
    onRestore(callback) {
      drawOnRestore = callback;
    },
    resize(width, height) {
      box = { width, height };
      observeResize?.([{ target: canvas, contentRect: box }]);
    },
    setDevicePixelRatio(value) {
      dpr = value;
    },
    step(timestamp) {
      assert.equal(pending.size, 1);
      const [[id, callback]] = pending;
      pending.delete(id);
      callback(timestamp);
    },
  };
}

test("WebGL draws the registered frame with the requested display aspect ratio", () => {
  const harness = makeHarness();
  const { allocations, calls, canvas, contexts, gl, presenter, registry } = harness;
  const frame = {
    displayWidth: 1920,
    displayHeight: 1080,
    close: () => assert.fail("the presenter must leave the frame in the registry"),
  };
  const id = registry.add(frame);
  assert.equal(presenter.start(), true);
  assert.deepEqual(contexts, ["webgl2"]);
  assert.equal(presenter.draw(id + 1, 4, 3), false);
  assert.equal(calls.texImage2D.length, 0);
  assert.equal(presenter.draw(id, 16, 9), true);
  assert.deepEqual(calls.viewport.at(-1), [0, 60, 640, 360]);
  assert.equal(presenter.draw(id, 1, 1), true);

  assert.deepEqual([canvas.width, canvas.height], [640, 480]);
  assert.equal(allocations.textures.length, 1);
  assert.deepEqual(calls.texImage2D, Array(2).fill([
    gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, frame,
  ]));
  assert.deepEqual(calls.drawArrays, Array(2).fill([gl.TRIANGLE_STRIP, 0, 4]));
  assert.deepEqual(calls.viewport.at(-1), [80, 0, 480, 480]);
  presenter.stop();
  assert.equal(registry.get(id), frame);
});

test("the frame loop reports the median of the last eight intervals and cancels on stop", () => {
  const { pending, presenter, step, ticks } = makeHarness();
  assert.equal(presenter.start(), true);
  assert.equal(pending.size, 1);
  assert.ok(pending.has(0));
  assert.equal(ticks.length, 0);

  let timestamp = 100;
  step(timestamp);
  assert.deepEqual(ticks[0], [100, 0]);
  const intervals = [9, 10, 11, 12, 13, 14, 80, 16, 17];
  for (const interval of intervals) {
    timestamp += interval;
    step(timestamp);
  }

  assert.equal(ticks.length, intervals.length + 1);
  assert.deepEqual(ticks.at(-2), [timestamp - 17, 12.5]);
  assert.deepEqual(ticks.at(-1), [timestamp, 13.5]);
  presenter.stop();
  assert.equal(pending.size, 0);
});

test("the 2D fallback fits the frame to the resized backing store in device pixels", () => {
  const harness = makeHarness({ webgl: false });
  const { canvas, contexts, drawn2d, filled2d, presenter, registry } = harness;
  const frame = {};
  const id = registry.add(frame);
  assert.equal(presenter.start(), true);
  assert.deepEqual(contexts, ["webgl2", "2d"]);

  harness.resize(160, 90);
  assert.deepEqual(presenter.displayBox(), { width: 320, height: 180 });
  assert.equal(presenter.draw(id, 4, 3), true);
  assert.deepEqual([canvas.width, canvas.height], [320, 180]);
  assert.deepEqual(drawn2d.at(-1), [frame, 40, 0, 240, 180]);
  assert.deepEqual(filled2d.at(-1), [0, 0, 320, 180]);

  harness.setDevicePixelRatio(1);
  assert.deepEqual(presenter.displayBox(), { width: 160, height: 90 });
  assert.equal(presenter.draw(id, 4, 3), true);
  assert.deepEqual([canvas.width, canvas.height], [160, 90]);
  assert.deepEqual(drawn2d.at(-1), [frame, 20, 0, 120, 90]);

  presenter.clear();
  assert.deepEqual(filled2d.at(-1), [0, 0, 160, 90]);
  assert.equal(drawn2d.length, 2);
  presenter.stop();
});

test("context loss refuses draws while ticks continue and restore can immediately redraw", () => {
  const harness = makeHarness();
  const { allocations, calls, canvas, presenter, registry, step, ticks } = harness;
  const id = registry.add({});
  assert.equal(presenter.start(), true);
  assert.equal(presenter.draw(id, 4, 3), true);
  assert.equal(calls.texImage2D.length, 1);
  assert.equal(allocations.textures.length, 1);

  const loss = new Event("webglcontextlost", { cancelable: true });
  canvas.dispatchEvent(loss);
  assert.equal(loss.defaultPrevented, true);
  assert.equal(presenter.draw(id, 4, 3), false);
  assert.equal(calls.texImage2D.length, 1);
  step(100);
  assert.equal(ticks.length, 1);

  harness.onRestore(() => assert.equal(presenter.draw(id, 4, 3), true));
  canvas.dispatchEvent(new Event("webglcontextrestored"));
  assert.equal(harness.restores, 1);
  assert.equal(allocations.programs.length, 2);
  assert.equal(allocations.textures.length, 2);
  assert.equal(calls.texImage2D.length, 2);

  presenter.stop();
  canvas.dispatchEvent(new Event("webglcontextrestored"));
  assert.equal(harness.restores, 1);
});

test("stopping before the first tick cancels animation frame identifier zero", () => {
  const { calls, pending, presenter, registry } = makeHarness();
  const id = registry.add({});
  assert.equal(presenter.start(), true);
  assert.ok(pending.has(0));
  presenter.stop();
  assert.equal(pending.size, 0);
  assert.equal(presenter.draw(id, 4, 3), false);
  assert.equal(calls.texImage2D.length, 0);
});

test("a texture upload error refuses the frame and later draws can recover", () => {
  const { calls, gl, presenter, registry } = makeHarness();
  const id = registry.add({});
  assert.equal(presenter.start(), true);
  gl.getError = () => 0x0502;
  assert.equal(presenter.draw(id, 4, 3), false);
  assert.equal(calls.texImage2D.length, 1);
  assert.equal(calls.drawArrays.length, 0);

  gl.getError = () => gl.NO_ERROR;
  assert.equal(presenter.draw(id, 4, 3), true);
  assert.equal(calls.drawArrays.length, 1);
  presenter.stop();
});
