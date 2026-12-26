import { settingKinds } from "./generated/settings.mjs";
import { alternateSourceFor, applyMediaOutputSetting, offerMediaOutput, resolveSourceUrl } from "./media_output.mjs";
import { committedOutputFor, observeOutputCommit, reportOutputCommit } from "./output_commit.mjs";

const eventNames = [
  "loadstart", "progress", "suspend", "abort", "error", "emptied", "stalled",
  "loadedmetadata", "loadeddata", "canplay", "canplaythrough", "playing",
  "waiting", "seeking", "seeked", "ended", "durationchange", "timeupdate",
  "play", "pause", "ratechange", "resize", "volumechange", "warning", "liveedgechange",
  "audiotrackadd", "audiotrackremove", "audiotrackschange", "videotrackadd", "videotrackremove",
  "videotrackschange", "texttrackadd", "texttrackremove", "texttrackschange", "keystatuschange",
    "drmsessionupdate"
];
const trackIdEvents = new Set(["audiotrackadd", "audiotrackremove", "videotrackadd", "videotrackremove"]);
const drmSessionEvents = new Set(["keystatuschange", "drmsessionupdate"]);

const capReasonNames = ["display", "decode", "setting"];
const canPlayTypeResults = ["", "maybe", "probably"];
const pumpIntervalMs = 8;
const faultCatalogueCode = 8003;
const faultMediaErrorCode = 3;

const audioTrackSize = 24;
const themeRegistrationSize = 24;
const videoTrackSize = 40;
const styledRunSize = 56;
const styledCueSize = 112;
const bitmapCueSize = 72;
const stitchedAdBreakSize = 48;
const interstitialAdBreakSize = 64;
const clientSideAdBreakSize = 16;
const timedMetadataSize = 40;
const adBreakSize = 64;
const adRestrictionSize = 24;
const adTimeMappingSize = 28;
const mappedBreakIdCapacity = 256;
const currentAdBreakAttempts = 4;
const maximumCueId = 0xffffffffffffffffn;
const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder("utf-8", { ignoreBOM: true });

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

function withScratch(module, body) {
  const pointers = [];
  try {
    return body((size) => {
      const pointer = allocate(module, size);
      pointers.push(pointer);
      return pointer;
    });
  } finally {
    for (const pointer of pointers) {
      module._free(pointer);
    }
  }
}

function createByteReader(module, pointer) {
  let offset = pointer;
  const readText = (size) => {
    const text = textDecoder.decode(module.HEAPU8.slice(offset, offset + size));
    offset += size;
    return text;
  };
  return {
    readText,
    readPrefixedText() {
      const size = new DataView(module.HEAPU8.buffer, offset, 4).getUint32(0, true);
      offset += 4;
      return readText(size);
    }
  };
}

function encodeCueId(id) {
  if (typeof id !== "bigint") {
    throw new TypeError("cue id must be a bigint");
  }
  if (id < 0n || id > maximumCueId) {
    throw new RangeError("cue id must fit in 64 unsigned bits");
  }
  return id;
}

function encodeText(value, fallback) {
  const text = value ?? fallback;
  if (typeof text !== "string") {
    throw new TypeError("cue text fields must be strings");
  }
  return textEncoder.encode(text);
}

function encodePrefixedText(value) {
  if (typeof value !== "string") {
    throw new TypeError("cue run classes must be strings");
  }
  const bytes = encodeText(value, "");
  const prefixed = new Uint8Array(bytes.length + 4);
  new DataView(prefixed.buffer).setUint32(0, bytes.length, true);
  prefixed.set(bytes, 4);
  return prefixed;
}

function flagBits(values) {
  let bits = 0;
  for (let index = 0; index < values.length; index += 1) {
    if (values[index]) {
      bits |= 1 << index;
    }
  }
  return bits;
}

function encodeStyledCue(cue) {
  if (cue === null || typeof cue !== "object") {
    throw new TypeError("cue must be an object");
  }
  const runs = cue.runs ?? [];
  if (!Array.isArray(runs)) {
    throw new TypeError("cue runs must be an array");
  }
  const assignId = cue.id === undefined;
  const chunks = [
    encodeText(cue.region, ""), encodeText(cue.alignment, "center"),
    encodeText(cue.positionAlignment, "auto"), encodeText(cue.lineAlignment, "start"),
    encodeText(cue.rubyAnnotation, "")
  ];
  const sizes = chunks.map((chunk) => chunk.length);
  const records = Array.from(runs, (run) => {
    if (run === null || typeof run !== "object") {
      throw new TypeError("cue runs must be objects");
    }
    const classes = run.classes ?? [];
    if (!Array.isArray(classes)) {
      throw new TypeError("cue run classes must be an array");
    }
    const texts = [
      encodeText(run.text, ""), encodeText(run.voice, ""), encodeText(run.language, ""),
      encodeText(run.fontFamily, ""), encodeText(run.color, "")
    ];
    chunks.push(...texts, ...Array.from(classes, (name) => encodePrefixedText(name)));
    return {
      flags: flagBits([
        run.hasTimestamp ?? false, run.bold ?? false, run.italic ?? false,
        run.underline ?? false, run.hasForegroundColor ?? false, run.hasBackgroundColor ?? false
      ]),
      foregroundArgb: run.foregroundArgb ?? 0xffffffff,
      backgroundArgb: run.backgroundArgb ?? 0,
      timestamp: run.timestamp ?? 0,
      fontSize: run.fontSize ?? 0,
      sizes: [...texts.map((text) => text.length), classes.length]
    };
  });
  return {
    id: assignId ? 0n : encodeCueId(cue.id),
    flags: flagBits([
      cue.snapToLines ?? true, cue.lineAuto ?? true, cue.vertical ?? false,
      cue.sizeIsRegionExtent ?? false, cue.rightToLeft ?? false,
      cue.constrainSizeToAnchor ?? false, assignId, cue.verticalGrowingRight ?? false
    ]),
    numbers: [
      cue.startTime, cue.endTime, cue.line ?? 0, cue.position ?? 50, cue.size ?? 100,
      cue.fadeInSeconds ?? 0, cue.fadeOutSeconds ?? 0, cue.assScriptHeight ?? 0
    ],
    assPlacement: cue.assPlacement ?? 0,
    sizes,
    records,
    chunks,
    dataSize: chunks.reduce((total, chunk) => total + chunk.length, 0)
  };
}

function writeStyledCue(module, encoded, cuePointer, runsPointer, dataPointer) {
  const view = new DataView(module.HEAPU8.buffer);
  view.setUint32(cuePointer, styledCueSize, true);
  view.setUint32(cuePointer + 4, encoded.flags, true);
  view.setBigUint64(cuePointer + 8, encoded.id, true);
  encoded.numbers.forEach((value, index) => view.setFloat64(cuePointer + 16 + (index * 8), value, true));
  view.setUint32(cuePointer + 80, encoded.assPlacement, true);
  view.setUint32(cuePointer + 84, styledRunSize, true);
  view.setUint32(cuePointer + 88, encoded.records.length, true);
  encoded.sizes.forEach((size, index) => view.setUint32(cuePointer + 92 + (index * 4), size, true));
  encoded.records.forEach((record, index) => {
    const run = runsPointer + (index * styledRunSize);
    view.setUint32(run, record.flags, true);
    view.setUint32(run + 4, record.foregroundArgb, true);
    view.setFloat64(run + 8, record.timestamp, true);
    view.setFloat64(run + 16, record.fontSize, true);
    record.sizes.forEach((size, field) => view.setUint32(run + 24 + (field * 4), size, true));
    view.setUint32(run + 48, record.backgroundArgb, true);
    view.setUint32(run + 52, 0, true);
  });
  let offset = dataPointer;
  for (const chunk of encoded.chunks) {
    module.HEAPU8.set(chunk, offset);
    offset += chunk.length;
  }
}

function readStyledCue(module, cuePointer, runsPointer, dataPointer) {
  const view = new DataView(module.HEAPU8.buffer);
  const reader = createByteReader(module, dataPointer);
  const flags = view.getUint32(cuePointer + 4, true);
  const runCount = view.getUint32(cuePointer + 88, true);
  const texts = [0, 1, 2, 3, 4].map((index) => reader.readText(view.getUint32(cuePointer + 92 + (index * 4), true)));
  const runs = [];
  for (let index = 0; index < runCount; index += 1) {
    const run = runsPointer + (index * styledRunSize);
    const runFlags = view.getUint32(run, true);
    const fields = [0, 1, 2, 3, 4].map((field) => reader.readText(view.getUint32(run + 24 + (field * 4), true)));
    const classes = [];
    for (let entry = view.getUint32(run + 44, true); entry > 0; entry -= 1) {
      classes.push(reader.readPrefixedText());
    }
    runs.push(Object.freeze({
      text: fields[0],
      voice: fields[1],
      language: fields[2],
      classes: Object.freeze(classes),
      timestamp: view.getFloat64(run + 8, true),
      hasTimestamp: (runFlags & 1) !== 0,
      bold: (runFlags & 2) !== 0,
      italic: (runFlags & 4) !== 0,
      underline: (runFlags & 8) !== 0,
      fontFamily: fields[3],
      fontSize: view.getFloat64(run + 16, true),
      foregroundArgb: view.getUint32(run + 4, true),
      hasForegroundColor: (runFlags & 16) !== 0,
      backgroundArgb: view.getUint32(run + 48, true),
      hasBackgroundColor: (runFlags & 32) !== 0,
      color: fields[4]
    }));
  }
  return Object.freeze({
    id: view.getBigUint64(cuePointer + 8, true),
    startTime: view.getFloat64(cuePointer + 16, true),
    endTime: view.getFloat64(cuePointer + 24, true),
    runs: Object.freeze(runs),
    region: texts[0],
    line: view.getFloat64(cuePointer + 32, true),
    position: view.getFloat64(cuePointer + 40, true),
    size: view.getFloat64(cuePointer + 48, true),
    alignment: texts[1],
    positionAlignment: texts[2],
    lineAlignment: texts[3],
    snapToLines: (flags & 1) !== 0,
    lineAuto: (flags & 2) !== 0,
    fadeInSeconds: view.getFloat64(cuePointer + 56, true),
    fadeOutSeconds: view.getFloat64(cuePointer + 64, true),
    vertical: (flags & 4) !== 0,
    verticalGrowingRight: (flags & 128) !== 0,
    sizeIsRegionExtent: (flags & 8) !== 0,
    rightToLeft: (flags & 16) !== 0,
    rubyAnnotation: texts[4],
    assPlacement: view.getUint32(cuePointer + 80, true),
    assScriptHeight: view.getFloat64(cuePointer + 72, true),
    constrainSizeToAnchor: (flags & 32) !== 0
  });
}

function readAudioTrack(module, record, strings) {
  const view = new DataView(module.HEAPU8.buffer, record, audioTrackSize);
  const reader = createByteReader(module, strings);
  return Object.freeze({
    id: reader.readText(view.getUint32(12, true)),
    kind: view.getUint32(4, true),
    label: reader.readText(view.getUint32(16, true)),
    language: reader.readText(view.getUint32(20, true)),
    enabled: view.getUint32(8, true) !== 0
  });
}

function readVideoTrack(module, record, strings) {
  const view = new DataView(module.HEAPU8.buffer, record, videoTrackSize);
  const reader = createByteReader(module, strings);
  return Object.freeze({
    id: reader.readText(view.getUint32(24, true)),
    kind: view.getUint32(4, true),
    label: reader.readText(view.getUint32(28, true)),
    language: reader.readText(view.getUint32(32, true)),
    selected: view.getUint32(8, true) !== 0,
    height: view.getInt32(12, true),
    bitrateBps: Number(view.getBigInt64(16, true)),
    codec: reader.readText(view.getUint32(36, true))
  });
}

function reportCallbackError(error) {
  if (typeof globalThis.reportError === "function") {
    globalThis.reportError(error);
  } else {
    queueMicrotask(() => {
      throw error;
    });
  }
}

function adTimeMappingOf(userData) {
  const player = LuxPlayer.instances.get(userData)?.deref();
  return player === undefined || player.disposed ? null : player.adTimeMapping;
}

function mappedTime(userData, method, seconds) {
  const mapping = adTimeMappingOf(userData);
  if (mapping === null) {
    return Number.NaN;
  }
  try {
    const result = mapping[method](seconds);
    return typeof result === "number" ? result : Number.NaN;
  } catch (error) {
    reportCallbackError(error);
    return Number.NaN;
  }
}

function hasMappedTimeline(userData) {
  const mapping = adTimeMappingOf(userData);
  if (mapping === null) {
    return 0;
  }
  try {
    return mapping.hasMapping === undefined || mapping.hasMapping() === true ? 1 : 0;
  } catch (error) {
    reportCallbackError(error);
    return 0;
  }
}

function writeMappedBreak(module, userData, streamTime, record, id, capacity) {
  const mapping = adTimeMappingOf(userData);
  if (mapping === null) {
    return 0;
  }
  let previous;
  try {
    previous = mapping.previousBreakForStreamTime(streamTime);
  } catch (error) {
    reportCallbackError(error);
    return 0;
  }
  if (previous === null || previous === undefined || typeof previous.id !== "string") {
    return 0;
  }
  const times = [previous.start, previous.end, previous.contentStart, previous.contentResume];
  if (times.some((time) => typeof time !== "number")) {
    return 0;
  }
  const bytes = textEncoder.encode(previous.id);
  if (bytes.length > capacity) {
    return 0;
  }
  module.HEAPU8.set(bytes, id);
  const view = new DataView(module.HEAPU8.buffer, record, adBreakSize);
  view.setUint32(4, bytes.length, true);
  times.forEach((time, index) => view.setFloat64(8 + index * 8, time, true));
  return 1;
}

function readAdBreak(module, record, id) {
  const view = new DataView(module.HEAPU8.buffer, record, adBreakSize);
  const reader = createByteReader(module, id);
  return Object.freeze({
    id: reader.readText(view.getUint32(4, true)),
    start: view.getFloat64(8, true),
    end: view.getFloat64(16, true),
    contentStart: view.getFloat64(24, true),
    contentResume: view.getFloat64(32, true),
    skipControlOffset: view.getUint8(56) === 0 ? undefined : view.getFloat64(40, true),
    skipControlDuration: view.getUint8(57) === 0 ? undefined : view.getFloat64(48, true),
    restrictSkip: view.getUint8(58) !== 0,
    restrictJump: view.getUint8(59) !== 0
  });
}

function encodeAdBreakRules(entry) {
  for (const name of ["skipControlOffset", "skipControlDuration"]) {
    if (entry[name] !== undefined && typeof entry[name] !== "number") {
      throw new TypeError(`an ad break's ${name} must be a number when present`);
    }
  }
  for (const name of ["restrictSkip", "restrictJump"]) {
    if (entry[name] !== undefined && typeof entry[name] !== "boolean") {
      throw new TypeError(`an ad break's ${name} must be a boolean when present`);
    }
  }
  return {
    skipControlOffset: entry.skipControlOffset,
    skipControlDuration: entry.skipControlDuration,
    restrictSkip: entry.restrictSkip === true,
    restrictJump: entry.restrictJump === true
  };
}

function writeAdBreakRules(view, offset, rules) {
  view.setFloat64(offset, rules.skipControlOffset ?? 0, true);
  view.setFloat64(offset + 8, rules.skipControlDuration ?? 0, true);
  view.setUint8(offset + 16, rules.skipControlOffset === undefined ? 0 : 1);
  view.setUint8(offset + 17, rules.skipControlDuration === undefined ? 0 : 1);
  view.setUint8(offset + 18, rules.restrictSkip ? 1 : 0);
  view.setUint8(offset + 19, rules.restrictJump ? 1 : 0);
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
      player.observeOutputCommit(options.video ?? null);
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
    this.timedMetadataListener = null;
    this.adRestrictionListener = null;
    this.adTimeMapping = null;
    this.adTimeMappingPointers = [];
    this.mediaOutput = null;
    this.outputElement = null;
    this.stopObservingOutput = null;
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

  get committedOutput() {
    return committedOutputFor(this.outputElement);
  }

  dispatchPlayerEvent(data) {
    if (data.type === "emptied") {
      reportOutputCommit(this.outputElement, null);
    }
    this.dispatchEvent(new CustomEvent(data.type, { detail: data }));
  }

  observeOutputCommit(element) {
    this.outputElement = element;
    this.stopObservingOutput = observeOutputCommit(element, (path) => {
      if (path !== null) {
        this.dispatchEvent(new CustomEvent("outputcommitted", { detail: { type: "outputcommitted", path } }));
      }
    });
  }

  dispose() {
    if (this.disposed) {
      return;
    }
    this.stopObservingOutput?.();
    this.stopObservingOutput = null;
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
    for (const pointer of this.adTimeMappingPointers) {
      this.module.removeFunction(pointer);
    }
    this.adTimeMappingPointers = [];
    this.adTimeMapping = null;
  }

  load() {
    this.ensurePump();
    this.call("_lux_player_load", "load");
    this.deferredEvent = null;
  }
  play() {
    this.ensureLive();
    this.ensurePump();
    const element = this.elementAwaitingPlay();
    const result = new Promise((resolve, reject) => {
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
    this.unlockElement(element);
    return result;
  }
  elementAwaitingPlay() {
    const element = this.outputElement;
    return typeof element?.play === "function" && !this.disposed && this.fault === null && this.isPaused() ? element : null;
  }
  unlockElement(element) {
    if (element === null || this.disposed || this.fault !== null || !element.paused || element.ended || this.isPaused()) {
      return;
    }
    const started = element.play();
    element.pause();
    started?.catch(() => {});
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
  get isAtLiveEdge() { return this.readBoolean("_lux_player_is_at_live_edge", "live edge"); }
  get liveLatency() { return this.readOptionalNumber("_lux_player_get_live_latency", "live latency"); }
  get targetLatency() { return this.readOptionalNumber("_lux_player_get_target_latency", "target latency"); }
  get contentTime() { return this.readNumber("_lux_player_get_content_time", "content time"); }
  seekToContentTime(seconds) { return this.readBoolean("_lux_player_seek_to_content_time", "seek to content time", seconds); }
  get adBreaks() { return this.getAdBreaks(); }
  get currentAdBreak() { return this.getCurrentAdBreak(); }
  get currentAdBreakTime() { return this.readNumber("_lux_player_get_current_ad_break_time", "current ad break time"); }
  get buffered() { return this.getBuffered(); }
  get audioTracks() { return this.getAudioTracks(); }
  get videoTracks() { return this.getVideoTracks(); }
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
      return canPlayTypeResults[this.module.HEAPU32[output >>> 2]] ?? "";
    } finally {
      this.module._free(bytes.pointer);
      this.module._free(output);
    }
  }
  setSource(source) {
    const base = globalThis.document?.baseURI ?? globalThis.location?.href;
    const url = resolveSourceUrl(source, base);
    const bytes = writeString(this.module, url);
    try {
      this.call("_lux_player_set_source", "set source", bytes.pointer, bytes.size);
      this.deferredEvent = null;
      this.ensurePump();
      if (this.mediaOutput !== null) {
        this.mediaOutput.alternateSourceUrl = alternateSourceFor(url, base);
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
  seekToLive() { return this.readBoolean("_lux_player_seek_to_live", "seek to live"); }
  getAudioTracks() {
    return this.readMediaTracks("_lux_player_audio_track_count", "_lux_player_audio_track_at", audioTrackSize, readAudioTrack, "audio track");
  }
  getVideoTracks() {
    return this.readMediaTracks("_lux_player_video_track_count", "_lux_player_video_track_at", videoTrackSize, readVideoTrack, "video track");
  }
  getAdBreaks() {
    return this.readMediaTracks("_lux_player_ad_break_count", "_lux_player_ad_break_at", adBreakSize, readAdBreak, "ad break");
  }
  getCurrentAdBreak() {
    this.ensureLive();
    return withScratch(this.module, (take) => {
      const record = take(adBreakSize);
      const sizePointer = take(4);
      const availablePointer = take(4);
      this.module.HEAPU32[record >>> 2] = adBreakSize;
      this.module.HEAPU32[sizePointer >>> 2] = 0;
      const status = this.module._lux_player_get_current_ad_break(this.handle, record, 0, sizePointer, availablePointer);
      if (status !== 0 && status !== 4) {
        check(this.module, status, "current ad break");
      }
      for (let attempt = 1; ; attempt += 1) {
        if (this.module.HEAPU8[availablePointer] === 0) {
          return null;
        }
        const size = this.module.HEAPU32[sizePointer >>> 2];
        const id = take(size);
        this.module.HEAPU32[sizePointer >>> 2] = size;
        const filled = this.module._lux_player_get_current_ad_break(this.handle, record, id, sizePointer, availablePointer);
        if (filled !== 4 || attempt === currentAdBreakAttempts) {
          check(this.module, filled, "current ad break");
          if (this.module.HEAPU8[availablePointer] === 0) {
            return null;
          }
          return readAdBreak(this.module, record, id);
        }
      }
    });
  }
  setStitchedAdBreaks(breaks) {
    this.ensureLive();
    if (!Array.isArray(breaks)) {
      throw new TypeError("ad breaks must be an array");
    }
    const encoded = Array.from(breaks, (entry) => {
      if (entry === null || typeof entry !== "object" || typeof entry.id !== "string") {
        throw new TypeError("each ad break needs a string id");
      }
      if (typeof entry.start !== "number" || typeof entry.duration !== "number") {
        throw new TypeError("each ad break needs a numeric start and duration");
      }
      return { id: textEncoder.encode(entry.id), start: entry.start, duration: entry.duration, rules: encodeAdBreakRules(entry) };
    });
    return this.writeAdBreaks("_lux_player_set_stitched_ad_breaks", "set stitched ad breaks", stitchedAdBreakSize, encoded, (view, entry) => {
      view.setFloat64(8, entry.start, true);
      view.setFloat64(16, entry.duration, true);
      writeAdBreakRules(view, 24, entry.rules);
    });
  }
  setServerGuidedAdBreaks(breaks) {
    this.ensureLive();
    if (!Array.isArray(breaks)) {
      throw new TypeError("ad breaks must be an array");
    }
    const encoded = Array.from(breaks, (entry) => {
      if (entry === null || typeof entry !== "object" || typeof entry.id !== "string") {
        throw new TypeError("each ad break needs a string id");
      }
      if (typeof entry.contentStart !== "number" || typeof entry.duration !== "number") {
        throw new TypeError("each ad break needs a numeric contentStart and duration");
      }
      if (entry.resumeOffset !== undefined && typeof entry.resumeOffset !== "number") {
        throw new TypeError("an ad break's resumeOffset must be a number when present");
      }
      return { id: textEncoder.encode(entry.id), contentStart: entry.contentStart, duration: entry.duration, resumeOffset: entry.resumeOffset, rules: encodeAdBreakRules(entry) };
    });
    return this.writeAdBreaks("_lux_player_set_server_guided_ad_breaks", "set server-guided ad breaks", interstitialAdBreakSize, encoded, (view, entry) => {
      view.setFloat64(8, entry.contentStart, true);
      view.setFloat64(16, entry.duration, true);
      view.setFloat64(24, entry.resumeOffset ?? 0, true);
      view.setUint8(32, entry.resumeOffset === undefined ? 0 : 1);
      writeAdBreakRules(view, 40, entry.rules);
    });
  }
  setClientSideAdBreaks(breaks) {
    this.ensureLive();
    if (!Array.isArray(breaks)) {
      throw new TypeError("ad breaks must be an array");
    }
    const encoded = Array.from(breaks, (entry) => {
      if (entry === null || typeof entry !== "object" || typeof entry.id !== "string") {
        throw new TypeError("each ad break needs a string id");
      }
      if (typeof entry.contentStart !== "number") {
        throw new TypeError("each ad break needs a numeric contentStart");
      }
      return { id: textEncoder.encode(entry.id), contentStart: entry.contentStart };
    });
    return this.writeAdBreaks("_lux_player_set_client_side_ad_breaks", "set client-side ad breaks", clientSideAdBreakSize, encoded, (view, entry) => {
      view.setFloat64(8, entry.contentStart, true);
    });
  }
  writeAdBreaks(name, operation, recordSize, encoded, write) {
    const idsSize = encoded.reduce((total, entry) => total + entry.id.length, 0);
    return withScratch(this.module, (take) => {
      const records = take(recordSize * encoded.length);
      const ids = take(idsSize);
      const acceptedPointer = take(4);
      let offset = 0;
      encoded.forEach((entry, index) => {
        this.module.HEAPU8.fill(0, records + index * recordSize, records + (index + 1) * recordSize);
        const view = new DataView(this.module.HEAPU8.buffer, records + index * recordSize, recordSize);
        view.setUint32(0, recordSize, true);
        view.setUint32(4, entry.id.length, true);
        write(view, entry);
        this.module.HEAPU8.set(entry.id, ids + offset);
        offset += entry.id.length;
      });
      check(this.module, this.module[name](this.handle, encoded.length === 0 ? 0 : records, encoded.length, idsSize === 0 ? 0 : ids, idsSize, acceptedPointer), operation);
      return this.module.HEAPU8[acceptedPointer] !== 0;
    });
  }
  reportClientSideAdBreak(id, time) {
    this.ensureLive();
    if (typeof id !== "string") {
      throw new TypeError("ad break id must be a string");
    }
    if (typeof time !== "number") {
      throw new TypeError("ad break time must be a number");
    }
    const bytes = textEncoder.encode(id);
    return withScratch(this.module, (take) => {
      const pointer = take(bytes.length);
      const acceptedPointer = take(4);
      this.module.HEAPU8.set(bytes, pointer);
      check(this.module, this.module._lux_player_report_client_side_ad_break(this.handle, bytes.length === 0 ? 0 : pointer, bytes.length, time, acceptedPointer), "report client-side ad break");
      return this.module.HEAPU8[acceptedPointer] !== 0;
    });
  }
  endClientSideAdBreak() { this.call("_lux_player_end_client_side_ad_break", "end client-side ad break"); }
  setAdTimeMapping(mapping) {
    this.ensureLive();
    if (mapping !== null) {
      if (typeof mapping !== "object") {
        throw new TypeError("ad time mapping must be an object or null");
      }
      for (const name of ["contentTimeForStreamTime", "streamTimeForContentTime", "previousBreakForStreamTime"]) {
        if (typeof mapping[name] !== "function") {
          throw new TypeError(`ad time mapping must have a ${name} function`);
        }
      }
      if (mapping.hasMapping !== undefined && typeof mapping.hasMapping !== "function") {
        throw new TypeError("ad time mapping's hasMapping must be a function when present");
      }
    }
    if (mapping !== null && this.adTimeMappingPointers.length === 0) {
      const module = this.rawModule;
      this.adTimeMappingPointers = [
        this.module.addFunction((userData) => hasMappedTimeline(userData), "ii"),
        this.module.addFunction((userData, seconds) => mappedTime(userData, "contentTimeForStreamTime", seconds), "did"),
        this.module.addFunction((userData, seconds) => mappedTime(userData, "streamTimeForContentTime", seconds), "did"),
        this.module.addFunction((userData, seconds, record, id, capacity) =>
          writeMappedBreak(module, userData, seconds, record, id, Math.min(capacity, mappedBreakIdCapacity)), "iidiii")
      ];
    }
    withScratch(this.module, (take) => {
      let pointer = 0;
      if (mapping !== null) {
        pointer = take(adTimeMappingSize);
        this.module.HEAPU8.fill(0, pointer, pointer + adTimeMappingSize);
        const words = pointer >>> 2;
        this.module.HEAPU32[words] = adTimeMappingSize;
        this.module.HEAPU32[words + 1] = this.token;
        this.adTimeMappingPointers.forEach((callback, index) => {
          this.module.HEAPU32[words + 2 + index] = callback;
        });
      }
      const previous = this.adTimeMapping;
      this.adTimeMapping = mapping;
      try {
        check(this.module, this.module._lux_player_set_ad_time_mapping(this.handle, pointer), "set ad time mapping");
      } catch (error) {
        this.adTimeMapping = previous;
        throw error;
      }
    });
  }
  canSkipAdBreak() { return this.readBoolean("_lux_player_can_skip_ad_break", "can skip ad break"); }
  skipAdBreak() { return this.readBoolean("_lux_player_skip_ad_break", "skip ad break"); }
  setAdRestrictionListener(listener) {
    this.ensureLive();
    if (listener !== null && typeof listener !== "function") {
      throw new TypeError("ad restriction listener must be a function or null");
    }
    check(this.module, this.module._lux_player_set_ad_restrictions_enabled(this.handle, listener === null ? 0 : 1), "set ad restriction listener");
    this.adRestrictionListener = listener;
    if (listener !== null) {
      this.scheduleDrain();
    }
  }
  pollAdRestriction() {
    return withScratch(this.module, (take) => {
      const record = take(adRestrictionSize);
      const sizePointer = take(4);
      const availablePointer = take(4);
      this.module.HEAPU8.fill(0, record, record + adRestrictionSize);
      this.module.HEAPU32[record >>> 2] = adRestrictionSize;
      this.module.HEAPU32[sizePointer >>> 2] = 0;
      let id = 0;
      let status = this.module._lux_player_poll_ad_restriction(this.handle, record, 0, sizePointer, availablePointer);
      if (status === 4) {
        const size = this.module.HEAPU32[sizePointer >>> 2];
        id = take(size);
        this.module.HEAPU32[sizePointer >>> 2] = size;
        status = this.module._lux_player_poll_ad_restriction(this.handle, record, id, sizePointer, availablePointer);
      }
      check(this.module, status, "ad restriction polling");
      if (this.module.HEAPU8[availablePointer] === 0) {
        return null;
      }
      const view = new DataView(this.module.HEAPU8.buffer, record, adRestrictionSize);
      const idSize = this.module.HEAPU32[sizePointer >>> 2];
      return {
        kind: view.getUint32(4, true) === 1 ? "playbackRate" : "seek",
        breakId: textDecoder.decode(this.module.HEAPU8.slice(id, id + idSize)),
        requested: view.getFloat64(16, true)
      };
    });
  }
  drainAdRestrictions() {
    while (this.adRestrictionListener !== null && !this.disposed && this.fault === null) {
      const restriction = this.pollAdRestriction();
      if (restriction === null) {
        return;
      }
      const listener = this.adRestrictionListener;
      try {
        listener(restriction);
      } catch (error) {
        if (typeof globalThis.reportError === "function") {
          globalThis.reportError(error);
        } else {
          queueMicrotask(() => {
            throw error;
          });
        }
      }
    }
  }
  setTimedMetadataListener(listener) {
    this.ensureLive();
    if (listener !== null && typeof listener !== "function") {
      throw new TypeError("timed metadata listener must be a function or null");
    }
    check(this.module, this.module._lux_player_set_timed_metadata_enabled(this.handle, listener === null ? 0 : 1), "set timed metadata listener");
    this.timedMetadataListener = listener;
    if (listener !== null) {
      this.scheduleDrain();
    }
  }
  pollTimedMetadata() {
    return withScratch(this.module, (take) => {
      const record = take(timedMetadataSize);
      const sizePointer = take(4);
      const availablePointer = take(4);
      this.module.HEAPU8.fill(0, record, record + timedMetadataSize);
      this.module.HEAPU32[record >>> 2] = timedMetadataSize;
      this.module.HEAPU32[sizePointer >>> 2] = 0;
      let data = 0;
      let status = this.module._lux_player_poll_timed_metadata(this.handle, record, 0, sizePointer, availablePointer);
      if (status === 4) {
        data = take(this.module.HEAPU32[sizePointer >>> 2]);
        status = this.module._lux_player_poll_timed_metadata(this.handle, record, data, sizePointer, availablePointer);
      }
      check(this.module, status, "timed metadata polling");
      if (this.module.HEAPU8[availablePointer] === 0) {
        return null;
      }
      const view = new DataView(this.module.HEAPU8.buffer, record, timedMetadataSize);
      const schemeSize = view.getUint32(12, true);
      const valueSize = view.getUint32(16, true);
      const payloadSize = view.getUint32(20, true);
      const bytes = this.module.HEAPU8.slice(data, data + schemeSize + valueSize + payloadSize);
      return {
        kind: view.getUint32(4, true) === 1 ? "id3" : "emsg",
        schemeIdUri: textDecoder.decode(bytes.subarray(0, schemeSize)),
        value: textDecoder.decode(bytes.subarray(schemeSize, schemeSize + valueSize)),
        id: view.getUint32(8, true),
        startTime: view.getFloat64(24, true),
        duration: view.getFloat64(32, true),
        payload: bytes.slice(schemeSize + valueSize)
      };
    });
  }
  drainTimedMetadata() {
    while (this.timedMetadataListener !== null && !this.disposed && this.fault === null) {
      const metadata = this.pollTimedMetadata();
      if (metadata === null) {
        return;
      }
      const listener = this.timedMetadataListener;
      try {
        listener(metadata);
      } catch (error) {
        if (typeof globalThis.reportError === "function") {
          globalThis.reportError(error);
        } else {
          queueMicrotask(() => {
            throw error;
          });
        }
      }
    }
  }
  selectAudioTrack(id) { return this.selectMediaTrack("_lux_player_select_audio_track", id, "select audio track"); }
  selectVideoTrack(id) { return this.selectMediaTrack("_lux_player_select_video_track", id, "select video track"); }
  clearVideoTrackSelection() {
    return this.readBoolean("_lux_player_clear_video_track_selection", "clear video track selection");
  }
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
    this.writeSetting("_lux_settings_set", key, value);
    if (this.mediaOutput !== null) {
      applyMediaOutputSetting(this.mediaOutput, key, value);
    }
  }
  setAppSetting(key, value) {
    this.writeSetting("_lux_settings_set_app", key, value);
    this.applyEffectiveSetting(key);
  }
  resetUserSetting(key) {
    const keyBytes = writeString(this.module, key);
    try {
      check(this.module, this.module._lux_settings_reset_user(this.handle, keyBytes.pointer, keyBytes.size), "setting reset");
    } finally {
      this.module._free(keyBytes.pointer);
    }
    this.applyEffectiveSetting(key);
  }
  writeSetting(name, key, value) {
    const text = encodeSetting(key, value);
    const keyBytes = writeString(this.module, key);
    let valueBytes = null;
    try {
      valueBytes = writeString(this.module, text);
      check(this.module, this.module[name](this.handle, keyBytes.pointer, keyBytes.size, valueBytes.pointer, valueBytes.size), "setting update");
    } finally {
      this.module._free(keyBytes.pointer);
      if (valueBytes !== null) {
        this.module._free(valueBytes.pointer);
      }
    }
  }
  applyEffectiveSetting(key) {
    if (this.mediaOutput !== null) {
      applyMediaOutputSetting(this.mediaOutput, key, this.getSetting(key));
    }
  }

  registerTheme(bundle, options = {}) {
    this.ensureLive();
    const module = this.module;
    if (typeof module._lux_theme_register !== "function") {
      throw new LuxBindingError(3, "theme registration");
    }
    let bytes = null;
    if (bundle instanceof ArrayBuffer) {
      bytes = new Uint8Array(bundle);
    } else if (ArrayBuffer.isView(bundle)) {
      bytes = new Uint8Array(bundle.buffer, bundle.byteOffset, bundle.byteLength);
    } else {
      throw new TypeError("A theme bundle is an ArrayBuffer or a view of one");
    }
    const flags = (options.allowDowngrade ? 1 : 0) | (options.allowPublisherChange ? 2 : 0);
    const status = withScratch(module, (scratch) => {
      const data = scratch(bytes.length);
      module.HEAPU8.set(bytes, data);
      let digest = 0;
      let digestSize = 0;
      if (options.digest !== undefined) {
        digestSize = module.lengthBytesUTF8(options.digest);
        digest = scratch(digestSize + 1);
        module.stringToUTF8(options.digest, digest, digestSize + 1);
      }
      const registration = scratch(themeRegistrationSize);
      const registered = scratch(1);
      module.HEAPU32.set([themeRegistrationSize, flags, data, bytes.length, digest, digestSize], registration >>> 2);
      module.HEAPU8[registered] = 0;
      return module._lux_theme_register(this.handle, registration, registered);
    });
    if (status !== 0 && status !== 3) {
      check(module, status, "theme registration");
    }
    const report = this.getThemeReport();
    if (report === null) {
      throw new LuxBindingError(3, "theme registration");
    }
    return report;
  }
  getThemeReport() {
    this.ensureLive();
    if (typeof this.module._lux_theme_read_report !== "function") {
      return null;
    }
    let text = "";
    try {
      text = readString(this.module, this.handle, "_lux_theme_read_report");
    } catch (error) {
      if (error instanceof LuxBindingError && error.status === 3) {
        return null;
      }
      throw error;
    }
    return text === "" ? null : JSON.parse(text);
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

  readOptionalNumber(name, operation) {
    this.ensureLive();
    let output = 0;
    let availablePointer = 0;
    try {
      output = allocate(this.module, 8);
      availablePointer = allocate(this.module, 4);
      check(this.module, this.module[name](this.handle, output, availablePointer), operation);
      if (this.module.HEAPU8[availablePointer] === 0) {
        return Number.NaN;
      }
      return this.module.HEAPF64[output >>> 3];
    } finally {
      this.module._free(output);
      this.module._free(availablePointer);
    }
  }

  readBoolean(name, operation, ...args) {
    this.ensureLive();
    const output = allocate(this.module, 4);
    try {
      check(this.module, this.module[name](this.handle, ...args, output), operation);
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

  readMediaTracks(countName, lookupName, recordSize, decode, operation) {
    this.ensureLive();
    return withScratch(this.module, (take) => {
      const countPointer = take(4);
      check(this.module, this.module[countName](this.handle, countPointer), `${operation} count`);
      const count = this.module.HEAPU32[countPointer >>> 2];
      const tracks = [];
      if (count === 0) {
        return Object.freeze(tracks);
      }
      const record = take(recordSize);
      const sizePointer = take(4);
      for (let index = 0; index < count; index += 1) {
        this.module.HEAPU32[record >>> 2] = recordSize;
        this.module.HEAPU32[sizePointer >>> 2] = 0;
        const status = this.module[lookupName](this.handle, index, record, 0, sizePointer);
        if (status !== 0 && status !== 4) {
          check(this.module, status, `${operation} lookup`);
        }
        const size = this.module.HEAPU32[sizePointer >>> 2];
        tracks.push(withScratch(this.module, (takeStrings) => {
          const strings = takeStrings(size);
          this.module.HEAPU32[sizePointer >>> 2] = size;
          check(this.module, this.module[lookupName](this.handle, index, record, strings, sizePointer), `${operation} lookup`);
          return decode(this.module, record, strings);
        }));
      }
      return Object.freeze(tracks);
    });
  }

  selectMediaTrack(name, id, operation) {
    this.ensureLive();
    if (typeof id !== "string") {
      throw new TypeError("track id must be a string");
    }
    const bytes = writeString(this.module, id);
    let output = 0;
    try {
      output = allocate(this.module, 4);
      check(this.module, this.module[name](this.handle, bytes.pointer, bytes.size, output), operation);
      return this.module.HEAPU8[output] !== 0;
    } finally {
      this.module._free(bytes.pointer);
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
          this.dispatchPlayerEvent(data);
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
          this.drainTimedMetadata();
          this.drainAdRestrictions();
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
        if (trackIdEvents.has(data.type)) {
          data.trackId = textDecoder.decode(this.module.HEAPU8.slice(detailPointer, detailPointer + detailSize));
        }
        if (drmSessionEvents.has(data.type) && detailSize !== 0) {
          const session = JSON.parse(textDecoder.decode(this.module.HEAPU8.slice(detailPointer, detailPointer + detailSize)));
          data.keySystem = session.keySystem;
          data.sessionId = session.sessionId;
          data.keyStatuses = Object.freeze(session.keyStatuses.map((entry) => Object.freeze({ keyId: entry.keyId, status: entry.status })));
        }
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
        this.dispatchPlayerEvent(data);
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

  get cues() { return this.getCues(); }

  getCues() {
    this.ensureLive();
    return withScratch(this.module, (take) => {
      const countPointer = take(4);
      check(this.module, this.module._lux_text_track_cue_count(this.handle, countPointer), "cue count");
      const count = this.module.HEAPU32[countPointer >>> 2];
      const cues = [];
      if (count === 0) {
        return Object.freeze(cues);
      }
      const cuePointer = take(styledCueSize);
      const runCountPointer = take(4);
      const sizePointer = take(4);
      for (let index = 0; index < count; index += 1) {
        this.module.HEAPU32[cuePointer >>> 2] = styledCueSize;
        this.module.HEAPU32[(cuePointer + 84) >>> 2] = styledRunSize;
        this.module.HEAPU32[runCountPointer >>> 2] = 0;
        this.module.HEAPU32[sizePointer >>> 2] = 0;
        const status = this.module._lux_text_track_cue_at(
          this.handle, index, cuePointer, 0, runCountPointer, 0, sizePointer);
        if (status !== 0 && status !== 4) {
          check(this.module, status, "cue lookup");
        }
        const runCount = this.module.HEAPU32[runCountPointer >>> 2];
        const size = this.module.HEAPU32[sizePointer >>> 2];
        cues.push(withScratch(this.module, (takeBody) => {
          const runsPointer = takeBody(runCount * styledRunSize);
          const dataPointer = takeBody(size);
          this.module.HEAPU32[runCountPointer >>> 2] = runCount;
          this.module.HEAPU32[sizePointer >>> 2] = size;
          check(this.module, this.module._lux_text_track_cue_at(
            this.handle, index, cuePointer, runsPointer, runCountPointer, dataPointer, sizePointer
          ), "cue lookup");
          return readStyledCue(this.module, cuePointer, runsPointer, dataPointer);
        }));
      }
      return Object.freeze(cues);
    });
  }

  addCue(cue) {
    this.ensureLive();
    const encoded = encodeStyledCue(cue);
    return withScratch(this.module, (take) => {
      const cuePointer = take(styledCueSize);
      const runsPointer = take(encoded.records.length * styledRunSize);
      const dataPointer = take(encoded.dataSize);
      const idPointer = take(8);
      const addedPointer = take(4);
      writeStyledCue(this.module, encoded, cuePointer, runsPointer, dataPointer);
      check(this.module, this.module._lux_text_track_add_cue(
        this.handle, cuePointer, runsPointer, dataPointer, encoded.dataSize, idPointer, addedPointer
      ), "add cue");
      return this.module.HEAPU8[addedPointer] === 0 ? null : this.module.HEAPU64[idPointer >>> 3];
    });
  }

  addBitmapCue(cue) {
    this.ensureLive();
    if (cue === null || typeof cue !== "object") {
      throw new TypeError("cue must be an object");
    }
    if (!(cue.rgba instanceof Uint8Array) && !(cue.rgba instanceof Uint8ClampedArray)) {
      throw new TypeError("bitmap cue pixels must be a Uint8Array or Uint8ClampedArray");
    }
    const assignId = cue.id === undefined;
    const id = assignId ? 0n : encodeCueId(cue.id);
    return withScratch(this.module, (take) => {
      const cuePointer = take(bitmapCueSize);
      const pixels = take(cue.rgba.length);
      const idPointer = take(8);
      const addedPointer = take(4);
      const view = new DataView(this.module.HEAPU8.buffer, cuePointer, bitmapCueSize);
      view.setUint32(0, bitmapCueSize, true);
      view.setUint32(4, flagBits([cue.hasRegion ?? false, assignId]), true);
      view.setBigUint64(8, id, true);
      view.setFloat64(16, cue.startTime, true);
      view.setFloat64(24, cue.endTime, true);
      view.setFloat64(32, cue.regionXPercent ?? 0, true);
      view.setFloat64(40, cue.regionYPercent ?? 0, true);
      view.setFloat64(48, cue.regionWidthPercent ?? 100, true);
      view.setFloat64(56, cue.regionHeightPercent ?? 100, true);
      view.setUint32(64, cue.width, true);
      view.setUint32(68, cue.height, true);
      this.module.HEAPU8.set(cue.rgba, pixels);
      check(this.module, this.module._lux_text_track_add_bitmap_cue(
        this.handle, cuePointer, pixels, cue.rgba.length, idPointer, addedPointer
      ), "add bitmap cue");
      return this.module.HEAPU8[addedPointer] === 0 ? null : this.module.HEAPU64[idPointer >>> 3];
    });
  }

  removeCue(id) {
    this.ensureLive();
    check(this.module, this.module._lux_text_track_remove_cue(this.handle, encodeCueId(id)), "remove cue");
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
