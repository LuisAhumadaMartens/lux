import assert from "node:assert/strict";
import { test } from "node:test";

import { LuxBindingError } from "./lux.mjs";
import { LuxCaptions } from "./lux_captions.mjs";

function createModule({ supported = true, documents }) {
  const memory = new ArrayBuffer(64 * 1024);
  const heapBytes = new Uint8Array(memory);
  const module = {
    HEAPU8: heapBytes,
    HEAPU32: new Uint32Array(memory),
    HEAPU64: new BigUint64Array(memory),
    nextAddress: 64,
    allocations: new Map(),
    takes: 0,
    reads: 0,
    index: 0,
    _malloc(size) {
      const pointer = (this.nextAddress + 7) & ~7;
      this.nextAddress = pointer + size;
      this.allocations.set(pointer, size);
      return pointer;
    },
    _free(pointer) { this.allocations.delete(pointer); },
    UTF8ToString(pointer, length) {
      return Buffer.from(heapBytes.subarray(pointer, pointer + length)).toString("utf8");
    },
  };
  if (supported) {
    module._lux_player_take_caption_frame = (handle, frame) => {
      assert.equal(handle, 7n);
      assert.equal(module.HEAPU32[frame >>> 2], 24);
      module.takes += 1;
      const document = documents[module.index];
      module.HEAPU32[(frame >>> 2) + 1] = module.takes === 1 || module.index > 0 ? 1 : 0;
      module.HEAPU64[(frame + 8) >>> 3] = BigInt(document.version);
      module.HEAPU32[(frame >>> 2) + 4] = document.showing;
      module.HEAPU32[(frame >>> 2) + 5] = document.cues.length;
      return 0;
    };
    module._lux_player_read_caption_frame = (handle, json, size) => {
      assert.equal(handle, 7n);
      module.reads += 1;
      const bytes = Buffer.from(JSON.stringify(documents[module.index]), "utf8");
      const capacity = module.HEAPU32[size >>> 2];
      module.HEAPU32[size >>> 2] = bytes.length;
      if (capacity < bytes.length) {
        return 4;
      }
      heapBytes.set(bytes, json);
      return 0;
    };
  }
  return module;
}

function createPlayer(module) {
  return { module, handle: 7n, captions: null, ensureLive() {} };
}

const empty = { version: 1, showing: 0, cues: [] };

test("a frame reports the version, the showing tracks and the cue count", () => {
  const module = createModule({ documents: [{ version: 3, showing: 2, cues: [{}, {}] }] });
  const captions = LuxCaptions.create(createPlayer(module));
  const frame = captions.take();
  assert.deepEqual({ ...frame }, { changed: true, version: 3, showing: 2, cueCount: 2 });
  assert.throws(() => { frame.version = 4; }, TypeError);
});

test("the document is parsed once per version", () => {
  const module = createModule({ documents: [empty] });
  const captions = LuxCaptions.create(createPlayer(module));
  captions.take();
  const first = captions.read();
  assert.equal(captions.read(), first);
  assert.equal(module.reads, 1);
  captions.take();
  assert.equal(captions.read(), first);
  assert.equal(module.reads, 1);
});

test("a changed version reads again and a large document grows the buffer", () => {
  const big = { version: 2, showing: 1, cues: [], filler: "x".repeat(10000) };
  const module = createModule({ documents: [empty, big] });
  const captions = LuxCaptions.create(createPlayer(module));
  captions.take();
  captions.read();
  module.index = 1;
  captions.take();
  assert.equal(captions.read().filler.length, 10000);
  assert.ok(captions.textCapacity >= 10000);
});

test("reading before the first frame is refused", () => {
  const captions = LuxCaptions.create(createPlayer(createModule({ documents: [empty] })));
  assert.throws(() => captions.read(), (error) => error instanceof LuxBindingError && error.status === 1);
});

test("a module without the functions reports unsupported", () => {
  const player = createPlayer(createModule({ supported: false, documents: [empty] }));
  assert.throws(() => LuxCaptions.create(player), (error) => error instanceof LuxBindingError && error.status === 3);
});

test("a player has one caption binding and releasing it frees its memory", () => {
  const module = createModule({ documents: [empty] });
  const player = createPlayer(module);
  const captions = LuxCaptions.create(player);
  assert.equal(LuxCaptions.create(player), captions);
  assert.equal(module.allocations.size, 3);
  captions.release();
  assert.equal(module.allocations.size, 0);
  assert.equal(player.captions, null);
  assert.throws(() => captions.take(), (error) => error instanceof LuxBindingError && error.status === 2);
  captions.release();
});
