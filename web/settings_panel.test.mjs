import assert from "node:assert/strict";
import test from "node:test";

import { settingKinds } from "./generated/settings.mjs";
import { settingsPanelDescriptors } from "./generated/settings_panel.mjs";
import { SettingsModel, settingsPermalinkPrefix, settingsStorageKey, validateSetting } from "./settings_panel.mjs";

const descriptor = (overrides) => ({
  key: "test.value_ms",
  group: "test",
  kind: "duration",
  control: "number",
  default: 10,
  minimum: 1,
  maximum: 100,
  rangeMessage: "test.value_ms must be between 1 and 100 ms.",
  unit: "ms",
  format: "",
  values: [],
  description: "A fixture setting.",
  apply: "live",
  audience: "integrator",
  stability: "experimental",
  since: "0.1.0",
  deprecated: false,
  replacement: "",
  ...overrides,
});

const memoryStorage = (initial = {}) => {
  const entries = new Map(Object.entries(initial));
  return {
    entries,
    getItem: (key) => (entries.has(key) ? entries.get(key) : null),
    setItem: (key, value) => entries.set(key, value),
    removeItem: (key) => entries.delete(key),
  };
};

const recordingTarget = () => {
  const calls = [];
  return { calls, setSetting: async (key, value) => { calls.push([key, value]); } };
};

test("the generated descriptors cover exactly the web settings", () => {
  assert.deepEqual(settingsPanelDescriptors.map((entry) => entry.key), Object.keys(settingKinds));
  for (const entry of settingsPanelDescriptors) {
    assert.equal(entry.kind, settingKinds[entry.key]);
    assert.equal(entry.group, entry.key.split(".")[0]);
  }
});

test("every generated default is accepted by its own validation", () => {
  for (const entry of settingsPanelDescriptors) {
    const result = validateSetting(entry, entry.default);
    assert.equal(result.ok, true, `${entry.key}: ${result.message}`);
    assert.deepEqual(result.value, entry.default);
  }
});

test("controls follow the setting type and range", () => {
  const byKey = new Map(settingsPanelDescriptors.map((entry) => [entry.key, entry]));
  assert.equal(byKey.get("abr.enabled").control, "switch");
  assert.equal(byKey.get("engine.output_path").control, "select");
  assert.equal(byKey.get("text.background_opacity_percent").control, "slider");
  assert.equal(byKey.get("abr.max_height").control, "number");
  assert.equal(byKey.get("text.text_colour").control, "colour");
  assert.equal(byKey.get("tracks.audio.preferred_languages").control, "list");
  assert.equal(byKey.get("ads.ima.locale").control, "text");
});

test("a number outside the schema range is rejected with the schema message", () => {
  const fixture = descriptor({});
  assert.deepEqual(validateSetting(fixture, 0), { ok: false, message: fixture.rangeMessage });
  assert.deepEqual(validateSetting(fixture, "101"), { ok: false, message: fixture.rangeMessage });
  assert.deepEqual(validateSetting(fixture, "50"), { ok: true, value: 50 });
  assert.equal(validateSetting(fixture, "1.5").ok, false);
  assert.equal(validateSetting(fixture, "").ok, false);
  assert.equal(validateSetting(fixture, "1e2").ok, false);
});

test("every bounded generated number rejects values just outside its range", () => {
  for (const entry of settingsPanelDescriptors) {
    if (entry.minimum !== null && entry.minimum > -Number.MAX_SAFE_INTEGER) {
      const result = validateSetting(entry, entry.minimum - (entry.kind === "double" ? 0.5 : 1));
      assert.deepEqual(result, { ok: false, message: entry.rangeMessage }, entry.key);
    }
    if (entry.maximum !== null && entry.maximum < Number.MAX_SAFE_INTEGER) {
      const result = validateSetting(entry, entry.maximum + (entry.kind === "double" ? 0.5 : 1));
      assert.deepEqual(result, { ok: false, message: entry.rangeMessage }, entry.key);
    }
  }
});

test("enumerations, colours, lists and booleans validate their form", () => {
  const select = descriptor({ key: "test.mode", kind: "enum", control: "select", default: "a", minimum: null, maximum: null, values: [{ value: "a", description: "" }, { value: "b", description: "" }] });
  assert.equal(validateSetting(select, "b").ok, true);
  assert.equal(validateSetting(select, "c").message, "test.mode must be one of a, b.");
  const colour = descriptor({ key: "test.colour", kind: "string", control: "colour", default: "#000000", minimum: null, maximum: null });
  assert.deepEqual(validateSetting(colour, "#AABBCC"), { ok: true, value: "#aabbcc" });
  assert.equal(validateSetting(colour, "red").ok, false);
  const list = descriptor({ key: "test.list", kind: "string_list", control: "list", default: [], minimum: null, maximum: null });
  assert.deepEqual(validateSetting(list, " en , fr ").value, ["en", "fr"]);
  assert.deepEqual(validateSetting(list, "").value, []);
  assert.equal(validateSetting(list, "en,,fr").ok, false);
  assert.equal(validateSetting(list, "en,en").ok, false);
  const flag = descriptor({ key: "test.flag", kind: "boolean", control: "switch", default: false, minimum: null, maximum: null });
  assert.equal(validateSetting(flag, "true").value, true);
  assert.equal(validateSetting(flag, "yes").ok, false);
});

test("a live setting reaches the player without a reload", async () => {
  const target = recordingTarget();
  const model = new SettingsModel({ descriptors: [descriptor({})], target });
  const result = await model.set("test.value_ms", "42");
  assert.equal(result.ok, true);
  assert.deepEqual(target.calls, [["test.value_ms", 42]]);
  assert.equal(model.status("test.value_ms"), "applied");
  assert.equal(model.get("test.value_ms"), 42);
});

test("listeners are notified after delivery, not synchronously", async () => {
  const model = new SettingsModel({ descriptors: [descriptor({})], target: recordingTarget() });
  let notifications = 0;
  model.subscribe(() => { notifications += 1; });
  const pending = model.set("test.value_ms", 20);
  assert.equal(notifications, 0);
  await pending;
  await model.settled();
  assert.equal(notifications, 1);
});

test("an invalid value keeps the previous value, reports the message and sends nothing", async () => {
  const target = recordingTarget();
  const model = new SettingsModel({ descriptors: [descriptor({})], target });
  await model.set("test.value_ms", 20);
  const result = await model.set("test.value_ms", 500);
  assert.equal(result.ok, false);
  assert.equal(model.get("test.value_ms"), 20);
  assert.equal(model.error("test.value_ms"), "test.value_ms must be between 1 and 100 ms.");
  assert.equal(model.status("test.value_ms"), "invalid");
  assert.deepEqual(target.calls, [["test.value_ms", 20]]);
  await model.set("test.value_ms", 30);
  assert.equal(model.error("test.value_ms"), "");
});

test("settings that need a reload wait until they are applied to a player", async () => {
  const later = descriptor({ key: "test.later_ms", apply: "next_load" });
  const restart = descriptor({ key: "test.restart_ms", apply: "restart" });
  const target = recordingTarget();
  const model = new SettingsModel({ descriptors: [descriptor({}), later, restart], target });
  await model.set("test.later_ms", 5);
  await model.set("test.restart_ms", 6);
  assert.deepEqual(target.calls, []);
  assert.equal(model.status("test.later_ms"), "pending_next_load");
  assert.equal(model.status("test.restart_ms"), "pending_restart");
  const fresh = recordingTarget();
  await model.applyTo(fresh);
  assert.deepEqual(fresh.calls, [["test.later_ms", 5]]);
  assert.equal(model.status("test.later_ms"), "applied");
  const restarted = recordingTarget();
  await model.applyTo(restarted, { restart: true });
  assert.deepEqual(restarted.calls, [["test.later_ms", 5], ["test.restart_ms", 6]]);
});

test("a player that rejects a value surfaces its message", async () => {
  const target = { setSetting: async () => { throw new Error("native rejected the value"); } };
  const model = new SettingsModel({ descriptors: [descriptor({})], target });
  const result = await model.set("test.value_ms", 5);
  assert.deepEqual(result, { ok: false, message: "native rejected the value" });
  assert.equal(model.status("test.value_ms"), "rejected");
});

test("reset restores one default or all defaults and tells a live player", async () => {
  const other = descriptor({ key: "test.other_ms", default: 3 });
  const target = recordingTarget();
  const model = new SettingsModel({ descriptors: [descriptor({}), other], target });
  await model.set("test.value_ms", 50);
  await model.set("test.other_ms", 7);
  await model.reset("test.value_ms");
  assert.equal(model.get("test.value_ms"), 10);
  assert.equal(model.isDefault("test.value_ms"), true);
  assert.equal(model.isDefault("test.other_ms"), false);
  assert.deepEqual(target.calls.at(-1), ["test.value_ms", 10]);
  await model.resetAll();
  assert.deepEqual(model.values(), {});
  assert.deepEqual(target.calls.at(-1), ["test.other_ms", 3]);
  assert.equal(model.status("test.other_ms"), "applied");
});

test("values persist in storage and are read back", async () => {
  const storage = memoryStorage();
  const first = new SettingsModel({ descriptors: [descriptor({})], storage });
  await first.set("test.value_ms", 77);
  assert.deepEqual(JSON.parse(storage.entries.get(settingsStorageKey)), { version: 1, values: { "test.value_ms": 77 } });
  const second = new SettingsModel({ descriptors: [descriptor({})], storage });
  assert.equal(second.get("test.value_ms"), 77);
  await second.reset("test.value_ms");
  assert.equal(storage.entries.has(settingsStorageKey), false);
});

test("stored values that are unknown, malformed or out of range are ignored", () => {
  const storage = memoryStorage({
    [settingsStorageKey]: JSON.stringify({ version: 1, values: { "test.value_ms": 5000, "test.unknown": 1 } }),
  });
  const model = new SettingsModel({ descriptors: [descriptor({})], storage });
  assert.deepEqual(model.values(), {});
  const broken = new SettingsModel({ descriptors: [descriptor({})], storage: memoryStorage({ [settingsStorageKey]: "{" }) });
  assert.deepEqual(broken.values(), {});
});

test("a storage that refuses writes does not stop the panel", async () => {
  const storage = { getItem: () => null, setItem: () => { throw new Error("quota"); }, removeItem: () => {} };
  const model = new SettingsModel({ descriptors: [descriptor({})], storage });
  const result = await model.set("test.value_ms", 12);
  assert.equal(result.ok, true);
  assert.equal(model.persistenceError, true);
  assert.equal(model.get("test.value_ms"), 12);
});

test("a permalink round-trips non-default values and wins over storage", async () => {
  const list = descriptor({ key: "test.list", kind: "string_list", control: "list", default: [], minimum: null, maximum: null });
  const storage = memoryStorage({ [settingsStorageKey]: JSON.stringify({ version: 1, values: { "test.value_ms": 20 } }) });
  const model = new SettingsModel({ descriptors: [descriptor({}), list], storage });
  await model.set("test.list", "en,fr");
  const link = model.permalink("https://lux.cat/demo/?clip=1");
  assert.match(link, /^https:\/\/lux\.cat\/demo\/\?clip=1#/);
  const parameters = new URLSearchParams(new URL(link).hash.slice(1));
  assert.equal(parameters.get(`${settingsPermalinkPrefix}test.value_ms`), "20");
  assert.equal(parameters.get(`${settingsPermalinkPrefix}test.list`), "en,fr");
  const opened = new SettingsModel({ descriptors: [descriptor({}), list], storage: memoryStorage(), hash: new URL(link).hash });
  assert.deepEqual(opened.values(), { "test.list": ["en", "fr"], "test.value_ms": 20 });
  const precedence = new SettingsModel({ descriptors: [descriptor({})], storage, hash: `#${settingsPermalinkPrefix}test.value_ms=30` });
  assert.equal(precedence.get("test.value_ms"), 30);
  const unknown = new SettingsModel({ descriptors: [descriptor({})], hash: `#${settingsPermalinkPrefix}test.value_ms=999&${settingsPermalinkPrefix}nothing=1` });
  assert.deepEqual(unknown.values(), {});
});

test("an unknown key is a programming error", async () => {
  const model = new SettingsModel({ descriptors: [descriptor({})] });
  await assert.rejects(model.set("test.missing", 1), RangeError);
  assert.throws(() => model.get("test.missing"), RangeError);
});

test("descriptors given to the model are frozen copies", () => {
  const source = descriptor({});
  const model = new SettingsModel({ descriptors: [source] });
  assert.equal(Object.isFrozen(model.descriptor("test.value_ms")), true);
  assert.notEqual(model.descriptor("test.value_ms"), source);
});
