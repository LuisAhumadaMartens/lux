import assert from "node:assert/strict";
import { pathToFileURL } from "node:url";

import { LuxPlayer } from "./lux.mjs";

const { default: createModule } = await import(pathToFileURL(process.argv[2]));
const module = await createModule();
const baseline = LuxPlayer.instances.size;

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
  assert.equal(first.getSetting("network.cmcd.enabled"), "false");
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
assert.equal(LuxPlayer.instances.size, baseline);
