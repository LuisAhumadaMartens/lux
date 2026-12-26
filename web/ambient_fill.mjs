export const AMBIENT_MAX_EDGE = 256;
export const AMBIENT_SAMPLE_INTERVAL_MS = 100;
export const AMBIENT_CROSS_FADE_MS = 100;
export const AMBIENT_FADE_IN_MS = 200;
export const AMBIENT_MAX_BLUR_PERCENT = 25;
export const AMBIENT_MAX_OPERATIONS = 8;
export const AMBIENT_NOISE_TILE = 64;
export const AMBIENT_SETTLE_MS = 1000;
export const AMBIENT_MAX_EFFECT_PARAMETERS = 16;
export const AMBIENT_MAX_EFFECT_NAME_LENGTH = 128;
export const AMBIENT_FRAME_EVENT = "luxframedrawn";
export const AMBIENT_BACKDROP_EVENT = "luxbackdropchange";

const configIntervalMs = 500;
const slotCount = 2;
const maxBlurSigma = 4;
const blurTaps = 12;
const operationKinds = Object.freeze(
  ["brightness", "contrast", "saturate", "tint", "opacity", "vignette", "noise"]);
const tintKind = operationKinds.indexOf("tint");
const effectNamePattern = /^[a-z][a-z0-9]*(\.[a-z][a-z0-9_]*){2,7}$/;
const effectParameterPattern = /^[a-z][a-z0-9_]{0,31}$/;
const effectParameterVectors = AMBIENT_MAX_EFFECT_PARAMETERS / 4;
const paletteToXyz = Object.freeze({
  "display-p3": {
    exponent: null,
    matrix: [
      [608311 / 1250200, 189793 / 714400, 198249 / 1000160],
      [35783 / 156275, 247089 / 357200, 198249 / 2500400],
      [0, 32229 / 714400, 5220557 / 5000800],
    ],
  },
  rec2020: {
    exponent: 2.4,
    matrix: [
      [63426534 / 99577255, 20160776 / 139408157, 47086771 / 278816314],
      [26158966 / 99577255, 472592308 / 697040785, 8267143 / 139408157],
      [0, 19567812 / 697040785, 295819943 / 278816314],
    ],
  },
});
const xyzToSrgb = Object.freeze([
  [12831 / 3959, -329 / 214, -1974 / 3959],
  [-851781 / 878810, 1648619 / 878810, 36519 / 878810],
  [705 / 12673, -2585 / 12673, 705 / 667],
]);
const lowMemoryGib = 1;
const mediaQueries = Object.freeze({
  reducedMotion: "(prefers-reduced-motion: reduce)",
  reducedTransparency: "(prefers-reduced-transparency: reduce)",
  moreContrast: "(prefers-contrast: more)",
  forcedColours: "(forced-colors: active)",
});

function positive(value) {
  return Number.isFinite(value) && value > 0;
}

export function ambientLowMemory(profile, memoryGib) {
  return profile === "low_memory"
    || ((profile === undefined || profile === "auto") && positive(memoryGib) && memoryGib <= lowMemoryGib);
}

export function ambientWorkingSize(box) {
  const width = Math.floor(box.width);
  const height = Math.floor(box.height);
  if (!positive(width) || !positive(height)) return { width: 0, height: 0 };
  const divisor = Math.max(width, height, AMBIENT_MAX_EDGE);
  const scale = (side) => Math.max(1, Math.floor(side * AMBIENT_MAX_EDGE / divisor));
  return { width: scale(width), height: scale(height) };
}

export function ambientBlurRadius(box, working, percent) {
  if (!positive(box.width) || !positive(box.height) || !positive(percent)) return { x: 0, y: 0 };
  const radius = Math.min(box.width, box.height) * Math.min(percent, AMBIENT_MAX_BLUR_PERCENT) / 100;
  return { x: radius * working.width / box.width, y: radius * working.height / box.height };
}

function transform(matrix, vector) {
  return matrix.map((row) => row[0] * vector[0] + row[1] * vector[1] + row[2] * vector[2]);
}

function srgbDecode(value) {
  const magnitude = Math.abs(value);
  return magnitude <= 0.04045 ? value / 12.92 : Math.sign(value) * ((magnitude + 0.055) / 1.055) ** 2.4;
}

function srgbEncode(value) {
  const magnitude = Math.abs(value);
  return magnitude <= 0.0031308 ? value * 12.92 : Math.sign(value) * (1.055 * magnitude ** (1 / 2.4) - 0.055);
}

function srgbTint(colour) {
  const channels = [colour?.red, colour?.green, colour?.blue];
  if (!channels.every(Number.isFinite) || !Number.isFinite(colour.alpha)) return null;
  let srgb = channels;
  if (colour.space !== "srgb") {
    if (!Object.hasOwn(paletteToXyz, colour.space)) return null;
    const { matrix, exponent } = paletteToXyz[colour.space];
    const linear = channels.map((value) => (exponent === null
      ? srgbDecode(value) : Math.sign(value) * Math.abs(value) ** exponent));
    srgb = transform(xyzToSrgb, transform(matrix, linear)).map(srgbEncode);
  }
  return [...srgb, colour.alpha].map((value) => Math.round(Math.min(Math.max(value, 0), 1) * 255) / 255);
}

function stackEffect(effect) {
  if (effect === null || typeof effect !== "object" || typeof effect.name !== "string") return null;
  const listed = effect.parameters === undefined ? {} : effect.parameters;
  if (listed === null || typeof listed !== "object" || Array.isArray(listed)) return null;
  const entries = Object.entries(listed);
  if (!entries.every(([, value]) => Number.isFinite(value))) return null;
  return { name: effect.name, parameters: Object.fromEntries(entries) };
}

function rejectedEffect(status) {
  return { status, entry: null };
}

export function ambientEffectRegistration(effect) {
  if (effect === null || typeof effect !== "object") return rejectedEffect("invalid_name");
  const { name, fragment, parameters = [], blur = false, passes = 1 } = effect;
  if (typeof name !== "string" || name.length > AMBIENT_MAX_EFFECT_NAME_LENGTH || !effectNamePattern.test(name)) {
    return rejectedEffect("invalid_name");
  }
  if (!Array.isArray(parameters) || parameters.length > AMBIENT_MAX_EFFECT_PARAMETERS || typeof blur !== "boolean") {
    return rejectedEffect("invalid_parameters");
  }
  const declared = [];
  const names = new Set();
  for (const parameter of parameters) {
    const value = parameter?.value === undefined ? 0 : parameter.value;
    if (typeof parameter?.name !== "string" || !effectParameterPattern.test(parameter.name)
        || names.has(parameter.name) || !Number.isFinite(value)) {
      return rejectedEffect("invalid_parameters");
    }
    names.add(parameter.name);
    declared.push(Object.freeze({ name: parameter.name, value }));
  }
  if (passes !== 1) return rejectedEffect("unsupported_passes");
  if (typeof fragment !== "string" || fragment === "") return rejectedEffect("missing_shader");
  return {
    status: "registered",
    entry: Object.freeze({ name, fragment, blur, parameters: Object.freeze(declared) }),
  };
}

export function ambientEffectValues(entry, requested) {
  const values = new Array(AMBIENT_MAX_EFFECT_PARAMETERS).fill(0);
  const slots = new Map();
  for (const [index, parameter] of entry.parameters.entries()) {
    values[index] = parameter.value;
    slots.set(parameter.name, index);
  }
  for (const [name, value] of Object.entries(requested ?? {})) {
    const slot = slots.get(name);
    if (slot === undefined || !Number.isFinite(value)) return null;
    values[slot] = value;
  }
  return values;
}

export function ambientFilterStack(name, filters) {
  if (typeof name !== "string" || name === "") return { blur: 0, operations: [], effect: null };
  const stack = filters !== null && typeof filters === "object" && Object.hasOwn(filters, name)
    ? filters[name] : undefined;
  const listed = stack?.operations;
  if (!Array.isArray(listed)) return null;
  let blur = 0;
  const operations = [];
  for (const [index, operation] of listed.entries()) {
    if (operation?.op === "blur") {
      if (index !== 0 || operation.radius_px !== undefined) return null;
      const percent = Number.isFinite(operation.radius_percent) ? operation.radius_percent : 0;
      blur = Math.min(Math.max(percent, 0), AMBIENT_MAX_BLUR_PERCENT);
      continue;
    }
    const kind = operationKinds.indexOf(operation?.op);
    if (kind < 0 || operations.length >= AMBIENT_MAX_OPERATIONS) return null;
    const tint = kind === tintKind ? srgbTint(operation.color) : [0, 0, 0, 0];
    if (tint === null) return null;
    operations.push({ kind, amount: Number.isFinite(operation.amount) ? operation.amount : 1, tint });
  }
  return { blur, operations, effect: stackEffect(stack.effect) };
}

export function ambientNoiseTile() {
  const tile = new Uint8Array(AMBIENT_NOISE_TILE * AMBIENT_NOISE_TILE);
  for (let y = 0; y < AMBIENT_NOISE_TILE; y += 1) {
    for (let x = 0; x < AMBIENT_NOISE_TILE; x += 1) {
      let hash = (Math.imul(x, 0x9e3779b1) + Math.imul(y, 0x85ebca77)) >>> 0;
      hash ^= hash >>> 15;
      hash = Math.imul(hash, 0x2c1b3c6d);
      hash ^= hash >>> 12;
      hash = Math.imul(hash, 0x297a2d39);
      hash ^= hash >>> 15;
      tile[y * AMBIENT_NOISE_TILE + x] = hash >>> 24;
    }
  }
  return tile;
}

export function ambientExposed(box, picture, fit) {
  if (!positive(box.width) || !positive(box.height) || !positive(picture.width) || !positive(picture.height)) {
    return false;
  }
  if (fit === "cover" || fit === "stretch") return false;
  const scale = Math.min(box.width / picture.width, box.height / picture.height);
  return box.width - picture.width * scale >= 1 || box.height - picture.height * scale >= 1;
}

export function ambientCrop(box, picture) {
  const scale = Math.max(box.width / picture.width, box.height / picture.height);
  const width = box.width / (picture.width * scale);
  const height = box.height / (picture.height * scale);
  return { x: (1 - width) / 2, y: (1 - height) / 2, width, height };
}

export class AmbientSchedule {
  #source = null;
  #disabled = false;
  #stale = false;
  #restyled = false;
  #working = { width: 0, height: 0 };
  #older = null;
  #newest = null;
  #sampledAt = 0;
  #fadeAt = 0;

  get sampled() {
    return this.#newest !== null;
  }

  get disabled() {
    return this.#disabled;
  }

  advance({ requested, source, newFrame, canSample, box, now }) {
    if (source !== this.#source) {
      this.discard();
      this.#source = source;
      this.#disabled = false;
    }
    const working = ambientWorkingSize(box);
    if (!requested || this.#disabled || working.width === 0) {
      this.discard();
      return null;
    }
    if (working.width !== this.#working.width || working.height !== this.#working.height) {
      this.discard();
      this.#working = working;
    }
    if (newFrame) this.#stale = true;
    const duration = () => (this.#older === null ? AMBIENT_FADE_IN_MS : AMBIENT_CROSS_FADE_MS);
    const fading = this.#newest !== null && now - this.#fadeAt < duration();
    let sample = null;
    if (this.#newest === null) {
      if (canSample) sample = 0;
    } else if ((canSample || this.#restyled) && this.#stale && !fading
        && now - this.#sampledAt >= AMBIENT_SAMPLE_INTERVAL_MS) {
      this.#older = this.#newest;
      sample = (this.#newest + 1) % slotCount;
    }
    if (sample !== null) {
      this.#newest = sample;
      this.#stale = false;
      this.#restyled = false;
      this.#sampledAt = now;
      this.#fadeAt = now;
    }
    const restyling = this.#restyled;
    if (this.#newest === null) {
      return { working, sample, under: null, over: null, overOpacity: 0, fading: false, restyling };
    }
    const overOpacity = Math.min(Math.max((now - this.#fadeAt) / duration(), 0), 1);
    if (overOpacity >= 1 && this.#older !== null) {
      this.#older = null;
      this.#fadeAt = now - AMBIENT_FADE_IN_MS;
    }
    return {
      working, sample, under: this.#older, over: this.#newest, overOpacity, fading: overOpacity < 1, restyling,
    };
  }

  restyle() {
    if (this.#newest === null) return;
    this.#stale = true;
    this.#restyled = true;
  }

  disable() {
    this.#disabled = true;
    this.discard();
  }

  discard() {
    this.#older = null;
    this.#newest = null;
    this.#stale = false;
    this.#restyled = false;
    this.#working = { width: 0, height: 0 };
  }
}

const vertexSource = `#version 300 es
uniform vec4 crop;
uniform bool flipped;
out vec2 position;
void main() {
  vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
  vec2 oriented = flipped ? vec2(corner.x, 1.0 - corner.y) : corner;
  position = crop.xy + oriented * crop.zw;
}`;

const fragmentSource = `#version 300 es
precision highp float;
uniform sampler2D image;
uniform vec2 direction;
uniform float sigma;
uniform float opacity;
in vec2 position;
out vec4 colour;
void main() {
  vec4 total = texture(image, position);
  float weights = 1.0;
  if (sigma > 0.0) {
    for (int tap = 1; tap <= ${blurTaps}; ++tap) {
      float offset = float(tap);
      float weight = exp(-0.5 * offset * offset / (sigma * sigma));
      total += weight * (texture(image, position + direction * offset)
          + texture(image, position - direction * offset));
      weights += 2.0 * weight;
    }
  }
  colour = total / weights * opacity;
}`;

const filterSource = `#version 300 es
precision highp float;
precision highp int;
uniform sampler2D image;
uniform highp sampler2D noise;
uniform vec2 extent;
uniform int count;
uniform vec2 operations[${AMBIENT_MAX_OPERATIONS}];
uniform vec4 tints[${AMBIENT_MAX_OPERATIONS}];
in vec2 position;
out vec4 colour;

vec4 composite(vec4 under, vec3 over, float coverage) {
  float kept = under.a * (1.0 - coverage);
  float alpha = coverage + kept;
  if (alpha <= 0.0) return under;
  return clamp(vec4((over * coverage + under.rgb * kept) / alpha, alpha), 0.0, 1.0);
}

float vignetteRamp() {
  vec2 centred = gl_FragCoord.xy / extent * 2.0 - 1.0;
  return clamp((sqrt(dot(centred, centred) / 2.0) - 0.5) * 2.0, 0.0, 1.0);
}

vec4 applied(int index, vec4 pixel) {
  int kind = int(operations[index].x);
  float amount = operations[index].y;
  if (kind == ${operationKinds.indexOf("brightness")}) return clamp(vec4(pixel.rgb * amount, pixel.a), 0.0, 1.0);
  if (kind == ${operationKinds.indexOf("contrast")}) {
    return clamp(vec4(pixel.rgb * amount + (0.5 - 0.5 * amount), pixel.a), 0.0, 1.0);
  }
  if (kind == ${operationKinds.indexOf("saturate")}) {
    float grey = dot(pixel.rgb, vec3(0.213, 0.715, 0.072));
    return clamp(vec4(grey + (pixel.rgb - grey) * amount, pixel.a), 0.0, 1.0);
  }
  if (kind == ${tintKind}) return composite(pixel, tints[index].rgb, amount * tints[index].a);
  if (kind == ${operationKinds.indexOf("opacity")}) return clamp(vec4(pixel.rgb, pixel.a * amount), 0.0, 1.0);
  if (kind == ${operationKinds.indexOf("vignette")}) return composite(pixel, vec3(0.0), amount * vignetteRamp());
  float value = texelFetch(noise, ivec2(gl_FragCoord.xy) % ${AMBIENT_NOISE_TILE}, 0).r;
  return clamp(vec4(pixel.rgb + amount * (2.0 * value - 1.0), pixel.a), 0.0, 1.0);
}

void main() {
  vec4 pixel = texture(image, position);
  for (int index = 0; index < count; ++index) {
    pixel = applied(index, pixel);
  }
  colour = vec4(pixel.rgb * pixel.a, pixel.a);
}`;

function compile(gl, type, source) {
  const shader = gl.createShader(type);
  if (!shader) return null;
  gl.shaderSource(shader, source);
  gl.compileShader(shader);
  if (gl.getShaderParameter(shader, gl.COMPILE_STATUS)) return shader;
  gl.deleteShader(shader);
  return null;
}

function effectUniforms(gl, program) {
  const active = new Map();
  const count = gl.getProgramParameter(program, gl.ACTIVE_UNIFORMS);
  for (let index = 0; index < count; index += 1) {
    const uniform = gl.getActiveUniform(program, index);
    if (uniform) active.set(uniform.name.replace(/\[0\]$/, ""), uniform);
  }
  const typed = (name, type, size) => {
    const uniform = active.get(name);
    return uniform === undefined || (uniform.type === type && uniform.size <= size);
  };
  if (!typed("image", gl.SAMPLER_2D, 1) || !typed("extent", gl.FLOAT_VEC2, 1)
      || !typed("parameters", gl.FLOAT_VEC4, effectParameterVectors)) {
    return null;
  }
  const uniform = (name) => gl.getUniformLocation(program, name);
  return {
    crop: uniform("crop"), flipped: uniform("flipped"), image: uniform("image"), extent: uniform("extent"),
    parameters: uniform("parameters"), parameterCount: (active.get("parameters")?.size ?? 0) * 4,
  };
}

function createProgram(gl, source) {
  const vertex = compile(gl, gl.VERTEX_SHADER, vertexSource);
  const fragment = compile(gl, gl.FRAGMENT_SHADER, source);
  const program = vertex && fragment ? gl.createProgram() : null;
  if (program) {
    gl.attachShader(program, vertex);
    gl.attachShader(program, fragment);
    gl.linkProgram(program);
  }
  if (vertex) gl.deleteShader(vertex);
  if (fragment) gl.deleteShader(fragment);
  if (program && gl.getProgramParameter(program, gl.LINK_STATUS)) return program;
  if (program) gl.deleteProgram(program);
  return null;
}

function createTexture(gl) {
  const texture = gl.createTexture();
  gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  return texture;
}

function createTarget(gl, width, height) {
  const texture = createTexture(gl);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
  const framebuffer = gl.createFramebuffer();
  gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
  gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, texture, 0);
  return { texture, framebuffer, width, height };
}

function createNoise(gl) {
  const texture = createTexture(gl);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.R8, AMBIENT_NOISE_TILE, AMBIENT_NOISE_TILE, 0, gl.RED, gl.UNSIGNED_BYTE,
    ambientNoiseTile());
  return texture;
}

export function ambientBlurPlan(working, radius) {
  const sizes = [{ width: working.width, height: working.height }];
  let sigma = { x: radius.x, y: radius.y };
  while (Math.max(sigma.x, sigma.y) > maxBlurSigma) {
    const last = sizes.at(-1);
    const next = { width: Math.max(1, Math.floor(last.width / 2)), height: Math.max(1, Math.floor(last.height / 2)) };
    if (next.width === last.width && next.height === last.height) break;
    sigma = { x: sigma.x * next.width / last.width, y: sigma.y * next.height / last.height };
    sizes.push(next);
  }
  return { sizes, sigma };
}

export class AmbientRenderer {
  #canvas;
  #gl = null;
  #resources = null;
  #samplingContext = null;
  #onRestored;

  constructor(canvas, onRestored = () => {}) {
    this.#canvas = canvas;
    this.#onRestored = onRestored;
    this.#gl = canvas.getContext("webgl2", {
      alpha: true, premultipliedAlpha: true, antialias: false, depth: false, stencil: false,
      powerPreference: "low-power",
    });
    if (!this.#gl) return;
    canvas.addEventListener("webglcontextlost", this.#lose);
    canvas.addEventListener("webglcontextrestored", this.#restore);
    this.#create();
  }

  get available() {
    return this.#resources !== null && !this.#gl.isContextLost();
  }

  get supported() {
    return this.#gl !== null;
  }

  sample(slot, source, { working, crop, radius, operations = [], effect = null }) {
    if (!this.available) return false;
    const gl = this.#gl;
    const resources = this.#resources;
    if (source === null) {
      if (!resources.uploaded) return false;
    } else {
      resources.uploaded = false;
      try {
        const image = this.#uploadSource(source, working, crop);
        if (!image) return false;
        gl.bindTexture(gl.TEXTURE_2D, resources.upload);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, image);
        if (gl.getError() !== gl.NO_ERROR) {
          this.#samplingContext = null;
          return false;
        }
        resources.uploadCropped = image !== source;
      } catch {
        this.#samplingContext = null;
        return false;
      }
    }
    const compiled = effect === null ? null : this.#effectProgram(effect.entry);
    const final = compiled !== null || operations.length > 0;
    const { sizes, sigma } = ambientBlurPlan(working, compiled !== null && !effect.entry.blur ? { x: 0, y: 0 } : radius);
    this.#retireScratch(working);
    gl.useProgram(resources.program);
    gl.disable(gl.BLEND);
    let texture = resources.upload;
    if (!resources.uploadCropped) {
      const target = this.#scratch(working, "a");
      this.#draw(target, texture, { crop: [crop.x, crop.y, crop.width, crop.height] });
      texture = target.texture;
    }
    for (const size of sizes.slice(1)) {
      const next = this.#scratch(size, "a");
      this.#draw(next, texture, {});
      texture = next.texture;
    }
    const last = sizes.at(-1);
    const across = this.#scratch(last, "b");
    this.#draw(across, texture, { sigma: sigma.x, direction: [1 / last.width, 0] });
    const size = final ? working : last;
    let held = resources.slots[slot];
    if (held === null || held.width !== size.width || held.height !== size.height) {
      this.#release(held);
      held = createTarget(gl, size.width, size.height);
      resources.slots[slot] = held;
    }
    const blurred = final ? this.#scratch(last, "c") : held;
    this.#draw(blurred, across.texture, { sigma: sigma.y, direction: [0, 1 / last.height] });
    if (compiled !== null) this.#effect(held, blurred.texture, compiled, effect.values);
    else if (operations.length > 0) this.#filter(held, blurred.texture, operations);
    resources.uploaded = gl.getError() === gl.NO_ERROR;
    return resources.uploaded;
  }

  composite({ working, under, over, overOpacity }) {
    if (!this.available) return false;
    const gl = this.#gl;
    const resources = this.#resources;
    if (this.#canvas.width !== working.width) this.#canvas.width = working.width;
    if (this.#canvas.height !== working.height) this.#canvas.height = working.height;
    gl.useProgram(resources.program);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, working.width, working.height);
    gl.clearColor(0, 0, 0, 0);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.disable(gl.BLEND);
    const below = under === null ? null : resources.slots[under];
    if (below !== null) this.#apply(below.texture, { flipped: true });
    const above = over === null ? null : resources.slots[over];
    if (above !== null && overOpacity > 0) {
      if (below !== null) {
        gl.enable(gl.BLEND);
        gl.blendColor(0, 0, 0, overOpacity);
        gl.blendFunc(gl.CONSTANT_ALPHA, gl.ONE_MINUS_CONSTANT_ALPHA);
      }
      this.#apply(above.texture, { opacity: below === null ? overOpacity : 1, flipped: true });
    }
    return gl.getError() === gl.NO_ERROR;
  }

  dispose() {
    this.#samplingContext = null;
    if (!this.#gl) return;
    this.#canvas.removeEventListener("webglcontextlost", this.#lose);
    this.#canvas.removeEventListener("webglcontextrestored", this.#restore);
    const resources = this.#resources;
    this.#resources = null;
    if (resources) {
      resources.slots.forEach((target) => this.#release(target));
      resources.scratch.forEach((target) => this.#release(target));
      this.#gl.deleteTexture(resources.upload);
      this.#gl.deleteTexture(resources.noise);
      this.#gl.deleteProgram(resources.program);
      this.#gl.deleteProgram(resources.filterProgram);
      resources.effects.forEach(({ program }) => this.#gl.deleteProgram(program));
    }
    this.#gl.getExtension("WEBGL_lose_context")?.loseContext();
    this.#gl = null;
  }

  #create() {
    const gl = this.#gl;
    if (gl.isContextLost()) return;
    const program = createProgram(gl, fragmentSource);
    const filterProgram = program ? createProgram(gl, filterSource) : null;
    if (!filterProgram) {
      if (program) gl.deleteProgram(program);
      return;
    }
    const uniform = (name) => gl.getUniformLocation(program, name);
    const filterUniform = (name) => gl.getUniformLocation(filterProgram, name);
    gl.useProgram(filterProgram);
    gl.uniform1i(filterUniform("noise"), 1);
    this.#resources = {
      program,
      filterProgram,
      noise: createNoise(gl),
      upload: createTexture(gl),
      uploaded: false,
      uploadCropped: false,
      slots: new Array(slotCount).fill(null),
      scratch: new Map(),
      scratchFor: "",
      effects: new Map(),
      uniforms: {
        crop: uniform("crop"), flipped: uniform("flipped"), direction: uniform("direction"),
        sigma: uniform("sigma"), opacity: uniform("opacity"),
      },
      filterUniforms: {
        crop: filterUniform("crop"), flipped: filterUniform("flipped"), extent: filterUniform("extent"),
        count: filterUniform("count"), operations: filterUniform("operations[0]"), tints: filterUniform("tints[0]"),
      },
    };
  }

  #uploadSource(source, working, crop) {
    const width = source.videoWidth ?? source.displayWidth ?? source.width;
    const height = source.videoHeight ?? source.displayHeight ?? source.height;
    if (!(width > working.width || height > working.height) || ArrayBuffer.isView(source.data)) return source;
    if (!this.#samplingContext) {
      const canvas = this.#canvas.ownerDocument?.createElement("canvas")
        ?? new OffscreenCanvas(working.width, working.height);
      canvas.width = working.width;
      canvas.height = working.height;
      this.#samplingContext = canvas.getContext("2d");
      if (!this.#samplingContext) return null;
    }
    const canvas = this.#samplingContext.canvas;
    if (canvas.width !== working.width) canvas.width = working.width;
    if (canvas.height !== working.height) canvas.height = working.height;
    if (this.#samplingContext.isContextLost?.()) {
      this.#samplingContext = null;
      return null;
    }
    const drawWidth = working.width / crop.width;
    const drawHeight = working.height / crop.height;
    this.#samplingContext.clearRect(0, 0, working.width, working.height);
    this.#samplingContext.drawImage(source, -crop.x * drawWidth, -crop.y * drawHeight, drawWidth, drawHeight);
    return canvas;
  }

  #retireScratch(working) {
    const size = `${working.width}x${working.height}`;
    const resources = this.#resources;
    if (resources.scratchFor === size) return;
    resources.scratch.forEach((target) => this.#release(target));
    resources.scratch.clear();
    resources.scratchFor = size;
  }

  #scratch(size, role) {
    const key = `${role}${size.width}x${size.height}`;
    let target = this.#resources.scratch.get(key);
    if (target === undefined) {
      target = createTarget(this.#gl, size.width, size.height);
      this.#resources.scratch.set(key, target);
    }
    return target;
  }

  #draw(target, texture, options) {
    const gl = this.#gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, target.framebuffer);
    gl.viewport(0, 0, target.width, target.height);
    this.#apply(texture, options);
  }

  #filter(target, texture, operations) {
    const gl = this.#gl;
    const { filterProgram, filterUniforms, noise, program } = this.#resources;
    gl.bindFramebuffer(gl.FRAMEBUFFER, target.framebuffer);
    gl.viewport(0, 0, target.width, target.height);
    gl.useProgram(filterProgram);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, noise);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.uniform4f(filterUniforms.crop, 0, 0, 1, 1);
    gl.uniform1i(filterUniforms.flipped, 0);
    gl.uniform2f(filterUniforms.extent, target.width, target.height);
    gl.uniform1i(filterUniforms.count, operations.length);
    gl.uniform2fv(filterUniforms.operations, operations.flatMap(({ kind, amount }) => [kind, amount]));
    gl.uniform4fv(filterUniforms.tints, operations.flatMap(({ tint }) => tint));
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    gl.useProgram(program);
  }

  #effectProgram(entry) {
    const gl = this.#gl;
    const { effects } = this.#resources;
    const cached = effects.get(entry.name);
    if (cached?.entry === entry) return cached.uniforms === null ? null : cached;
    if (cached) gl.deleteProgram(cached.program);
    const program = createProgram(gl, entry.fragment);
    const compiled = { entry, program, uniforms: program ? effectUniforms(gl, program) : null };
    effects.set(entry.name, compiled);
    return compiled.uniforms === null ? null : compiled;
  }

  #effect(target, texture, { program, uniforms }, values) {
    const gl = this.#gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, target.framebuffer);
    gl.viewport(0, 0, target.width, target.height);
    gl.useProgram(program);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.uniform1i(uniforms.image, 0);
    gl.uniform4f(uniforms.crop, 0, 0, 1, 1);
    gl.uniform1i(uniforms.flipped, 0);
    gl.uniform2f(uniforms.extent, target.width, target.height);
    if (uniforms.parameterCount > 0) gl.uniform4fv(uniforms.parameters, values.slice(0, uniforms.parameterCount));
    gl.enable(gl.BLEND);
    gl.blendFuncSeparate(gl.SRC_ALPHA, gl.ZERO, gl.ONE, gl.ZERO);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    gl.disable(gl.BLEND);
    gl.useProgram(this.#resources.program);
  }

  #apply(texture, { crop = [0, 0, 1, 1], flipped = false, direction = [0, 0], sigma = 0, opacity = 1 }) {
    const gl = this.#gl;
    const { uniforms } = this.#resources;
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.uniform4f(uniforms.crop, ...crop);
    gl.uniform1i(uniforms.flipped, flipped ? 1 : 0);
    gl.uniform2f(uniforms.direction, ...direction);
    gl.uniform1f(uniforms.sigma, sigma);
    gl.uniform1f(uniforms.opacity, opacity);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
  }

  #release(target) {
    if (!target) return;
    this.#gl.deleteFramebuffer(target.framebuffer);
    this.#gl.deleteTexture(target.texture);
  }

  #lose = (event) => {
    event.preventDefault();
    this.#resources = null;
  };

  #restore = () => {
    this.#create();
    this.#onRestored();
  };
}

const canvasStyle = Object.freeze({
  position: "absolute",
  inset: "0",
  width: "100%",
  height: "100%",
  "object-fit": "fill",
  "pointer-events": "none",
});

export class AmbientFill {
  #surface;
  #video;
  #picture;
  #host;
  #environment;
  #schedule = new AmbientSchedule();
  #canvas = null;
  #renderer = null;
  #requested = false;
  #load = 0;
  #encrypted = false;
  #pendingFrame = null;
  #queries = [];
  #resizeObserver = null;
  #box = null;
  #pressure = null;
  #pressured = false;
  #config = {
    stack: { blur: 0, operations: [], effect: null }, style: "", effect: null, reduced: false, lowMemory: false,
  };
  #configAt = null;
  #mediaTime = null;
  #dropped = null;
  #dimensions = null;
  #held = null;
  #listeners = [];
  #shown = false;

  constructor({
    surface, video, picture, setting, filters, playing, droppedFrames, fit, effects = () => new Map(),
  }, environment = {}) {
    this.#surface = surface;
    this.#video = video;
    this.#picture = picture;
    this.#host = { setting, filters, effects, playing, droppedFrames, fit };
    this.#environment = {
      document: globalThis.document,
      matchMedia: globalThis.matchMedia?.bind(globalThis),
      requestAnimationFrame: globalThis.requestAnimationFrame?.bind(globalThis),
      cancelAnimationFrame: globalThis.cancelAnimationFrame?.bind(globalThis),
      ResizeObserver: globalThis.ResizeObserver,
      PressureObserver: globalThis.PressureObserver,
      devicePixelRatio: () => globalThis.devicePixelRatio,
      deviceMemory: () => globalThis.navigator?.deviceMemory,
      now: () => globalThis.performance.now(),
      createRenderer: (canvas, restored) => new AmbientRenderer(canvas, restored),
      ...environment,
    };
    this.#listen(video, "encrypted", () => {
      this.#encrypted = true;
      this.#evaluate();
    });
    this.#listen(video, "emptied", () => {
      this.#encrypted = false;
      this.newLoad();
    });
    for (const type of ["loadeddata", "seeked", "playing", "resize"]) {
      this.#listen(video, type, () => this.refresh());
    }
    this.#listen(video, "seeking", () => this.#settle());
    this.#listen(picture, AMBIENT_FRAME_EVENT, (event) => this.#evaluate(event.detail));
  }

  get canvas() {
    return this.#canvas;
  }

  get shown() {
    return this.#shown;
  }

  setRequested(requested) {
    const next = requested === true && this.#attach();
    if (next === this.#requested) {
      if (next) this.refresh();
      return;
    }
    this.#requested = next;
    if (next) {
      this.#observe();
      this.#picture.setAttribute("data-lux-frames", "");
      this.#settle();
      this.refresh();
      return;
    }
    this.#release();
  }

  refresh() {
    if (!this.#requested) return;
    this.#configAt = null;
    this.#evaluate();
  }

  newLoad() {
    this.#load += 1;
    this.#mediaTime = null;
    this.#dimensions = null;
    this.#drop();
    this.#settle();
    if (this.#requested) this.#evaluate();
  }

  dispose() {
    this.setRequested(false);
    for (const [target, type, listener] of this.#listeners) {
      target.removeEventListener(type, listener);
    }
    this.#listeners = [];
  }

  #listen(target, type, listener) {
    target.addEventListener(type, listener);
    this.#listeners.push([target, type, listener]);
  }

  #attach() {
    if (this.#renderer !== null) return this.#renderer.supported;
    const canvas = this.#environment.document.createElement("canvas");
    canvas.setAttribute("part", "ambient");
    canvas.setAttribute("aria-hidden", "true");
    canvas.hidden = true;
    for (const [property, value] of Object.entries(canvasStyle)) {
      canvas.style.setProperty(property, value);
    }
    const renderer = this.#environment.createRenderer(canvas, () => {
      this.#schedule.discard();
      this.refresh();
    });
    if (!renderer.supported) return false;
    this.#surface.prepend(canvas);
    this.#canvas = canvas;
    this.#renderer = renderer;
    return true;
  }

  #observe() {
    const { document, matchMedia, ResizeObserver, PressureObserver } = this.#environment;
    document.addEventListener("visibilitychange", this.#visibilityChanged);
    this.#queries = Object.values(mediaQueries).map((query) => {
      const list = matchMedia?.(query) ?? null;
      const listener = () => this.refresh();
      list?.addEventListener?.("change", listener);
      return { list, listener };
    });
    if (ResizeObserver) {
      this.#resizeObserver = new ResizeObserver(([entry]) => {
        if (entry) {
          this.#box = entry.contentRect;
          this.refresh();
        }
      });
      this.#resizeObserver.observe(this.#surface);
    }
    if (PressureObserver) {
      this.#pressure = new PressureObserver((records) => {
        const state = records.at(-1)?.state;
        this.#pressured = state === "serious" || state === "critical";
        this.refresh();
      });
      Promise.resolve(this.#pressure.observe("cpu", { sampleInterval: 1000 })).catch(() => {});
    }
  }

  #release() {
    this.#cancel();
    this.#environment.document.removeEventListener("visibilitychange", this.#visibilityChanged);
    for (const { list, listener } of this.#queries) {
      list?.removeEventListener?.("change", listener);
    }
    this.#queries = [];
    this.#resizeObserver?.disconnect();
    this.#resizeObserver = null;
    this.#box = null;
    this.#pressure?.disconnect();
    this.#pressure = null;
    this.#pressured = false;
    this.#schedule.discard();
    this.#drop();
    this.#picture.removeAttribute("data-lux-frames");
    this.#hide();
  }

  #settle() {
    this.#dropped = null;
  }

  #visibilityChanged = () => this.#settle();

  #configure(now) {
    if (this.#configAt !== null && now - this.#configAt < configIntervalMs) return;
    this.#configAt = now;
    const { setting, filters } = this.#host;
    const profile = setting("perf.profile");
    const memory = this.#environment.deviceMemory();
    const name = setting("ui.video.fill.filter");
    const stack = ambientFilterStack(name, typeof name === "string" && name !== "" ? filters() : undefined);
    const style = JSON.stringify(stack);
    const effect = this.#effect(stack);
    if (style !== this.#config.style || effect?.entry !== this.#config.effect?.entry) this.#schedule.restyle();
    this.#config = {
      stack,
      style,
      effect,
      reduced: setting("ui.motion.reduce") === "always",
      lowMemory: ambientLowMemory(profile, memory),
    };
  }

  #effect(stack) {
    const named = stack?.effect ?? null;
    if (named === null) return null;
    const registered = this.#host.effects();
    const entry = registered instanceof Map ? registered.get(named.name) : undefined;
    if (entry === undefined) return null;
    const values = ambientEffectValues(entry, named.parameters);
    return values === null ? null : { entry, values };
  }

  #allowed() {
    const { stack, reduced, lowMemory } = this.#config;
    return stack !== null && !reduced && !lowMemory && !this.#pressured && !this.#encrypted
      && !this.#video.mediaKeys
      && !Object.values(mediaQueries).some((query) => this.#environment.matchMedia?.(query).matches === true);
  }

  #size() {
    const box = this.#box ?? this.#surface.getBoundingClientRect();
    const ratio = this.#environment.devicePixelRatio();
    const scale = positive(ratio) ? ratio : 1;
    return { width: Math.round(box.width * scale), height: Math.round(box.height * scale) };
  }

  #source(frame) {
    if (frame) {
      return { image: frame.frame, width: frame.displayWidth, height: frame.displayHeight, newFrame: true };
    }
    const video = this.#video;
    if (video.hidden) return this.#held === null ? null : { ...this.#held, newFrame: false };
    const ready = video.readyState >= 2 && !video.seeking;
    return {
      image: ready ? video : null,
      width: video.videoWidth,
      height: video.videoHeight,
      newFrame: ready && video.currentTime !== this.#mediaTime,
    };
  }

  #watchDroppedFrames(now, playing) {
    if (!playing || !this.#schedule.sampled) {
      this.#dropped = null;
      return;
    }
    if (this.#dropped !== null && now - this.#dropped.checkedAt < AMBIENT_SAMPLE_INTERVAL_MS) return;
    const reported = this.#host.droppedFrames();
    if (typeof reported !== "number" && typeof reported !== "bigint") return;
    const count = Number(reported);
    const settledAt = this.#dropped?.settledAt ?? now + AMBIENT_SETTLE_MS;
    if (this.#dropped !== null && now >= settledAt && count > this.#dropped.count) {
      this.#schedule.disable();
    }
    this.#dropped = { count, checkedAt: now, settledAt };
  }

  #evaluate(frame = null) {
    if (!this.#requested) return;
    const now = this.#environment.now();
    this.#configure(now);
    const playing = this.#host.playing();
    this.#watchDroppedFrames(now, playing);
    const source = this.#source(frame);
    const box = this.#size();
    const picture = source ?? this.#dimensions ?? { width: 0, height: 0 };
    if (source !== null) this.#dimensions = { width: source.width, height: source.height };
    const requested = this.#allowed() && ambientExposed(box, picture, this.#host.fit());
    const plan = this.#schedule.advance({
      requested,
      source: this.#load,
      newFrame: source?.newFrame === true,
      canSample: source !== null && source.image !== null && this.#renderer.available,
      box,
      now,
    });
    if (plan === null || !this.#renderer.available) {
      if (!this.#renderer.available) this.#schedule.discard();
      this.#hide();
    } else {
      this.#present(plan, source, box);
    }
    this.#retain(frame, plan);
    const settling = plan?.fading === true || plan?.restyling === true;
    if (requested && !this.#schedule.disabled && (playing || settling || this.#held !== null)) {
      this.#request();
    } else {
      this.#cancel();
    }
  }

  #retain(frame, plan) {
    if (plan === null || this.#schedule.disabled || plan.sample !== null) {
      this.#drop();
      return;
    }
    if (!frame) return;
    this.#drop();
    const image = frame.frame.clone?.();
    if (image) this.#held = { image, width: frame.displayWidth, height: frame.displayHeight };
  }

  #drop() {
    this.#held?.image.close();
    this.#held = null;
  }

  #present(plan, source, box) {
    if (plan.sample !== null) {
      const image = source?.image ?? null;
      const sampled = this.#renderer.sample(plan.sample, image, {
        working: plan.working,
        crop: ambientCrop(box, source ?? this.#dimensions),
        radius: ambientBlurRadius(box, plan.working, this.#config.stack.blur),
        operations: this.#config.stack.operations,
        effect: this.#config.effect,
      });
      if (!sampled) {
        this.#schedule.disable();
        this.#hide();
        return;
      }
      if (image === this.#video) this.#mediaTime = this.#video.currentTime;
    }
    if (plan.over === null) {
      this.#hide();
      return;
    }
    if (!this.#renderer.composite(plan)) {
      this.#schedule.disable();
      this.#hide();
      return;
    }
    this.#canvas.hidden = false;
    this.#setShown(true);
  }

  #hide() {
    if (this.#canvas !== null) this.#canvas.hidden = true;
    this.#setShown(false);
  }

  #setShown(shown) {
    if (shown === this.#shown) return;
    this.#shown = shown;
    if (shown) this.#picture.setAttribute("data-lux-backdrop", "");
    else this.#picture.removeAttribute("data-lux-backdrop");
    this.#picture.dispatchEvent(new Event(AMBIENT_BACKDROP_EVENT));
  }

  #request() {
    if (this.#pendingFrame !== null) return;
    this.#pendingFrame = this.#environment.requestAnimationFrame(() => {
      this.#pendingFrame = null;
      this.#evaluate();
    });
  }

  #cancel() {
    if (this.#pendingFrame === null) return;
    this.#environment.cancelAnimationFrame(this.#pendingFrame);
    this.#pendingFrame = null;
  }
}
