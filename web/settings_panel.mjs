import { settingsPanelDescriptors } from "./generated/settings_panel.mjs";

export const settingsStorageKey = "lux.settings";
export const settingsPermalinkPrefix = "set.";

const COLOUR = /^#[0-9a-fA-F]{6}$/;
const INTEGER = /^[+-]?\d+$/;
const NUMBER = /^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$/;
const NUMERIC_KINDS = new Set(["integer", "duration", "byte_size", "double"]);

export const applyLabels = Object.freeze({
  live: "Applies immediately",
  next_load: "Applies on the next load",
  restart: "Applies after a restart",
});

function invalid(message) {
  return { ok: false, message };
}

function valid(value) {
  return { ok: true, value };
}

function sameValue(left, right) {
  if (Array.isArray(left) || Array.isArray(right)) {
    return Array.isArray(left) && Array.isArray(right) && left.length === right.length && left.every((entry, index) => entry === right[index]);
  }
  return left === right;
}

function validateNumber(descriptor, input) {
  const whole = descriptor.kind !== "double";
  let number;
  if (typeof input === "number") {
    number = input;
  } else if (typeof input === "string" && (whole ? INTEGER : NUMBER).test(input.trim())) {
    number = Number(input.trim());
  } else {
    return invalid(whole ? `${descriptor.key} requires a whole number.` : `${descriptor.key} requires a number.`);
  }
  if (!Number.isFinite(number) || (whole && !Number.isSafeInteger(number))) {
    return invalid(whole ? `${descriptor.key} requires a whole number.` : `${descriptor.key} requires a number.`);
  }
  if ((descriptor.minimum !== null && number < descriptor.minimum) || (descriptor.maximum !== null && number > descriptor.maximum)) {
    return invalid(descriptor.rangeMessage);
  }
  return valid(number);
}

function validateList(descriptor, input) {
  let entries;
  if (Array.isArray(input)) {
    entries = input;
  } else if (typeof input === "string") {
    entries = input.trim() === "" ? [] : input.split(",").map((entry) => entry.trim());
  } else {
    return invalid(`${descriptor.key} requires a comma-separated list.`);
  }
  if (entries.some((entry) => typeof entry !== "string" || entry === "" || entry.includes(","))) {
    return invalid(`${descriptor.key} requires non-empty entries without commas.`);
  }
  if (new Set(entries).size !== entries.length) {
    return invalid(`${descriptor.key} must not repeat an entry.`);
  }
  return valid(Object.freeze([...entries]));
}

export function validateSetting(descriptor, input) {
  switch (descriptor.kind) {
    case "boolean":
      if (typeof input === "boolean") {
        return valid(input);
      }
      if (input === "true" || input === "false") {
        return valid(input === "true");
      }
      return invalid(`${descriptor.key} must be on or off.`);
    case "enum": {
      const allowed = descriptor.values.map((entry) => entry.value);
      return allowed.includes(input) ? valid(input) : invalid(`${descriptor.key} must be one of ${allowed.join(", ")}.`);
    }
    case "string_list":
      return validateList(descriptor, input);
    case "string":
      if (typeof input !== "string") {
        return invalid(`${descriptor.key} requires text.`);
      }
      if (descriptor.control === "colour") {
        if (!COLOUR.test(input)) {
          return invalid(`${descriptor.key} must be a colour in #RRGGBB form.`);
        }
        return valid(input.toLowerCase() === descriptor.default.toLowerCase() ? descriptor.default : input.toLowerCase());
      }
      return valid(input);
    default:
      if (NUMERIC_KINDS.has(descriptor.kind)) {
        return validateNumber(descriptor, input);
      }
      return invalid(`${descriptor.key} has an unsupported kind.`);
  }
}

export function settingText(value) {
  if (Array.isArray(value)) {
    return value.join(",");
  }
  return String(value);
}

function freezeDescriptor(descriptor) {
  return Object.freeze({
    ...descriptor,
    values: Object.freeze(descriptor.values.map((entry) => Object.freeze({ ...entry }))),
    default: Array.isArray(descriptor.default) ? Object.freeze([...descriptor.default]) : descriptor.default,
  });
}

function readStored(storage) {
  if (!storage) {
    return {};
  }
  try {
    const parsed = JSON.parse(storage.getItem(settingsStorageKey) ?? "null");
    return parsed && typeof parsed === "object" && parsed.values && typeof parsed.values === "object" ? parsed.values : {};
  } catch {
    return {};
  }
}

function readPermalink(hash) {
  const result = {};
  if (typeof hash !== "string") {
    return result;
  }
  for (const [name, value] of new URLSearchParams(hash.replace(/^#/, ""))) {
    if (name.startsWith(settingsPermalinkPrefix)) {
      result[name.slice(settingsPermalinkPrefix.length)] = value;
    }
  }
  return result;
}

export class SettingsModel {
  #descriptors;
  #byKey;
  #values = new Map();
  #errors = new Map();
  #status = new Map();
  #listeners = new Set();
  #storage;
  #target;
  #notification = null;
  #persistenceError = false;

  constructor({ descriptors = settingsPanelDescriptors, storage = null, hash = "", target = null } = {}) {
    this.#descriptors = Object.freeze(descriptors.map(freezeDescriptor));
    this.#byKey = new Map(this.#descriptors.map((descriptor) => [descriptor.key, descriptor]));
    this.#storage = storage;
    this.#target = target;
    for (const source of [readStored(storage), readPermalink(hash)]) {
      for (const [key, input] of Object.entries(source)) {
        const descriptor = this.#byKey.get(key);
        const result = descriptor ? validateSetting(descriptor, input) : null;
        if (result?.ok) {
          this.#store(descriptor, result.value);
        }
      }
    }
  }

  get descriptors() {
    return this.#descriptors;
  }

  get persistenceError() {
    return this.#persistenceError;
  }

  get groups() {
    return [...new Set(this.#descriptors.map((descriptor) => descriptor.group))].sort();
  }

  descriptor(key) {
    return this.#byKey.get(key);
  }

  get(key) {
    const descriptor = this.#require(key);
    return this.#values.has(key) ? this.#values.get(key) : descriptor.default;
  }

  isDefault(key) {
    return !this.#values.has(key);
  }

  error(key) {
    return this.#errors.get(key) ?? "";
  }

  status(key) {
    this.#require(key);
    return this.#status.get(key) ?? "default";
  }

  values() {
    return Object.fromEntries([...this.#values].sort(([left], [right]) => (left < right ? -1 : 1)));
  }

  subscribe(listener) {
    this.#listeners.add(listener);
    return () => this.#listeners.delete(listener);
  }

  settled() {
    return this.#notification ?? Promise.resolve();
  }

  attach(target) {
    this.#target = target;
  }

  async set(key, input) {
    const descriptor = this.#require(key);
    const result = validateSetting(descriptor, input);
    if (!result.ok) {
      this.#errors.set(key, result.message);
      this.#status.set(key, "invalid");
      this.#notify();
      return result;
    }
    this.#errors.delete(key);
    if (sameValue(result.value, descriptor.default)) {
      this.#values.delete(key);
    } else {
      this.#values.set(key, result.value);
    }
    this.#persist();
    return this.#deliver(descriptor, result.value);
  }

  async reset(key) {
    const descriptor = this.#require(key);
    this.#values.delete(key);
    this.#errors.delete(key);
    this.#persist();
    return this.#deliver(descriptor, descriptor.default);
  }

  async resetAll() {
    const keys = [...new Set([...this.#values.keys(), ...this.#errors.keys()])].sort();
    this.#values.clear();
    this.#errors.clear();
    this.#persist();
    for (const key of keys) {
      await this.#deliver(this.#byKey.get(key), this.#byKey.get(key).default);
    }
    return { ok: true };
  }

  async applyTo(target, { restart = false } = {}) {
    this.#target = target;
    for (const [key, value] of this.#values) {
      const descriptor = this.#byKey.get(key);
      if (descriptor.apply !== "restart" || restart) {
        await this.#send(descriptor, value);
      }
    }
    this.#notify();
  }

  permalink(href) {
    const url = new URL(href);
    const parameters = new URLSearchParams();
    for (const [key, value] of [...this.#values].sort(([left], [right]) => (left < right ? -1 : 1))) {
      parameters.append(settingsPermalinkPrefix + key, settingText(value));
    }
    url.hash = parameters.toString();
    return url.href;
  }

  #require(key) {
    const descriptor = this.#byKey.get(key);
    if (!descriptor) {
      throw new RangeError(`Unknown setting ${key}`);
    }
    return descriptor;
  }

  #store(descriptor, value) {
    if (sameValue(value, descriptor.default)) {
      this.#values.delete(descriptor.key);
    } else {
      this.#values.set(descriptor.key, value);
    }
  }

  #persist() {
    if (!this.#storage) {
      return;
    }
    this.#persistenceError = false;
    try {
      if (this.#values.size === 0) {
        this.#storage.removeItem(settingsStorageKey);
      } else {
        this.#storage.setItem(settingsStorageKey, JSON.stringify({ version: 1, values: this.values() }));
      }
    } catch {
      this.#persistenceError = true;
    }
  }

  async #send(descriptor, value) {
    if (!this.#target) {
      this.#status.set(descriptor.key, descriptor.apply === "live" ? "stored" : `pending_${descriptor.apply}`);
      return { ok: true, value };
    }
    try {
      await this.#target.setSetting(descriptor.key, value);
      this.#status.set(descriptor.key, "applied");
      return { ok: true, value };
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      this.#errors.set(descriptor.key, message);
      this.#status.set(descriptor.key, "rejected");
      return { ok: false, message };
    }
  }

  async #deliver(descriptor, value) {
    let result;
    if (descriptor.apply === "live") {
      result = await this.#send(descriptor, value);
    } else {
      this.#status.set(descriptor.key, `pending_${descriptor.apply}`);
      result = { ok: true, value };
    }
    this.#notify();
    return result;
  }

  #notify() {
    if (this.#notification) {
      return;
    }
    this.#notification = Promise.resolve().then(() => {
      this.#notification = null;
      for (const listener of [...this.#listeners]) {
        listener(this);
      }
    });
  }
}

let nextIdentifier = 0;

function element(document, tag, attributes = {}, children = []) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(attributes)) {
    if (name === "text") {
      node.textContent = value;
    } else if (value !== false && value !== null && value !== undefined) {
      node.setAttribute(name, value === true ? "" : String(value));
    }
  }
  node.append(...children);
  return node;
}

function numberAttributes(descriptor) {
  const attributes = { step: descriptor.kind === "double" ? "any" : "1" };
  if (descriptor.minimum !== null) {
    attributes.min = descriptor.minimum;
  }
  if (descriptor.maximum !== null) {
    attributes.max = descriptor.maximum;
  }
  return attributes;
}

function buildControl(document, model, descriptor, identifier) {
  const key = descriptor.key;
  const submit = (input) => model.set(key, input);
  const common = { id: identifier, name: key, "data-control": descriptor.control };
  const assign = (input, text, active) => {
    if (input !== active && input.value !== text) {
      input.value = text;
    }
  };
  switch (descriptor.control) {
    case "switch": {
      const input = element(document, "input", { ...common, type: "checkbox", role: "switch" });
      input.addEventListener("change", () => submit(input.checked));
      return { nodes: [input], sync: (value) => { input.checked = value; }, inputs: [input] };
    }
    case "select": {
      const input = element(document, "select", common, descriptor.values.map((entry) => element(document, "option", { value: entry.value, title: entry.description, text: entry.value })));
      input.addEventListener("change", () => submit(input.value));
      return { nodes: [input], sync: (value, active) => assign(input, value, active), inputs: [input] };
    }
    case "slider": {
      const slider = element(document, "input", { ...common, type: "range", ...numberAttributes(descriptor) });
      const entry = element(document, "input", { name: key, type: "number", ...numberAttributes(descriptor), "data-control": "slider-input", "aria-labelledby": `${identifier}-label` });
      slider.addEventListener("input", () => submit(slider.value));
      entry.addEventListener("input", () => submit(entry.value));
      return {
        nodes: [slider, entry],
        sync: (value, active) => { assign(slider, String(value), active); assign(entry, String(value), active); },
        inputs: [slider, entry],
      };
    }
    case "number": {
      const input = element(document, "input", { ...common, type: "number", ...numberAttributes(descriptor) });
      input.addEventListener("input", () => submit(input.value));
      return { nodes: [input], sync: (value, active) => assign(input, String(value), active), inputs: [input] };
    }
    case "colour": {
      const input = element(document, "input", { ...common, type: "color" });
      input.addEventListener("input", () => submit(input.value));
      return { nodes: [input], sync: (value, active) => assign(input, value.toLowerCase(), active), inputs: [input] };
    }
    case "list": {
      const input = element(document, "input", { ...common, type: "text", autocomplete: "off", spellcheck: "false" });
      input.addEventListener("input", () => submit(input.value));
      return { nodes: [input], sync: (value, active) => assign(input, settingText(value), active), inputs: [input] };
    }
    default: {
      const input = element(document, "input", { ...common, type: "text", autocomplete: "off", spellcheck: "false" });
      input.addEventListener("input", () => submit(input.value));
      return { nodes: [input], sync: (value, active) => assign(input, value, active), inputs: [input] };
    }
  }
}

export function renderSettingsPanel(model, container) {
  const document = container.ownerDocument;
  const rows = new Map();
  const panel = element(document, "section", { class: "lux-settings", "aria-label": "Settings" });
  const resetAll = element(document, "button", { type: "button", class: "lux-settings__reset-all", text: "Reset all to defaults" });
  resetAll.addEventListener("click", () => model.resetAll());
  panel.append(element(document, "div", { class: "lux-settings__toolbar" }, [resetAll]));
  for (const group of model.groups) {
    const fieldset = element(document, "fieldset", { class: "lux-settings__group", "data-group": group }, [element(document, "legend", { text: group })]);
    for (const descriptor of model.descriptors.filter((entry) => entry.group === group)) {
      nextIdentifier += 1;
      const identifier = `lux-setting-${nextIdentifier}`;
      const control = buildControl(document, model, descriptor, identifier);
      const label = element(document, "label", { id: `${identifier}-label`, for: identifier, text: descriptor.key });
      const badge = element(document, "span", { class: "lux-setting__apply", "data-apply": descriptor.apply, text: applyLabels[descriptor.apply] });
      const unit = descriptor.unit ? element(document, "span", { class: "lux-setting__unit", text: descriptor.unit }) : null;
      const reset = element(document, "button", { type: "button", class: "lux-setting__reset", text: "Reset", "aria-label": `Reset ${descriptor.key}` });
      reset.addEventListener("click", () => model.reset(descriptor.key));
      const message = element(document, "p", { class: "lux-setting__message", id: `${identifier}-message`, role: "alert", hidden: true });
      const status = element(document, "span", { class: "lux-setting__status", role: "status" });
      const notes = [element(document, "p", { class: "lux-setting__description", id: `${identifier}-description`, text: descriptor.description })];
      if (descriptor.deprecated) {
        notes.push(element(document, "p", { class: "lux-setting__deprecated", text: descriptor.replacement ? `Deprecated; use ${descriptor.replacement}.` : "Deprecated." }));
      }
      for (const input of control.inputs) {
        input.setAttribute("aria-describedby", `${identifier}-description ${identifier}-message`);
      }
      const row = element(document, "div", {
        class: "lux-setting",
        "data-key": descriptor.key,
        "data-control": descriptor.control,
        "data-apply": descriptor.apply,
      }, [label, ...control.nodes, ...(unit ? [unit] : []), badge, status, reset, ...notes, message]);
      fieldset.append(row);
      rows.set(descriptor.key, { row, control, message, reset, status, badge });
    }
    panel.append(fieldset);
  }
  const refresh = () => {
    for (const [key, entry] of rows) {
      const error = model.error(key);
      entry.message.textContent = error;
      entry.message.hidden = error === "";
      const state = model.status(key);
      entry.row.setAttribute("data-state", state);
      entry.status.textContent = state === "applied" ? "Applied" : state.startsWith("pending_") || state === "stored" ? "Saved" : "";
      for (const input of entry.control.inputs) {
        input.setAttribute("aria-invalid", error === "" ? "false" : "true");
      }
      if (error === "") {
        entry.control.sync(model.get(key), document.activeElement);
      }
      entry.reset.disabled = model.isDefault(key) && error === "";
    }
  };
  model.subscribe(refresh);
  refresh();
  container.replaceChildren(panel);
  return {
    element: panel,
    row: (key) => rows.get(key)?.row,
    dispose: () => {
      panel.remove();
    },
  };
}
