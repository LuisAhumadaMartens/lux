const text = { type: "string" };
const number = { type: "number" };
const boolean = { type: "boolean" };
const nullable = (inner) => ({ oneOf: [{ type: "null" }, inner] });
const choice = (...values) => ({ type: "enum", values });
const array = (items) => ({ type: "array", items });
const pair = { type: "tuple", items: [number, number] };
const args = { type: "record", values: { oneOf: [number, text] } };
const object = (members, optional = []) => ({ type: "object", members, optional });

const presentation = choice("inline", "fullscreen", "picture_in_picture");

const menuNode = object({
  id: text,
  label_key: text,
  kind: choice("submenu", "choice", "toggle"),
  selected: boolean,
  label_args: args,
  children: { type: "self_array" }
}, ["label_args"]);

export const sectionSchemas = Object.freeze({
  controls: object({
    version: number,
    items: array(object({
      control_id: number,
      name: text,
      kind: choice("button", "toggle_button", "slider", "menu_button", "custom"),
      role: choice("button", "slider", "menu", "menuitem", "menuitemradio", "menuitemcheckbox"),
      slot: choice("progress", "leading", "trailing"),
      visible: boolean,
      enabled: boolean,
      focusable: boolean,
      pressed: nullable(boolean),
      expanded: nullable(boolean),
      label_key: text,
      icon_token: text,
      value_min: number,
      value_max: number,
      value_now: number,
      value_text: object({ key: text, args })
    }, ["value_min", "value_max", "value_now", "value_text"]))
  }),
  menu: object({
    version: number,
    open: boolean,
    path: array(number),
    highlighted: number,
    root: nullable(menuNode)
  }),
  seek_bar: object({
    version: number,
    playhead: object({ position_us: number, rate: number, anchor_us: number }),
    duration_us: number,
    duration_known: boolean,
    live: boolean,
    window_us: pair,
    buffered_us: array(pair),
    scrub: nullable(object({ fraction: number, position_us: number }))
  }),
  focus: object({
    version: number,
    target: nullable(text),
    restore: text,
    edges: array(object({
      id: text,
      up: nullable(text),
      down: nullable(text),
      left: nullable(text),
      right: nullable(text)
    }))
  }),
  announcements: object({
    version: number,
    queue: array(object({
      sequence: number,
      key: text,
      args,
      politeness: choice("polite", "assertive")
    }))
  }),
  modes: object({
    version: number,
    phase: choice("idle", "loading", "playing", "paused", "buffering", "ended", "error"),
    spinner: boolean,
    error: nullable(object({ code: number, retryable: boolean })),
    chrome_visible: boolean,
    ad: object({
      active: boolean,
      owner: choice("ui", "provider"),
      skip: choice("not_skippable", "waiting", "available"),
      phase: choice("loading", "playing", "paused", "buffering"),
      provider_owns_skip: boolean,
      show_countdown: boolean,
      show_pod_position: boolean,
      countdown_seconds: number,
      pod_index: number,
      pod_size: number
    }),
    presentation,
    pip: object({
      suspended: boolean,
      held: boolean,
      restore: presentation,
      captions_mirrored: boolean
    }),
    layout: choice("desktop", "mobile", "tv"),
    rtl: boolean
  })
});

function describe(value) {
  if (value === null) {
    return "null";
  }
  return Array.isArray(value) ? "array" : typeof value;
}

function validate(schema, value, path, errors) {
  switch (schema.type) {
    case "string":
    case "number":
    case "boolean":
      if (typeof value !== schema.type || (schema.type === "number" && !Number.isFinite(value))) {
        errors.push(`${path}: expected ${schema.type}, found ${describe(value)}`);
      }
      return;
    case "null":
      if (value !== null) {
        errors.push(`${path}: expected null, found ${describe(value)}`);
      }
      return;
    case "enum":
      if (!schema.values.includes(value)) {
        errors.push(`${path}: ${JSON.stringify(value)} is not one of ${schema.values.join(", ")}`);
      }
      return;
    case "array":
      if (!Array.isArray(value)) {
        errors.push(`${path}: expected array, found ${describe(value)}`);
        return;
      }
      value.forEach((entry, index) => validate(schema.items, entry, `${path}[${index}]`, errors));
      return;
    case "tuple":
      if (!Array.isArray(value) || value.length !== schema.items.length) {
        errors.push(`${path}: expected ${schema.items.length} elements`);
        return;
      }
      value.forEach((entry, index) => validate(schema.items[index], entry, `${path}[${index}]`, errors));
      return;
    case "record":
      if (describe(value) !== "object") {
        errors.push(`${path}: expected object, found ${describe(value)}`);
        return;
      }
      for (const [key, entry] of Object.entries(value)) {
        validate(schema.values, entry, `${path}.${key}`, errors);
      }
      return;
    case "object":
      if (describe(value) !== "object") {
        errors.push(`${path}: expected object, found ${describe(value)}`);
        return;
      }
      for (const key of Object.keys(value)) {
        if (!Object.hasOwn(schema.members, key)) {
          errors.push(`${path}.${key}: unknown member`);
        }
      }
      for (const [key, member] of Object.entries(schema.members)) {
        if (!Object.hasOwn(value, key)) {
          if (!schema.optional.includes(key)) {
            errors.push(`${path}.${key}: missing member`);
          }
          continue;
        }
        validate(member.type === "self_array" ? array(schema) : member, value[key], `${path}.${key}`, errors);
      }
      return;
    default:
      if (schema.oneOf !== undefined) {
        const attempts = schema.oneOf.map((candidate) => {
          const attempt = [];
          validate(candidate, value, path, attempt);
          return attempt;
        });
        if (!attempts.some((attempt) => attempt.length === 0)) {
          errors.push(...attempts.at(-1));
        }
        return;
      }
      throw new TypeError(`Unknown schema ${JSON.stringify(schema)}`);
  }
}

export function validateSection(name, value) {
  const schema = sectionSchemas[name];
  if (schema === undefined) {
    throw new RangeError(`Unknown section ${name}`);
  }
  const errors = [];
  validate(schema, value, name, errors);
  return errors;
}
