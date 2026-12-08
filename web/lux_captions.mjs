import { LuxBindingError } from "./lux.mjs";

const statusInvalidArgument = 1;
const statusInvalidHandle = 2;
const statusUnsupported = 3;
const statusBufferTooSmall = 4;

const frameSize = 24;
const initialTextCapacity = 4096;

function check(status, operation) {
  if (status !== 0) {
    throw new LuxBindingError(status, operation);
  }
}

function allocate(module, size) {
  const pointer = module._malloc(Math.max(size, 1));
  if (pointer === 0) {
    throw new RangeError("Unable to allocate WASM memory");
  }
  return pointer;
}

export class LuxCaptions {
  static create(player) {
    player.ensureLive();
    const module = player.module;
    if (typeof module._lux_player_take_caption_frame !== "function") {
      throw new LuxBindingError(statusUnsupported, "caption frames");
    }
    if (player.captions !== null && player.captions !== undefined) {
      return player.captions;
    }
    const captions = new LuxCaptions(player);
    player.captions = captions;
    return captions;
  }

  constructor(player) {
    this.player = player;
    this.module = player.module;
    this.released = false;
    this.version = 0;
    this.cached = null;
    this.framePointer = 0;
    this.sizePointer = 0;
    this.textPointer = 0;
    this.textCapacity = 0;
    try {
      this.framePointer = allocate(this.module, frameSize);
      this.sizePointer = allocate(this.module, 4);
      this.textPointer = allocate(this.module, initialTextCapacity);
      this.textCapacity = initialTextCapacity;
    } catch (error) {
      this.freeMemory();
      throw error;
    }
  }

  freeMemory() {
    for (const name of ["framePointer", "sizePointer", "textPointer"]) {
      if (this[name] !== 0) {
        this.module._free(this[name]);
        this[name] = 0;
      }
    }
    this.textCapacity = 0;
  }

  ensureLive() {
    if (this.released) {
      throw new LuxBindingError(statusInvalidHandle, "disposed caption access");
    }
  }

  take() {
    this.ensureLive();
    const module = this.module;
    module.HEAPU32[this.framePointer >>> 2] = frameSize;
    check(
      module._lux_player_take_caption_frame(this.player.handle, this.framePointer),
      "caption frame",
    );
    const base = this.framePointer >>> 2;
    const frame = Object.freeze({
      changed: module.HEAPU32[base + 1] !== 0,
      version: Number(module.HEAPU64[(this.framePointer + 8) >>> 3]),
      showing: module.HEAPU32[base + 4],
      cueCount: module.HEAPU32[base + 5],
    });
    this.version = frame.version;
    return frame;
  }

  read() {
    this.ensureLive();
    if (this.version === 0) {
      throw new LuxBindingError(statusInvalidArgument, "caption read before the first frame");
    }
    if (this.cached !== null && this.cached.version === this.version) {
      return this.cached.value;
    }
    const module = this.module;
    for (;;) {
      module.HEAPU32[this.sizePointer >>> 2] = this.textCapacity;
      const status = module._lux_player_read_caption_frame(
        this.player.handle, this.textPointer, this.sizePointer);
      if (status === statusBufferTooSmall) {
        this.reserveText(module.HEAPU32[this.sizePointer >>> 2]);
        continue;
      }
      check(status, "caption read");
      const text = module.UTF8ToString(this.textPointer, module.HEAPU32[this.sizePointer >>> 2]);
      const value = JSON.parse(text);
      this.cached = { version: this.version, value };
      return value;
    }
  }

  reserveText(size) {
    if (size <= this.textCapacity) {
      return;
    }
    const pointer = allocate(this.module, size);
    this.module._free(this.textPointer);
    this.textPointer = pointer;
    this.textCapacity = size;
  }

  release() {
    if (this.released) {
      return;
    }
    this.released = true;
    this.cached = null;
    if (this.player.captions === this) {
      this.player.captions = null;
    }
    this.freeMemory();
  }
}
