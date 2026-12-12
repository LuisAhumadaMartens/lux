import assert from "node:assert/strict";
import { pathToFileURL } from "node:url";
import { runInNewContext } from "node:vm";
import { setFlagsFromString } from "node:v8";

import { LuxPlayer } from "./lux.mjs";
import { LuxCaptions } from "./lux_captions.mjs";
import { LuxUi, LuxUiEffect, LuxUiPresentation, luxUiSectionNames } from "./lux_ui.mjs";
import { validateSection } from "./lux_ui_schema.mjs";

const { default: createModule } = await import(pathToFileURL(process.argv[2]));
const module = await createModule();
assert.doesNotThrow(() => module._lux_web_codec_event(1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0));
assert.doesNotThrow(() => module._lux_web_canvas_event(1, 0, 0, 0));
const baseline = LuxPlayer.instances.size;
const wrappedExports = !/^\d+$/.test(module._lux_ui_dispatch.name);
if (wrappedExports) {
  setFlagsFromString("--no-turbo-inlining");
  setFlagsFromString("--no-maglev-inlining");
}
const boxedDoubleBytesPerCall = 16;

{
  const player = LuxPlayer.create(module);
  const first = player.play();
  const second = player.play();
  const rejected = assert.rejects(first, { name: "AbortError" });
  const rejectedSecond = assert.rejects(second, { name: "AbortError" });
  player.pause();
  await Promise.all([rejected, rejectedSecond]);
  const third = player.play();
  const rejectedThird = assert.rejects(third, { name: "AbortError" });
  player.load();
  await rejectedThird;
  player.dispose();
}

{
  const first = LuxPlayer.create(module);
  const second = LuxPlayer.create(module);
  assert.equal(first.getSetting("network.cmcd.enabled"), false);
  assert.equal(first.getSetting("network.cmcd.mode"), "query");
  first.setSetting("network.cmcd.mode", "header");
  assert.equal(first.getSetting("network.cmcd.mode"), "header");
  assert.equal(second.getSetting("network.cmcd.mode"), "query");
  first.dispose();
  second.dispose();
}

{
  const player = LuxPlayer.create(module);
  const other = LuxPlayer.create(module);
  const added = player.addTextTrack(0, "English", "en");
  const [enumerated] = player.getTextTracks();
  const independent = other.addTextTrack(0, "French", "fr");
  player.dispose();
  assert.equal(module._lux_text_track_release(added.handle), 2);
  assert.equal(module._lux_text_track_release(enumerated.handle), 2);
  assert.doesNotThrow(() => added.dispose());
  assert.throws(() => enumerated.activeCues, /disposed text track access/);
  assert.doesNotThrow(() => enumerated.dispose());
  assert.doesNotThrow(() => added.dispose());
  assert.throws(() => added.label, /disposed text track access/);
  assert.equal(independent.label, "French");
  independent.dispose();
  other.dispose();
}

const initialMemory = module.HEAPU8.buffer.byteLength;
const allocation = module._malloc(initialMemory);
assert.notEqual(allocation, 0);
assert.ok(module.HEAPU8.buffer.byteLength > initialMemory);
module._free(allocation);

const allocatorSlackBytes = 1024;
const mallinfoFields = 10;
const usedBytesField = 7;

function heapInUse() {
  const info = module._malloc(mallinfoFields * 4);
  try {
    module._mallinfo(info);
    return module.HEAPU32[(info >>> 2) + usedBytesField];
  } finally {
    module._free(info);
  }
}

setFlagsFromString("--expose-gc");
const collectGarbage = runInNewContext("gc");

function allocatedBytes(work) {
  collectGarbage();
  const before = process.memoryUsage().heapUsed;
  work();
  return process.memoryUsage().heapUsed - before;
}

function exercisePlayer() {
  const player = LuxPlayer.create(module);
  const handle = player.handle;
  assert.equal(player.currentTime, 0);
  assert.equal(player.paused, true);
  assert.equal(player.src, "");
  assert.ok(Number.isNaN(player.getStartDate().getTime()));
  assert.ok(Number.isNaN(player.dateAt(0).getTime()));
  assert.equal(player.getStatistics().startupFailures, 0n);
  const track = player.addTextTrack(0, "English", "en");
  assert.equal(track.label, "English");
  assert.equal(track.language, "en");
  assert.deepEqual(track.activeCues, []);
  track.mode = 1;
  assert.deepEqual(track.getActiveCues(), []);
  assert.equal(player.getTextTracks().map((entry) => entry.dispose()).length, 1);
  track.dispose();
  player.dispose();
  assert.equal(module._lux_player_destroy(handle), 2);
}

for (let index = 0; index < 50; index += 1) {
  exercisePlayer();
}

const warmedHeapBytes = module.HEAPU8.buffer.byteLength;
const warmedInUse = heapInUse();

{
  const retained = LuxPlayer.create(module);
  assert.ok(heapInUse() - warmedInUse > allocatorSlackBytes);
  retained.dispose();
  assert.ok(heapInUse() - warmedInUse <= allocatorSlackBytes);
}

for (let index = 0; index < 500; index += 1) {
  exercisePlayer();
}

assert.ok(heapInUse() - warmedInUse <= allocatorSlackBytes);
assert.equal(module.HEAPU8.buffer.byteLength, warmedHeapBytes);
{
  const player = LuxPlayer.create(module);
  const captions = LuxCaptions.create(player);
  assert.equal(LuxCaptions.create(player), captions);
  assert.throws(() => captions.read(), { status: 1 });
  const empty = captions.take();
  assert.deepEqual({ ...empty }, { changed: true, version: 1, showing: 0, cueCount: 0 });
  assert.deepEqual(captions.read().cues, []);
  assert.equal(captions.read().preferences.font_size_scale, null);
  assert.equal(captions.take().changed, false);
  player.setSetting("text.font_size_percent", 150);
  assert.equal(captions.take().changed, true);
  assert.equal(captions.read().preferences.font_size_scale, 1.5);
  const track = player.addTextTrack(1, "Captions", "en");
  track.mode = 2;
  const showing = captions.take();
  assert.equal(showing.showing, 1);
  assert.equal(showing.cueCount, 0);
  assert.ok(showing.version > empty.version);
  track.dispose();
  player.dispose();
  assert.equal(captions.released, true);
  assert.throws(() => captions.take(), { status: 2 });
}

{
  const player = LuxPlayer.create(module);
  const heapBefore = heapInUse();
  const bufferBefore = module.HEAPU8.buffer.byteLength;
  for (let index = 0; index < 500; index += 1) {
    const captions = LuxCaptions.create(player);
    captions.take();
    captions.read();
    captions.release();
  }
  assert.ok(heapInUse() - heapBefore <= allocatorSlackBytes);
  assert.equal(module.HEAPU8.buffer.byteLength, bufferBefore);
  player.dispose();
}

assert.equal(LuxPlayer.instances.size, baseline);

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { layout: "desktop", requestFrame: null });
  const frame = ui.takeFrame();
  assert.equal(frame.changed, 0b111111);
  assert.equal(frame.versions.length, luxUiSectionNames.length);
  for (const name of luxUiSectionNames) {
    assert.deepEqual(validateSection(name, ui.section(name)), [], name);
  }
  assert.equal(ui.section("modes").phase, "idle");
  assert.equal(ui.section("modes").layout, "desktop");
  const effects = [];
  ui.addEventListener("effect", (event) => effects.push(event.detail));
  ui.dispatch("TOGGLE_FULLSCREEN");
  assert.equal(effects.length, 1);
  assert.equal(effects[0].kind, LuxUiEffect.REQUEST_PRESENTATION);
  assert.equal(effects[0].presentation, LuxUiPresentation.FULLSCREEN);
  assert.equal(ui.section("modes").presentation, "inline");
  ui.notifyPresentation("FULLSCREEN");
  assert.equal(ui.takeFrame().changed & (1 << 5), 1 << 5);
  assert.equal(ui.section("modes").presentation, "fullscreen");
  assert.equal(ui.dispatchKey({ key: "f" }), true);
  assert.equal(ui.dispatchKey({ key: "F13" }), false);
  assert.throws(() => LuxUi.create(player), { status: 1 });
  ui.dispose();
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  ui.takeFrame();
  ui.dispatch("SCRUB_BEGIN", { value: 0.1 });
  for (let index = 0; index < 200; index += 1) {
    ui.dispatch("SCRUB_MOVE", { value: (index % 100) / 100 });
  }
  const heapBefore = heapInUse();
  const bufferBefore = module.HEAPU8.buffer.byteLength;
  const scrubs = 1000;
  const viaBinding = () => {
    for (let index = 0; index < scrubs; index += 1) {
      ui.dispatch("SCRUB_MOVE", scrub);
    }
  };
  const guarded = ui.module;
  const viaModule = () => {
    for (let index = 0; index < scrubs; index += 1) {
      guarded._lux_ui_dispatch(ui.handle, ui.intentPointer);
      guarded._lux_ui_poll_effect(ui.handle, ui.effectPointer, ui.textPointer, ui.sizePointer, ui.flagPointer);
    }
  };
  const scrub = { value: 0.5 };
  for (let warm = 0; warm < 3; warm += 1) {
    viaBinding();
    viaModule();
  }
  const direct = allocatedBytes(viaModule);
  const bound = allocatedBytes(viaBinding);
  assert.ok(direct > 0, "the engine boundary allocates for 64-bit handles");
  const budget = 8 * 1024 + (wrappedExports ? boxedDoubleBytesPerCall * scrubs : 0);
  assert.ok(bound - direct < budget, `${bound} bytes with the binding against ${direct} bytes for the same module calls`);
  assert.ok(heapInUse() - heapBefore <= allocatorSlackBytes);
  assert.equal(module.HEAPU8.buffer.byteLength, bufferBefore);
  ui.dispatch("SCRUB_END");
  ui.dispose();
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const slotOf = (ui) => Number(ui.handle & 0xffffffffn);
  const first = LuxUi.create(player, { requestFrame: null });
  const slot = slotOf(first);
  first.dispose();
  const heapBefore = heapInUse();
  const bufferBefore = module.HEAPU8.buffer.byteLength;
  for (let index = 0; index < 500; index += 1) {
    const ui = LuxUi.create(player, { layout: index % 2 === 0 ? "mobile" : "tv", requestFrame: null });
    assert.equal(slotOf(ui), slot);
    ui.takeFrame();
    ui.section("menu");
    ui.dispose();
  }
  assert.ok(heapInUse() - heapBefore <= allocatorSlackBytes);
  assert.equal(module.HEAPU8.buffer.byteLength, bufferBefore);
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { layout: "tv", requestFrame: null });
  ui.takeFrame();
  const controlNames = () => ui.section("controls").items.map((control) => control.name);
  assert.ok(controlNames().includes("mute"));
  player.setSetting("ui.controls.hidden", ["mute"]);
  const changed = ui.takeFrame();
  assert.equal(changed.changed & (1 << luxUiSectionNames.indexOf("controls")), 1 << luxUiSectionNames.indexOf("controls"));
  assert.ok(!controlNames().includes("mute"));
  assert.ok(controlNames().includes("volume"));
  assert.equal(ui.section("modes").layout, "tv");
  player.setSetting("ui.controls.hidden", []);
  ui.takeFrame();
  assert.ok(controlNames().includes("mute"));
  ui.dispose();
  player.setSetting("ui.controls.hidden", ["mute"]);
  assert.doesNotThrow(() => LuxUi.create(player, { requestFrame: null }).dispose());
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  ui.takeFrame();
  player.dispose();
  assert.throws(() => ui.dispatch("PLAY"), { status: 2 });
  assert.doesNotThrow(() => ui.dispose());
  assert.equal(module._lux_ui_destroy(ui.handle), 2);
}

assert.equal(LuxPlayer.instances.size, baseline);
