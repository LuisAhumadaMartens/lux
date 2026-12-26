import assert from "node:assert/strict";
import { pathToFileURL } from "node:url";
import { runInNewContext } from "node:vm";
import { getHeapSpaceStatistics, setFlagsFromString } from "node:v8";

import { LuxPlayer } from "./lux.mjs";
import { LuxCaptions } from "./lux_captions.mjs";
import { LuxUi, LuxUiEffect, LuxUiPresentation, LuxUiSizeSection, luxUiSectionNames } from "./lux_ui.mjs";
import { validateSection } from "./lux_ui_schema.mjs";
import { useTheme } from "./samples/theme_guide_sample.mjs";

const { default: createModule } = await import(pathToFileURL(process.argv[2]));
const module = await createModule();
const runtimeThemeLoader = process.argv[3] === "1";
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
  const other = LuxPlayer.create(module);
  const key = "ui.double_tap_seek.devices";
  try {
    assert.deepEqual(player.getSetting(key), ["touch"]);
    player.setAppSetting(key, ["phone", "desktop"]);
    assert.deepEqual(player.getSetting(key), ["phone", "desktop"]);
    assert.throws(() => player.setAppSetting(key, ["unknown"]));
    assert.deepEqual(player.getSetting(key), ["phone", "desktop"]);
    player.setAppSetting(key, []);
    assert.deepEqual(player.getSetting(key), []);
    assert.deepEqual(other.getSetting(key), ["touch"]);
  } finally {
    player.dispose();
    other.dispose();
  }
}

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
  const layered = LuxPlayer.create(module);
  const other = LuxPlayer.create(module);
  layered.setAppSetting("abr.max_height", 1080);
  assert.equal(layered.getSetting("abr.max_height"), 1080);
  layered.setSetting("abr.max_height", 480);
  layered.setAppSetting("abr.max_height", 720);
  assert.equal(layered.getSetting("abr.max_height"), 480);
  layered.resetUserSetting("abr.max_height");
  assert.equal(layered.getSetting("abr.max_height"), 720);
  layered.resetUserSetting("abr.max_height");
  assert.equal(layered.getSetting("abr.max_height"), 720);
  assert.notEqual(other.getSetting("abr.max_height"), 720);
  assert.throws(() => layered.setAppSetting("abr.max_height", -1), { status: 1 });
  assert.throws(() => layered.resetUserSetting("missing.key"), { status: 1 });
  layered.dispose();
  other.dispose();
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

{
  const player = LuxPlayer.create(module);
  const listEvents = [];
  for (const name of ["texttrackadd", "texttrackremove", "texttrackschange"]) {
    player.addEventListener(name, (event) => listEvents.push(event.detail.type));
  }
  const track = player.addTextTrack(1, "Captions", "en");
  track.mode = 2;
  assert.deepEqual(track.cues, []);
  const rich = {
    id: 9223372036854775813n,
    startTime: 0,
    endTime: 4.75,
    runs: [
      {
        text: "Hé\0llo 🎬", voice: "Ada", language: "fr", classes: ["loud", "", "a.b"], timestamp: 1.5,
        hasTimestamp: true, bold: true, italic: false, underline: true, fontFamily: "Lux Sans", fontSize: 1.25,
        foregroundArgb: 0x80ff0001, hasForegroundColor: true, backgroundArgb: 0x40102030,
      hasBackgroundColor: true, color: "#ff0001"
      },
      {
        text: " world", voice: "", language: "", classes: [], timestamp: 0, hasTimestamp: false, bold: false,
        italic: true, underline: false, fontFamily: "", fontSize: 0, foregroundArgb: 0xffffffff,
        hasForegroundColor: false, backgroundArgb: 0, hasBackgroundColor: false, color: ""
      }
    ],
    region: "bottom",
    line: -2.5,
    position: 12.5,
    size: 80.25,
    alignment: "end",
    positionAlignment: "line-left",
    lineAlignment: "center",
    snapToLines: false,
    lineAuto: false,
    fadeInSeconds: 0.2,
    fadeOutSeconds: 0.3,
    vertical: true,
    verticalGrowingRight: true,
    sizeIsRegionExtent: true,
    rightToLeft: true,
    rubyAnnotation: "ふりがな",
    assPlacement: 2,
    assScriptHeight: 288,
    constrainSizeToAnchor: true
  };
  assert.equal(track.addCue(rich), rich.id);
  assert.equal(track.addCue(rich), null);
  assert.equal(track.addCue({ id: 50n, startTime: 2, endTime: 1 }), null);
  assert.equal(track.addCue({ id: 50n, startTime: Number.NaN, endTime: 1 }), null);
  assert.equal(track.addCue({ startTime: 5, endTime: 6, runs: [{ text: "later" }] }), 1n);
  const stored = track.getCues();
  assert.equal(stored.length, 2);
  assert.deepEqual(stored[0], rich);
  assert.equal(stored[1].id, 1n);
  assert.equal(stored[1].alignment, "center");
  assert.equal(stored[1].position, 50);
  assert.equal(stored[1].snapToLines, true);
  assert.deepEqual(stored[1].runs.map((run) => [run.text, run.foregroundArgb]), [["later", 0xffffffff]]);
  assert.deepEqual(track.activeCues, [
    { id: rich.id, startTime: 0, endTime: 4.75, text: "Hé\0llo 🎬 world" }
  ]);
  const copy = player.addTextTrack(0, "Copy", "en");
  for (const cue of stored) {
    assert.equal(copy.addCue(cue), cue.id);
  }
  assert.deepEqual(copy.cues, stored);
  assert.equal(track.addBitmapCue({ startTime: 0, endTime: 1, rgba: new Uint8Array(16), width: 2, height: 2 }), 2n);
  assert.equal(track.addCue({ id: 2n, startTime: 0, endTime: 1 }), null);
  assert.equal(track.addBitmapCue({
    id: 1n, startTime: 0, endTime: 1, rgba: new Uint8ClampedArray(4), width: 1, height: 1
  }), null);
  track.removeCue(2n);
  assert.equal(track.addCue({ id: 2n, startTime: 0, endTime: 1 }), 2n);
  track.removeCue(rich.id);
  assert.deepEqual(track.cues.map((cue) => cue.id), [2n, 1n]);
  assert.deepEqual(track.activeCues.map((cue) => cue.id), [2n]);
  assert.throws(
    () => track.addBitmapCue({ startTime: 0, endTime: 1, rgba: new Uint8Array(15), width: 2, height: 2 }),
    (error) => error.status === 1);
  assert.deepEqual(player.audioTracks, []);
  assert.deepEqual(player.videoTracks, []);
  assert.equal(player.selectAudioTrack("missing"), false);
  assert.equal(player.selectVideoTrack("missing"), false);
  assert.equal(typeof player.clearVideoTrackSelection(), "boolean");
  player.drainEvents();
  assert.equal(listEvents.filter((type) => type === "texttrackadd").length, 2);
  assert.ok(listEvents.includes("texttrackschange"));
  assert.equal(player.faulted, false);
  track.dispose();
  copy.dispose();
  player.dispose();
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

function youngGenerationBytes() {
  return getHeapSpaceStatistics().find((space) => space.space_name === "new_space").space_used_size;
}

function allocatedBytes(work) {
  collectGarbage();
  const before = youngGenerationBytes();
  work();
  return youngGenerationBytes() - before;
}

const allocationRounds = 11;

function typicalAllocatedBytes(...works) {
  const samples = works.map(() => []);
  for (let round = 0; round < allocationRounds; round += 1) {
    for (const [index, work] of works.entries()) {
      samples[index].push(allocatedBytes(work));
    }
  }
  return samples.map((values) => values.sort((left, right) => left - right)[allocationRounds >> 1]);
}

function exercisePlayer() {
  const player = LuxPlayer.create(module);
  const handle = player.handle;
  assert.equal(player.currentTime, 0);
  assert.equal(player.paused, true);
  assert.equal(player.src, "");
  assert.ok(Number.isNaN(player.getStartDate().getTime()));
  assert.ok(Number.isNaN(player.dateAt(0).getTime()));
  assert.equal(player.isAtLiveEdge, false);
  assert.equal(player.seekToLive(), false);
  assert.ok(Number.isNaN(player.liveLatency));
  assert.ok(Number.isNaN(player.targetLatency));
  assert.equal(player.contentTime, 0);
  assert.deepEqual(player.adBreaks, []);
  assert.equal(player.currentAdBreak, null);
  assert.ok(Number.isNaN(player.currentAdBreakTime));
  assert.equal(player.setStitchedAdBreaks([
    { id: "pre", start: 0, duration: 5 }, { id: "mid", start: 20, duration: 10 }
  ]), true);
  assert.deepEqual(player.adBreaks[1], {
    id: "mid", start: 20, end: 30, contentStart: 15, contentResume: 15,
    restrictSkip: false, restrictJump: false, skipControlOffset: undefined, skipControlDuration: undefined
  });
  assert.equal(player.currentAdBreak.id, "pre");
  assert.equal(player.currentAdBreakTime, 0);
  assert.equal(player.setStitchedAdBreaks([
    { id: "a", start: 0, duration: 10 }, { id: "b", start: 5, duration: 10 }
  ]), false);
  assert.equal(player.adBreaks.length, 2);
  assert.equal(player.setStitchedAdBreaks([]), true);
  assert.equal(player.currentAdBreak, null);
  assert.equal(player.setServerGuidedAdBreaks([
    { id: "insert", contentStart: 0, duration: 5, resumeOffset: 0 }
  ]), true);
  assert.deepEqual(player.adBreaks[0], {
    id: "insert", start: 0, end: 5, contentStart: 0, contentResume: 0,
    restrictSkip: false, restrictJump: false, skipControlOffset: undefined, skipControlDuration: undefined
  });
  assert.equal(player.setServerGuidedAdBreaks([{ id: "bad", contentStart: -1, duration: 5 }]), false);
  assert.equal(player.setClientSideAdBreaks([
    { id: "post", contentStart: Number.POSITIVE_INFINITY }, { id: "pre", contentStart: 0 }
  ]), true);
  assert.deepEqual(player.adBreaks.map((entry) => entry.id), ["pre", "post"]);
  assert.equal(player.reportClientSideAdBreak("pre", 1.5), true);
  assert.equal(player.currentAdBreak.id, "pre");
  assert.equal(player.currentAdBreakTime, 1.5);
  assert.equal(player.reportClientSideAdBreak("missing", 0), false);
  player.endClientSideAdBreak();
  assert.equal(player.currentAdBreak, null);
  assert.equal(player.setClientSideAdBreaks([]), true);
  player.setTimedMetadataListener(() => {});
  player.setTimedMetadataListener(null);
  assert.equal(player.getStatistics().startupFailures, 0n);
  const track = player.addTextTrack(0, "English", "en");
  assert.equal(track.label, "English");
  assert.equal(track.language, "en");
  assert.deepEqual(track.activeCues, []);
  track.mode = 1;
  assert.deepEqual(track.getActiveCues(), []);
  assert.equal(track.addCue({ startTime: 1, endTime: 2, runs: [{ text: "cue", classes: ["a"] }] }), 1n);
  assert.equal(track.addBitmapCue({ startTime: 1, endTime: 2, rgba: new Uint8Array(4), width: 1, height: 1 }), 2n);
  assert.equal(track.getCues().length, 1);
  track.removeCue(1n);
  assert.equal(player.getAudioTracks().length, 0);
  assert.equal(player.getVideoTracks().length, 0);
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
  const readOnce = () => {
    const captions = LuxCaptions.create(player);
    captions.take();
    captions.read();
    captions.release();
  };
  readOnce();
  const heapBefore = heapInUse();
  const bufferBefore = module.HEAPU8.buffer.byteLength;
  for (let index = 0; index < 500; index += 1) {
    readOnce();
  }
  assert.ok(heapInUse() - heapBefore <= allocatorSlackBytes);
  assert.equal(module.HEAPU8.buffer.byteLength, bufferBefore);
  player.dispose();
}

assert.equal(LuxPlayer.instances.size, baseline);

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { layout: "desktop", drawsThemeLayout: true, requestFrame: null });
  ui.takeFrame();
  assert.equal(ui.section("layout").active, true);
  assert.equal(ui.section("layout").name, "two_row");
  ui.dispose();
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { layout: "desktop", requestFrame: null });
  const frame = ui.takeFrame();
  assert.equal(frame.changed, 0b1111111111111111);
  assert.equal(frame.versions.length, 16);
  for (const name of luxUiSectionNames) {
    assert.deepEqual(validateSection(name, ui.section(name)), [], name);
  }
  assert.equal(ui.section("layout").active, false);
  assert.equal(ui.section("progress").rest, "buffered");
  ui.reportContexts({ scheme: "light", contrast: "high", density: "phone", motion: "reduced", dynamicRange: "hdr" });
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
  player.setSetting("ui.size.mode", "dynamic");
  player.setSetting("ui.size.aspect_ratio", "4:3");
  const ui = LuxUi.create(player, { requestFrame: null });
  ui.takeFrame();
  const { version, ...size } = ui.section("size");
  assert.deepEqual(size, { active: true, mode: "dynamic", latched: false, aspect_ratio: { width: 4, height: 3 } });
  ui.notifyPresentation("FULLSCREEN");
  const bit = 1 << LuxUiSizeSection.SIZE;
  assert.equal(ui.takeFrame().changed & bit, bit);
  assert.equal(ui.section("size").active, false);
  assert.ok(ui.section("size").version > version);
  ui.dispose();
  player.dispose();
}

{
  const player = LuxPlayer.create(module);
  const ui = LuxUi.create(player, { requestFrame: null });
  const effects = [];
  ui.addEventListener("effect", (event) => effects.push(event.detail.kind));
  const modes = () => {
    ui.takeFrame();
    return ui.section("modes");
  };
  const provider = { providerRendersUi: true, providerOwnsSkip: true };
  ui.reportAdEvent({ type: "adbreakstart", ...provider });
  ui.reportAdEvent({ type: "adstart", ...provider, podPosition: 1, podSize: 2, skipOffset: 5 });
  ui.reportAdEvent({ type: "adprogress", ...provider, currentTime: 1.25 });
  assert.deepEqual(modes().ad, {
    active: true, owner: "provider", skip: "waiting", phase: "playing", provider_owns_skip: true, show_countdown: true,
    show_pod_position: true, countdown_seconds: 4, pod_index: 2, pod_size: 2
  });
  assert.deepEqual(validateSection("modes", ui.section("modes")), []);
  assert.equal(ui.dispatchKey({ key: "k" }), true);
  assert.equal(player.paused, true);
  ui.reportAdEvent({ type: "adpause", ...provider });
  assert.equal(ui.dispatchKey({ key: "k" }), true);
  assert.equal(player.paused, true);
  assert.deepEqual(effects, [LuxUiEffect.AD_PAUSE, LuxUiEffect.AD_RESUME]);
  ui.reportAdEvent({ type: "adbreakend" });
  assert.equal(modes().ad.active, false);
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
  for (let warm = 0; warm < 30; warm += 1) {
    viaBinding();
    viaModule();
  }
  const [direct, bound] = typicalAllocatedBytes(viaModule, viaBinding);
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
  const cycle = (index) => {
    const ui = LuxUi.create(player, { layout: index % 2 === 0 ? "mobile" : "tv", requestFrame: null });
    assert.equal(slotOf(ui), slot);
    ui.takeFrame();
    ui.section("menu");
    ui.dispose();
  };
  for (let index = 0; index < 100; index += 1) {
    cycle(index);
  }
  const heapBefore = heapInUse();
  const bufferBefore = module.HEAPU8.buffer.byteLength;
  for (let index = 0; index < 500; index += 1) {
    cycle(index);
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

{
  const player = LuxPlayer.create(module);
  assert.equal(player.getThemeReport(), null);
  const refused = player.registerTheme(new Uint8Array([1, 2, 3]), { digest: "00", allowDowngrade: true });
  assert.equal(refused.operation, "registration");
  assert.equal(refused.registered, false);
  assert.equal(refused.applied, false);
  assert.deepEqual(refused.diagnostics.map(({ severity, rule }) => [severity, rule]), [["error", runtimeThemeLoader ? "theme.registry.digest" : "theme.registry.unavailable"]]);
  assert.deepEqual(player.getThemeReport(), refused);
  assert.equal(useTheme(player, new Uint8Array([1, 2, 3])).registered, false);
  assert.throws(() => player.registerTheme(new Uint8Array(0)), { status: 1 });
  const ui = LuxUi.create(player, { layout: "desktop", drawsThemeLayout: true, requestFrame: null });
  ui.takeFrame();
  const { diagnostics: first, ...created } = player.getThemeReport();
  assert.deepEqual(created, { operation: "selection", applied: true, id: "cat.lux.theme.classic" });
  assert.ok(first.every(({ severity }) => severity === "warning"));
  player.setSetting("ui.theme.id", "cat.lux.theme.edge");
  const { diagnostics: second, ...switched } = player.getThemeReport();
  assert.deepEqual(switched, { operation: "selection", applied: true, id: "cat.lux.theme.edge" });
  assert.ok(second.every(({ severity }) => severity === "warning"));
  assert.notEqual(ui.takeFrame().changed, 0);
  player.setSetting("ui.theme.id", "cat.example.theme.nowhere");
  const missing = player.getThemeReport();
  assert.equal(missing.applied, false);
  assert.equal(missing.id, "cat.example.theme.nowhere");
  assert.ok(missing.diagnostics.some(({ severity }) => severity === "error"));
  player.setSetting("ui.theme.id", "cat.lux.theme.classic");
  assert.equal(player.getThemeReport().applied, true);
  ui.dispose();
  player.dispose();
}

assert.equal(LuxPlayer.instances.size, baseline);
