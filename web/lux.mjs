import { settingKinds } from "./generated/settings.mjs";
import { alternateSourceFor, applyMediaOutputSetting, offerMediaOutput } from "./media_output.mjs";

const eventNames = [
  "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled",
  "loadedmetadata", "loadeddata", "canplay", "canplaythrough", "playing",
  "waiting", "seeking", "seeked", "ended", "durationchange", "timeupdate",
  "play", "pause", "ratechange", "resize", "volumechange", "warning"
];

const capReasonNames = ["display", "decode", "setting"];
const pumpIntervalMs = 8;
const faultCatalogueCode = 8003;
const faultMediaErrorCode = 3;

const livePlayers = new FinalizationRegistry(({ handle, token }) => {
  LuxPlayer.instances.delete(token);
  console.warn(`Lux player handle ${handle} was not disposed`);
});

export class LuxBindingError extends Error {
  constructor(status, operation) {
    super(`Lux ${operation} failed with status ${status}`);
    this.name = "LuxBindingError";
    this.status = status;
  }
}

export class LuxMediaError extends Error {
  constructor(code, message) {
    super(message);
    this.name = "MediaError";
    this.code = mapMediaErrorCode(code);
  }
}

export function mapMediaErrorCode(code) {
  if (Number.isInteger(code) && code >= 1 && code <= 4) {
    return code;
  }
  throw new RangeError(`Unknown MediaError code ${code}`);
}

export function mapErrorCategory(category) {
  const codes = {
    network: 2,
    ads: 2,
    manifest: 4,
    demux: 3,
    decode: 3,
    drm: 3,
    text: 3,
    player: 3
  };
  const code = codes[category];
  if (code === undefined) {
    throw new RangeError(`Unknown Lux error category ${category}`);
  }
  return code;
}

export function setRequestHook(module, hook) {
  if (!module || (hook !== null && typeof hook !== "function")) {
    throw new TypeError("request hook must be a function or null");
  }
  module.LuxRequestHook = hook;
}

function describeFault(error) {
  const name = typeof error?.name === "string" && error.name !== "" ? error.name : "Error";
  const text = typeof error?.message === "string" && error.message !== "" ? error.message : String(error);
  return `LUX-${faultCatalogueCode}: Player invariant failed: ${name}: ${text}`;
}

function forward(module, name, count, a, b, c, d, e, f, g, h, i) {
  switch (count) {
    case 0: return module[name]();
    case 1: return module[name](a);
    case 2: return module[name](a, b);
    case 3: return module[name](a, b, c);
    case 4: return module[name](a, b, c, d);
    case 5: return module[name](a, b, c, d, e);
    case 6: return module[name](a, b, c, d, e, f);
    case 7: return module[name](a, b, c, d, e, f, g);
    case 8: return module[name](a, b, c, d, e, f, g, h);
    default: return module[name](a, b, c, d, e, f, g, h, i);
  }
}

function guardExport(module, name, arity, onFault, faulted) {
  const refuse = () => {
    const existing = faulted();
    if (existing !== null) {
      throw existing;
    }
  };
  switch (arity) {
    case 1:
      return function (a) {
        refuse();
        try { return module[name](a); } catch (error) { throw onFault(error); }
      };
    case 2:
      return function (a, b) {
        refuse();
        try { return module[name](a, b); } catch (error) { throw onFault(error); }
      };
    case 3:
      return function (a, b, c) {
        refuse();
        try { return module[name](a, b, c); } catch (error) { throw onFault(error); }
      };
    case 4:
      return function (a, b, c, d) {
        refuse();
        try { return module[name](a, b, c, d); } catch (error) { throw onFault(error); }
      };
    case 5:
      return function (a, b, c, d, e) {
        refuse();
        try { return module[name](a, b, c, d, e); } catch (error) { throw onFault(error); }
      };
    case 6:
      return function (a, b, c, d, e, f) {
        refuse();
        try { return module[name](a, b, c, d, e, f); } catch (error) { throw onFault(error); }
      };
    default:
      return function (a, b, c, d, e, f, g, h, i) {
        refuse();
        try {
          return forward(module, name, arguments.length, a, b, c, d, e, f, g, h, i);
        } catch (error) {
          throw onFault(error);
        }
      };
  }
}

function guardModule(module, onFault, faulted) {
  const guarded = Object.create(module);
  for (const name of Object.keys(module)) {
    const original = module[name];
    if (name.startsWith("_lux_") && typeof original === "function") {
      guarded[name] = guardExport(module, name, original.length, onFault, faulted);
    }
  }
  return guarded;
}

function check(module, status, operation) {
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

function writeString(module, value) {
  const size = module.lengthBytesUTF8(value);
  const pointer = allocate(module, size + 1);
  try {
    module.stringToUTF8(value, pointer, size + 1);
  } catch (error) {
    module._free(pointer);
    throw error;
  }
  return { pointer, size };
}

function settingKind(key) {
  return typeof key === "string" && Object.hasOwn(settingKinds, key) ? settingKinds[key] : undefined;
}

function encodeSetting(key, value) {
  const kind = settingKind(key);
  switch (kind) {
    case undefined:
      return value;
    case "boolean":
      if (typeof value !== "boolean") {
        throw new TypeError(`Setting ${key} requires a boolean`);
      }
      return value ? "true" : "false";
    case "integer":
    case "duration":
    case "byte_size":
      if (!Number.isSafeInteger(value)) {
        throw new TypeError(`Setting ${key} requires a safe integer`);
      }
      return String(value);
    case "double":
      if (typeof value !== "number" || !Number.isFinite(value)) {
        throw new TypeError(`Setting ${key} requires a finite number`);
      }
      return String(value);
    case "string_list":
      if (!Array.isArray(value) || value.some((entry) => typeof entry !== "string" || entry === "" || entry.includes(","))) {
        throw new TypeError(`Setting ${key} requires an array of non-empty strings without commas`);
      }
      return value.join(",");
    default:
      if (typeof value !== "string") {
        throw new TypeError(`Setting ${key} requires a string`);
      }
      return value;
  }
}

function decodeSetting(key, text) {
  switch (settingKind(key)) {
    case undefined:
    case "enum":
    case "string":
      return text;
    case "boolean":
      return text === "true";
    case "string_list":
      return text === "" ? [] : text.split(",");
    default:
      return Number(text);
  }
}

function readString(module, handle, functionName, value) {
  const sizePointer = allocate(module, 4);
  let input = null;
  let output = 0;
  try {
    input = value === undefined ? null : writeString(module, value);
    module.HEAPU32[sizePointer >>> 2] = 0;
    const firstStatus = input === null
      ? module[functionName](handle, 0, sizePointer)
      : module[functionName](handle, input.pointer, input.size, 0, sizePointer);
    if (firstStatus !== 0 && firstStatus !== 4) {
      check(module, firstStatus, functionName);
    }
    const size = module.HEAPU32[sizePointer >>> 2];
    output = allocate(module, size + 1);
    module.HEAPU32[sizePointer >>> 2] = size;
    const finalStatus = input === null
      ? module[functionName](handle, output, sizePointer)
      : module[functionName](handle, input.pointer, input.size, output, sizePointer);
    check(module, finalStatus, functionName);
    return module.UTF8ToString(output, size);
  } finally {
    if (input !== null && input !== undefined) {
      module._free(input.pointer);
    }
    if (output !== 0) {
      module._free(output);
    }
    module._free(sizePointer);
  }
}

function readHandleString(module, handle, functionName) {
  const sizePointer = allocate(module, 4);
  let output = 0;
  try {
    module.HEAPU32[sizePointer >>> 2] = 0;
    const status = module[functionName](handle, 0, sizePointer);
    if (status !== 0 && status !== 4) {
      check(module, status, functionName);
    }
    const size = module.HEAPU32[sizePointer >>> 2];
    output = allocate(module, size + 1);
    module.HEAPU32[sizePointer >>> 2] = size;
    check(module, module[functionName](handle, output, sizePointer), functionName);
    return module.UTF8ToString(output, size);
  } finally {
    if (output !== 0) {
      module._free(output);
    }
    module._free(sizePointer);
  }
}

export class LuxPlayer extends EventTarget {
  static nextToken = 1;
  static create(module, options = {}) {
    const mediaOutput = options.video ? offerMediaOutput(module, options.video) : null;
    let version = 0;
    let config = 0;
    let handlePointer = 0;
    let notifyPointer = 0;
    try {
      version = allocate(module, 12);
      config = allocate(module, 12);
      handlePointer = allocate(module, 8);
      if (module._lux_c_api_version() !== 1) {
        throw new LuxBindingError(3, "version negotiation");
      }
      module.HEAPU32[version >>> 2] = 12;
      module.HEAPU32[(version >>> 2) + 1] = 1;
      module.HEAPU32[(version >>> 2) + 2] = 0;
      check(module, module._lux_negotiate_version(version), "version negotiation");
      module.HEAPU32[config >>> 2] = 12;
      notifyPointer = module.addFunction((userData) => {
        if (userData !== 0) {
          const player = LuxPlayer.instances.get(userData)?.deref();
          player?.scheduleDrain();
          player?.ui?.scheduleFrame();
        }
      }, "vi");
      module.HEAPU32[(config >>> 2) + 1] = notifyPointer;
      const token = LuxPlayer.nextToken++;
      module.HEAPU32[(config >>> 2) + 2] = token;
      module.HEAPU32[handlePointer >>> 2] = 0;
      module.HEAPU32[(handlePointer >>> 2) + 1] = 0;
      check(module, module._lux_player_create(config, handlePointer), "player creation");
      const handle = module.HEAPU64[handlePointer >>> 3];
      const player = new LuxPlayer(module, handle, notifyPointer, token);
      player.mediaOutput = mediaOutput;
      livePlayers.register(player, { handle, token }, player);
      return player;
    } catch (error) {
      if (notifyPointer !== 0) {
        module.removeFunction(notifyPointer);
      }
      throw error;
    } finally {
      if (mediaOutput !== null) {
        module.LuxMediaOutputs.discard();
        module.LuxFrameOutputs.discardCanvas();
      }
      module._free(version);
      module._free(config);
      module._free(handlePointer);
    }
  }

  static instances = new Map();

  constructor(module, handle, notifyPointer, token) {
    super();
    this.handle = handle;
    this.notifyPointer = notifyPointer;
    this.token = token;
    this.disposed = false;
    this.drainPending = false;
    this.pendingPlays = new Map();
    this.nextPlayId = 1n;
    this.draining = false;
    this.yielding = false;
    this.deferredEvent = null;
    this.mediaOutput = null;
    this.pumpTimer = null;
    this.ui = null;
    this.captions = null;
    this.fault = null;
    this.rawModule = module;
    this.module = guardModule(module, (error) => this.reportFault(error), () => this.fault);
    LuxPlayer.instances.set(token, new WeakRef(this));
  }

  get faulted() {
    return this.fault !== null;
  }

  reportFault(error) {
    if (this.fault !== null) {
      return this.fault;
    }
    const fault = new LuxMediaError(faultMediaErrorCode, describeFault(error));
    fault.cause = error;
    fault.luxCode = faultCatalogueCode;
    this.fault = fault;
    if (this.pumpTimer !== null) {
      clearInterval(this.pumpTimer);
      this.pumpTimer = null;
    }
    this.deferredEvent = null;
    const rejection = new DOMException(fault.message, "NotSupportedError");
    rejection.cause = fault;
    for (const pending of this.pendingPlays.values()) {
      pending.failed = true;
      pending.reject(rejection);
    }
    this.pendingPlays.clear();
    this.ui?.release();
    this.captions?.release();
    queueMicrotask(() => {
      this.dispatchEvent(new CustomEvent("error", {
        detail: { type: "error", sequence: 0n, currentTime: Number.NaN, duration: Number.NaN, error: fault }
      }));
    });
    return fault;
  }

  ensurePump() {
    if (this.pumpTimer !== null || this.disposed || this.fault !== null) {
      return;
    }
    const reference = new WeakRef(this);
    const timer = setInterval(() => {
      const player = reference.deref();
      if (player === undefined || player.disposed || player.fault !== null) {
        clearInterval(timer);
        return;
      }
      player.scheduleDrain();
    }, pumpIntervalMs);
    timer.unref?.();
    this.pumpTimer = timer;
  }

  dispose() {
    if (this.disposed) {
      return;
    }
    if (this.fault === null) {
      check(this.module, this.module._lux_player_destroy(this.handle), "player destruction");
    } else {
      try {
        this.rawModule._lux_player_destroy(this.handle);
      } catch {
        this.rawModule = null;
      }
    }
    this.cancelPendingPlay("AbortError", "Player was disposed before playback began");
    this.disposed = true;
    this.ui?.release();
    this.captions?.release();
    if (this.pumpTimer !== null) {
      clearInterval(this.pumpTimer);
      this.pumpTimer = null;
    }
    LuxPlayer.instances.delete(this.token);
    livePlayers.unregister(this);
    this.module.removeFunction(this.notifyPointer);
  }

  load() {
    this.ensurePump();
    this.call("_lux_player_load", "load");
    this.deferredEvent = null;
  }
  play() {
    this.ensureLive();
    this.ensurePump();
    return new Promise((resolve, reject) => {
      const id = this.nextPlayId;
      this.nextPlayId = BigInt.asUintN(64, id + 1n);
      while (this.pendingPlays.has(this.nextPlayId)) {
        this.nextPlayId = BigInt.asUintN(64, this.nextPlayId + 1n);
      }
      this.pendingPlays.set(id, { resolve, reject });
      try {
        check(this.module, this.module._lux_player_play_with_id(this.handle, id), "play");
      } catch (error) {
        this.pendingPlays.delete(id);
        reject(error);
      }
    });
  }
  pause() {
    this.call("_lux_player_pause", "pause");
  }
  get src() { return this.getSource(); }
  set src(value) { this.setSource(value); }
  get currentTime() { return this.getCurrentTime(); }
  set currentTime(value) { this.setCurrentTime(value); }
  get seeking() { return this.isSeeking(); }
  get paused() { return this.isPaused(); }
  get ended() { return this.hasEnded(); }
  get autoplay() { return this.getAutoplay(); }
  set autoplay(value) { this.setAutoplay(value); }
  get loop() { return this.getLoop(); }
  set loop(value) { this.setLoop(value); }
  get duration() { return this.getDuration(); }
  get buffered() { return this.getBuffered(); }
  get seekable() { return this.getSeekable(); }
  get preload() { return this.getPreload(); }
  set preload(value) { this.setPreload(value); }
  get playbackRate() { return this.getPlaybackRate(); }
  set playbackRate(value) { this.setPlaybackRate(value); }
  get defaultPlaybackRate() { return this.getDefaultPlaybackRate(); }
  set defaultPlaybackRate(value) { this.setDefaultPlaybackRate(value); }
  get preservesPitch() { return this.getPreservesPitch(); }
  set preservesPitch(value) { this.setPreservesPitch(value); }
  get volume() { return this.getVolume(); }
  set volume(value) { this.setVolume(value); }
  get muted() { return this.isMuted(); }
  set muted(value) { this.setMuted(value); }
  get readyState() { return this.getReadyState(); }
  get networkState() { return this.getNetworkState(); }
  get error() { return this.getError(); }
  fastSeek(seconds) { this.call("_lux_player_fast_seek", "fast seek", seconds); }
  canPlayType(type) {
    this.ensureLive();
    const bytes = writeString(this.module, type);
    let output = 0;
    try {
      output = allocate(this.module, 4);
      check(this.module, this.module._lux_player_can_play_type(this.handle, bytes.pointer, bytes.size, output), "can play type");
      return ["", "maybe", "probably"][this.module.HEAPU32[output >>> 2]] ?? "";
    } finally {
      this.module._free(bytes.pointer);
      this.module._free(output);
    }
  }
  setSource(source) {
    const bytes = writeString(this.module, source);
    try {
      this.call("_lux_player_set_source", "set source", bytes.pointer, bytes.size);
      this.deferredEvent = null;
      this.ensurePump();
      if (this.mediaOutput !== null) {
        this.mediaOutput.alternateSourceUrl = alternateSourceFor(source, globalThis.location?.href);
      }
    } finally {
      this.module._free(bytes.pointer);
    }
  }
  getSource() { return readString(this.module, this.handle, "_lux_player_get_source"); }
  getCurrentTime() { return this.readNumber("_lux_player_get_current_time", "current time"); }
  setCurrentTime(seconds) { this.call("_lux_player_set_current_time", "set current time", seconds); }
  isSeeking() { return this.readBoolean("_lux_player_get_seeking", "seeking"); }
  isPaused() { return this.readBoolean("_lux_player_get_paused", "paused"); }
  hasEnded() { return this.readBoolean("_lux_player_get_ended", "ended"); }
  getAutoplay() { return this.readBoolean("_lux_player_get_autoplay", "autoplay"); }
  setAutoplay(value) { this.call("_lux_player_set_autoplay", "set autoplay", Number(value)); }
  getLoop() { return this.readBoolean("_lux_player_get_loop", "loop"); }
  setLoop(value) { this.call("_lux_player_set_loop", "set loop", Number(value)); }
  getDuration() { return this.readNumber("_lux_player_get_duration", "duration"); }
  getStartDate() { return this.readDate("_lux_player_get_start_date", "start date"); }
  dateAt(seconds) { return this.readDate("_lux_player_date_at", "date at", seconds); }
  getBuffered() { return this.readTimeRanges(0); }
  getSeekable() { return this.readTimeRanges(1); }
  getPreload() { return this.readInteger("_lux_player_get_preload", "preload"); }
  setPreload(value) { this.call("_lux_player_set_preload", "set preload", value); }
  getVolume() { return this.readNumber("_lux_player_get_volume", "volume"); }
  setVolume(volume) { this.call("_lux_player_set_volume", "set volume", volume); }
  isMuted() { return this.readBoolean("_lux_player_get_muted", "muted"); }
  setMuted(muted) { this.call("_lux_player_set_muted", "set muted", Number(muted)); }
  getPlaybackRate() { return this.readNumber("_lux_player_get_playback_rate", "playback rate"); }
  setPlaybackRate(rate) { this.call("_lux_player_set_playback_rate", "set playback rate", rate); }
  getDefaultPlaybackRate() { return this.readNumber("_lux_player_get_default_playback_rate", "default playback rate"); }
  setDefaultPlaybackRate(rate) { this.call("_lux_player_set_default_playback_rate", "set default playback rate", rate); }
  getPreservesPitch() { return this.readBoolean("_lux_player_get_preserves_pitch", "preserves pitch"); }
  setPreservesPitch(value) { this.call("_lux_player_set_preserves_pitch", "set preserves pitch", Number(value)); }
  getReadyState() { return this.readInteger("_lux_player_get_ready_state", "ready state"); }
  getNetworkState() { return this.readInteger("_lux_player_get_network_state", "network state"); }
  getSetting(key) { return decodeSetting(key, readString(this.module, this.handle, "_lux_settings_get", key)); }
  setSetting(key, value) {
    const text = encodeSetting(key, value);
    const keyBytes = writeString(this.module, key);
    let valueBytes = null;
    try {
      valueBytes = writeString(this.module, text);
      check(this.module, this.module._lux_settings_set(this.handle, keyBytes.pointer, keyBytes.size, valueBytes.pointer, valueBytes.size), "setting update");
      if (this.mediaOutput !== null) {
        applyMediaOutputSetting(this.mediaOutput, key, value);
      }
    } finally {
      this.module._free(keyBytes.pointer);
      if (valueBytes !== null) {
        this.module._free(valueBytes.pointer);
      }
    }
  }

  getError() {
    if (this.fault !== null && !this.disposed) {
      return this.fault;
    }
    this.ensureLive();
    const info = allocate(this.module, 12);
    let sizePointer = 0;
    let message = 0;
    try {
      sizePointer = allocate(this.module, 4);
      this.module.HEAPU32[info >>> 2] = 12;
      this.module.HEAPU32[sizePointer >>> 2] = 0;
      const status = this.module._lux_player_get_error(this.handle, info, 0, sizePointer);
      if (status !== 0 && status !== 4) {
        check(this.module, status, "read error");
      }
      const code = this.module.HEAPU32[(info >>> 2) + 1];
      if (code === 0) {
        return null;
      }
      const size = this.module.HEAPU32[sizePointer >>> 2];
      message = allocate(this.module, size + 1);
      this.module.HEAPU32[sizePointer >>> 2] = size;
      check(this.module, this.module._lux_player_get_error(this.handle, info, message, sizePointer), "read error");
      return new LuxMediaError(code, this.module.UTF8ToString(message, size));
    } finally {
      if (message !== 0) {
        this.module._free(message);
      }
      this.module._free(info);
      this.module._free(sizePointer);
    }
  }

  getStatistics() {
    this.ensureLive();
    const pointer = allocate(this.module, 120);
    try {
      this.module.HEAPU32[pointer >>> 2] = 120;
      check(this.module, this.module._lux_player_get_statistics(this.handle, pointer), "read statistics");
      const mask = this.module.HEAPU64[(pointer + 8) >>> 3];
      const doubleValue = (bit, offset) =>
        (mask & (1n << BigInt(bit))) === 0n
          ? null
          : this.module.HEAPF64[(pointer + offset) >>> 3];
      const integerValue = (bit, offset) =>
        (mask & (1n << BigInt(bit))) === 0n
          ? null
          : this.module.HEAPU64[(pointer + offset) >>> 3];
      const unsignedValue = (bit, offset) =>
        (mask & (1n << BigInt(bit))) === 0n
          ? null
          : this.module.HEAPU32[(pointer + offset) >>> 2];
      const capReason = unsignedValue(14, 112);
      return Object.freeze({
        averageInitialStartupTimeSeconds: doubleValue(0, 16),
        startupFailures: integerValue(1, 24),
        playbackFailurePercentage: doubleValue(2, 32),
        averagePlaybackStalledCount: doubleValue(3, 40),
        averageStalledTimePercentage: doubleValue(4, 48),
        averagePlaybackBitrateKbps: doubleValue(5, 56),
        averageSegmentBitrateBps: doubleValue(6, 64),
        renditionSwitchCount: integerValue(7, 72),
        droppedFrames: integerValue(8, 80),
        liveLatencyMs: doubleValue(9, 88),
        displayWidth: unsignedValue(10, 96),
        displayHeight: unsignedValue(11, 100),
        overloadHeight: unsignedValue(12, 104),
        renditionCapHeight: unsignedValue(13, 108),
        renditionCapReason: capReason === null ? null : (capReasonNames[capReason] ?? null)
      });
    } finally {
      this.module._free(pointer);
    }
  }

  getTextTracks() {
    this.ensureLive();
    const countPointer = allocate(this.module, 4);
    let trackPointer = 0;
    const tracks = [];
    try {
      trackPointer = allocate(this.module, 8);
      check(this.module, this.module._lux_player_text_track_count(this.handle, countPointer), "text track count");
      const count = this.module.HEAPU32[countPointer >>> 2];
      for (let index = 0; index < count; index += 1) {
        check(this.module, this.module._lux_player_text_track_at(this.handle, index, trackPointer), "text track lookup");
        tracks.push(new LuxTextTrack(this.module, this.module.HEAPU64[trackPointer >>> 3], this));
      }
      return tracks;
    } catch (error) {
      const cleanupErrors = [];
      for (const track of tracks) {
        try {
          track.dispose();
        } catch (cleanupError) {
          cleanupErrors.push(cleanupError);
        }
      }
      if (cleanupErrors.length > 0) {
        throw new AggregateError(
          [error, ...cleanupErrors],
          "Text track enumeration and cleanup failed",
          { cause: error }
        );
      }
      throw error;
    } finally {
      this.module._free(countPointer);
      this.module._free(trackPointer);
    }
  }

  addTextTrack(kind, label, language) {
    this.ensureLive();
    const labelBytes = writeString(this.module, label);
    let languageBytes = null;
    let trackPointer = 0;
    try {
      languageBytes = writeString(this.module, language);
      trackPointer = allocate(this.module, 8);
      check(this.module, this.module._lux_player_add_text_track(
        this.handle, kind, labelBytes.pointer, labelBytes.size,
        languageBytes.pointer, languageBytes.size, trackPointer), "add text track");
      return new LuxTextTrack(this.module, this.module.HEAPU64[trackPointer >>> 3], this);
    } finally {
      this.module._free(labelBytes.pointer);
      if (languageBytes !== null) {
        this.module._free(languageBytes.pointer);
      }
      this.module._free(trackPointer);
    }
  }

  addTextTrackFromUrl(url, kind, label, language) {
    this.ensureLive();
    const allocations = [];
    let trackPointer = 0;
    try {
      const urlBytes = writeString(this.module, url);
      allocations.push(urlBytes.pointer);
      const labelBytes = writeString(this.module, label);
      allocations.push(labelBytes.pointer);
      const languageBytes = writeString(this.module, language);
      allocations.push(languageBytes.pointer);
      trackPointer = allocate(this.module, 8);
      check(this.module, this.module._lux_player_add_text_track_from_url(
        this.handle, kind, urlBytes.pointer, urlBytes.size,
        labelBytes.pointer, labelBytes.size,
        languageBytes.pointer, languageBytes.size, trackPointer), "add text track from URL");
      return new LuxTextTrack(this.module, this.module.HEAPU64[trackPointer >>> 3], this);
    } finally {
      for (const pointer of allocations) {
        this.module._free(pointer);
      }
      this.module._free(trackPointer);
    }
  }

  call(name, operation, ...args) {
    this.ensureLive();
    check(this.module, this.module[name](this.handle, ...args), operation);
  }

  readNumber(name, operation) {
    this.ensureLive();
    const output = allocate(this.module, 8);
    try {
      check(this.module, this.module[name](this.handle, output), operation);
      return this.module.HEAPF64[output >>> 3];
    } finally {
      this.module._free(output);
    }
  }

  readDate(name, operation, ...args) {
    this.ensureLive();
    let output = 0;
    let availablePointer = 0;
    try {
      output = allocate(this.module, 8);
      availablePointer = allocate(this.module, 4);
      check(this.module, this.module[name](this.handle, ...args, output, availablePointer), operation);
      if (this.module.HEAPU8[availablePointer] === 0) {
        return new Date(Number.NaN);
      }
      return new Date(Number(BigInt.asIntN(64, this.module.HEAPU64[output >>> 3])));
    } finally {
      this.module._free(output);
      this.module._free(availablePointer);
    }
  }

  readBoolean(name, operation) {
    this.ensureLive();
    const output = allocate(this.module, 4);
    try {
      check(this.module, this.module[name](this.handle, output), operation);
      return this.module.HEAPU8[output] !== 0;
    } finally {
      this.module._free(output);
    }
  }

  readInteger(name, operation) {
    this.ensureLive();
    const output = allocate(this.module, 4);
    try {
      check(this.module, this.module[name](this.handle, output), operation);
      return this.module.HEAPU32[output >>> 2];
    } finally {
      this.module._free(output);
    }
  }

  readTimeRanges(kind) {
    this.ensureLive();
    const countPointer = allocate(this.module, 4);
    let startPointer = 0;
    let endPointer = 0;
    try {
      startPointer = allocate(this.module, 8);
      endPointer = allocate(this.module, 8);
      check(this.module, this.module._lux_player_get_time_ranges(this.handle, kind, countPointer), "time range count");
      const count = this.module.HEAPU32[countPointer >>> 2];
      const result = [];
      for (let index = 0; index < count; index += 1) {
        check(this.module, this.module._lux_player_get_time_range(this.handle, kind, index, startPointer, endPointer), "time range lookup");
        result.push(Object.freeze({
          start: this.module.HEAPF64[startPointer >>> 3],
          end: this.module.HEAPF64[endPointer >>> 3]
        }));
      }
      return Object.freeze(result);
    } finally {
      this.module._free(countPointer);
      this.module._free(startPointer);
      this.module._free(endPointer);
    }
  }

  ensureLive() {
    if (this.disposed) {
      throw new LuxBindingError(2, "disposed player access");
    }
    if (this.fault !== null) {
      throw this.fault;
    }
  }

  cancelPendingPlay(name, message) {
    const error = new DOMException(message, name);
    for (const pending of this.pendingPlays.values()) {
      pending.reject(error);
    }
    this.pendingPlays.clear();
  }

  scheduleDrain() {
    if (this.disposed || this.fault !== null || this.drainPending) {
      return;
    }
    this.drainPending = true;
    queueMicrotask(() => {
      this.drainPending = false;
      if (this.disposed || this.fault !== null) {
        return;
      }
      try {
        this.drainEvents();
      } catch (error) {
        if (this.fault === null) {
          throw error;
        }
      }
    });
  }

  yieldDrain() {
    this.yielding = true;
    queueMicrotask(() => {
      this.yielding = false;
      if (!this.disposed) {
        this.scheduleDrain();
      }
    });
  }

  drainEvents() {
    if (this.draining || this.yielding || this.fault !== null) {
      return;
    }
    this.draining = true;
    let entryPointer = 0;
    let availablePointer = 0;
    let detailSizePointer = 0;
    let detailPointer = 0;
    let completed = false;
    try {
      entryPointer = allocate(this.module, 64);
      availablePointer = allocate(this.module, 4);
      detailSizePointer = allocate(this.module, 4);
      for (;;) {
        if (this.deferredEvent !== null) {
          const data = this.deferredEvent;
          this.deferredEvent = null;
          this.dispatchEvent(new CustomEvent(data.type, { detail: data }));
          if (this.disposed) {
            break;
          }
          continue;
        }
        this.module._free(detailPointer);
        detailPointer = 0;
        this.module.HEAPU32[entryPointer >>> 2] = 64;
        this.module.HEAPU32[detailSizePointer >>> 2] = 0;
        let status = this.module._lux_player_poll_entry_with_detail(
          this.handle, entryPointer, 0, detailSizePointer, availablePointer);
        if (status === 4) {
          const size = this.module.HEAPU32[detailSizePointer >>> 2];
          detailPointer = allocate(this.module, size + 1);
          this.module.HEAPU32[detailSizePointer >>> 2] = size;
          status = this.module._lux_player_poll_entry_with_detail(
            this.handle, entryPointer, detailPointer, detailSizePointer, availablePointer);
        }
        check(this.module, status, "event polling");
        if (this.module.HEAPU8[availablePointer] === 0) {
          if (completed) {
            this.yieldDrain();
          }
          break;
        }
        const detailSize = this.module.HEAPU32[detailSizePointer >>> 2];
        const entry = new DataView(this.module.HEAPU8.buffer, entryPointer, 64);
        const kind = entry.getUint32(4, true);
        if (kind === 1) {
          const id = entry.getBigUint64(48, true);
          const result = entry.getUint32(56, true);
          const pending = this.pendingPlays.get(id);
          if (pending === undefined) {
            throw new Error(`Unknown play request ${id}`);
          }
          if (pending.failed) {
            this.pendingPlays.delete(id);
            continue;
          }
          try {
            const diagnostic = detailSize === 0
              ? null
              : JSON.parse(this.module.UTF8ToString(detailPointer, detailSize));
            if (result === 0) {
              pending.resolve();
            } else {
              const names = [null, "NotAllowedError", "NotSupportedError", "AbortError"];
              if (names[result] === undefined) {
                throw new RangeError(`Unknown play result ${result}`);
              }
              const error = new DOMException(
                diagnostic?.message ?? "Playback could not be started", names[result]);
              if (diagnostic !== null) {
                const mediaError = new LuxMediaError(diagnostic.mediaCode, diagnostic.message);
                mediaError.detail = diagnostic.detail;
                error.cause = mediaError;
                error.detail = diagnostic.detail;
              }
              pending.reject(error);
            }
          } catch (error) {
            pending.reject(error);
            throw error;
          } finally {
            this.pendingPlays.delete(id);
          }
          completed = true;
          continue;
        }
        if (kind !== 0) {
          throw new RangeError(`Unknown queue entry kind ${kind}`);
        }
        const view = new DataView(this.module.HEAPU8.buffer, entryPointer + 8, 40);
        const type = view.getUint32(4, true);
        const data = {
          type: eventNames[type] ?? "unknown",
          sequence: view.getBigUint64(8, true),
          currentTime: view.getFloat64(16, true),
          duration: view.getFloat64(24, true)
        };
        const errorCode = view.getUint32(32, true);
        if (errorCode !== 0) {
          data.error = data.type === "error"
            ? this.getError() ?? new LuxMediaError(errorCode, "Media playback failed")
            : new LuxMediaError(errorCode, "Media playback warning");
        }
        if (completed) {
          this.deferredEvent = data;
          this.yieldDrain();
          break;
        }
        this.dispatchEvent(new CustomEvent(data.type, { detail: data }));
        if (this.disposed) {
          break;
        }
      }
    } catch (error) {
      for (const pending of this.pendingPlays.values()) {
        if (!pending.failed) {
          pending.failed = true;
          pending.reject(error);
        }
      }
      throw error;
    } finally {
      this.draining = false;
      this.module._free(detailPointer);
      this.module._free(detailSizePointer);
      this.module._free(entryPointer);
      this.module._free(availablePointer);
    }
  }
}

export class LuxTextTrack {
  constructor(module, handle, player) {
    this.module = module;
    this.handle = handle;
    this.player = player;
    this.disposed = false;
  }

  dispose() {
    if (this.disposed) {
      return;
    }
    if (this.player.disposed) {
      this.disposed = true;
      return;
    }
    check(this.module, this.module._lux_text_track_release(this.handle), "text track release");
    this.disposed = true;
  }

  get kind() {
    return this.readNumber("_lux_text_track_get_kind", "text track kind");
  }

  get mode() {
    return this.readNumber("_lux_text_track_get_mode", "text track mode");
  }

  set mode(value) {
    this.ensureLive();
    check(this.module, this.module._lux_text_track_set_mode(this.handle, value), "set text track mode");
  }

  get id() { return this.readString("_lux_text_track_get_id"); }
  get label() { return this.readString("_lux_text_track_get_label"); }
  get language() { return this.readString("_lux_text_track_get_language"); }

  get activeCues() { return this.getActiveCues(); }

  getActiveCues() {
    this.ensureLive();
    const countPointer = allocate(this.module, 4);
    let cuePointer = 0;
    let sizePointer = 0;
    let textPointer = 0;
    try {
      check(this.module, this.module._lux_text_track_active_cue_count(this.handle, countPointer), "active cue count");
      const count = this.module.HEAPU32[countPointer >>> 2];
      const cues = [];
      if (count === 0) {
        return cues;
      }
      cuePointer = allocate(this.module, 32);
      sizePointer = allocate(this.module, 4);
      for (let index = 0; index < count; index += 1) {
        this.module.HEAPU32[cuePointer >>> 2] = 32;
        this.module.HEAPU32[sizePointer >>> 2] = 0;
        const status = this.module._lux_text_track_active_cue_at(this.handle, index, cuePointer, 0, sizePointer);
        if (status !== 0 && status !== 4) {
          check(this.module, status, "active cue lookup");
        }
        const size = this.module.HEAPU32[sizePointer >>> 2];
        textPointer = allocate(this.module, size);
        this.module.HEAPU32[sizePointer >>> 2] = size;
        check(this.module, this.module._lux_text_track_active_cue_at(
          this.handle, index, cuePointer, textPointer, sizePointer
        ), "active cue lookup");
        const textSize = this.module.HEAPU32[sizePointer >>> 2];
        cues.push({
          id: this.module.HEAPU64[(cuePointer + 8) >>> 3],
          startTime: this.module.HEAPF64[(cuePointer + 16) >>> 3],
          endTime: this.module.HEAPF64[(cuePointer + 24) >>> 3],
          text: new TextDecoder("utf-8", { ignoreBOM: true }).decode(
            this.module.HEAPU8.subarray(textPointer, textPointer + textSize)
          ),
        });
        this.module._free(textPointer);
        textPointer = 0;
      }
      return cues;
    } finally {
      if (textPointer !== 0) this.module._free(textPointer);
      if (sizePointer !== 0) this.module._free(sizePointer);
      if (cuePointer !== 0) this.module._free(cuePointer);
      this.module._free(countPointer);
    }
  }

  readNumber(name, operation) {
    this.ensureLive();
    const pointer = allocate(this.module, 4);
    try {
      check(this.module, this.module[name](this.handle, pointer), operation);
      return this.module.HEAPU32[pointer >>> 2];
    } finally {
      this.module._free(pointer);
    }
  }

  readString(name) {
    this.ensureLive();
    return readHandleString(this.module, this.handle, name);
  }

  ensureLive() {
    if (this.disposed || this.player.disposed) {
      throw new LuxBindingError(2, "disposed text track access");
    }
  }
}

export class MediaPayloadTransfer {
  constructor() {
    this.samples = 0;
    this.copies = 0;
    this.bytesCopied = 0;
  }

  copyForBrowser(bytes) {
    if (!(bytes instanceof Uint8Array)) {
      throw new TypeError("Media payload must be a Uint8Array");
    }
    this.samples += 1;
    return bytes;
  }

  appendBuffer(sourceBuffer, bytes) {
    sourceBuffer.appendBuffer(this.copyForBrowser(bytes));
  }

  createEncodedVideoChunk(EncodedVideoChunkType, init, bytes) {
    return new EncodedVideoChunkType({ ...init, data: this.copyForBrowser(bytes) });
  }

  get stats() {
    return Object.freeze({ samples: this.samples, copies: this.copies, bytesCopied: this.bytesCopied });
  }

  reset() {
    this.samples = 0;
    this.copies = 0;
    this.bytesCopied = 0;
  }
}
