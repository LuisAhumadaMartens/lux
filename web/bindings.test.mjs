import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";

import {
  LuxPlayer,
  MediaPayloadTransfer,
  mapErrorCategory,
  mapMediaErrorCode,
  setRequestHook
} from "./lux.mjs";
import { settingKinds } from "./generated/settings.mjs";
import { createMediaOutputs } from "./media_output.mjs";

const errorCatalogue = JSON.parse(
  readFileSync(new URL("./generated/error_catalogue.json", import.meta.url), "utf8"));
const errorCategories = [
  "network", "manifest", "demux", "decode", "drm", "text", "ads", "player"
];

function createModule() {
  const memory = new ArrayBuffer(1024 * 1024);
  const module = {
    HEAPU8: new Uint8Array(memory),
    HEAPU32: new Uint32Array(memory),
    HEAPF64: new Float64Array(memory),
    HEAPU64: new BigUint64Array(memory),
    allocations: new Set(),
    callbacks: new Map(),
    nextAddress: 64,
    nextHandle: 1n,
    handles: new Set(),
    tracks: new Map(),
    nextTrack: 1n,
    pendingEvent: false,
    entries: [],
    playIds: [],
    eventType: 17,
    _malloc(size) {
      const pointer = (this.nextAddress + 7) & ~7;
      this.nextAddress = pointer + size;
      this.allocations.add(pointer);
      return pointer;
    },
    _free(pointer) { this.allocations.delete(pointer); },
    addFunction(callback) {
      const pointer = this.callbacks.size + 1;
      this.callbacks.set(pointer, callback);
      return pointer;
    },
    removeFunction(pointer) { this.callbacks.delete(pointer); },
    _lux_c_api_version() { return 1; },
    _lux_negotiate_version(pointer) {
      const index = pointer >>> 2;
      if (this.HEAPU32[index] < 12 || this.HEAPU32[index + 1] !== 1) return 3;
      this.HEAPU32[index + 2] = 1;
      return 0;
    },
    _lux_player_create(config, output) {
      const handle = this.nextHandle++;
      this.handles.add(handle);
      this.HEAPU64[output >>> 3] = handle;
      this.notify = this.callbacks.get(this.HEAPU32[(config >>> 2) + 1]);
      this.notifyToken = this.HEAPU32[(config >>> 2) + 2];
      return 0;
    },
    _lux_player_destroy(handle) {
      if (!this.handles.delete(handle)) return 2;
      return 0;
    },
    _lux_player_load() { return 0; },
    _lux_player_play() { return 0; },
    _lux_player_play_with_id(handle, id) { this.playIds.push(id); return 0; },
    _lux_player_pause() { return 0; },
    _lux_player_set_source() { return 0; },
    _lux_player_fast_seek() { return 0; },
    _lux_player_can_play_type(handle, type, typeSize, output) {
      this.HEAPU32[output >>> 2] = 2;
      return 0;
    },
    _lux_player_get_paused(handle, output) { this.HEAPU8[output] = 1; return 0; },
    _lux_player_get_ended(handle, output) { this.HEAPU8[output] = 0; return 0; },
    _lux_player_get_autoplay(handle, output) { this.HEAPU8[output] = 0; return 0; },
    _lux_player_set_autoplay() { return 0; },
    _lux_player_get_loop(handle, output) { this.HEAPU8[output] = 0; return 0; },
    _lux_player_set_loop() { return 0; },
    _lux_player_get_duration(handle, output) { this.HEAPF64[output >>> 3] = 9; return 0; },
    _lux_player_get_start_date(handle, milliseconds, available) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU64[milliseconds >>> 3] = BigInt.asUintN(64, this.startDate ?? 0n);
      this.HEAPU8[available] = this.startDate === undefined ? 0 : 1;
      return 0;
    },
    _lux_player_date_at(handle, seconds, milliseconds, available) {
      if (!this.handles.has(handle)) return 2;
      if (this.startDate === undefined || !(seconds >= 0)) {
        this.HEAPU64[milliseconds >>> 3] = 0n;
        this.HEAPU8[available] = 0;
        return 0;
      }
      this.HEAPU64[milliseconds >>> 3] = BigInt.asUintN(64, this.startDate + BigInt(Math.floor(seconds * 1000)));
      this.HEAPU8[available] = 1;
      return 0;
    },
    _lux_player_get_preload(handle, output) { this.HEAPU32[output >>> 2] = 2; return 0; },
    _lux_player_set_preload() { return 0; },
    _lux_player_get_default_playback_rate(handle, output) { this.HEAPF64[output >>> 3] = 1; return 0; },
    _lux_player_set_default_playback_rate() { return 0; },
    _lux_player_get_preserves_pitch(handle, output) { this.HEAPU8[output] = 1; return 0; },
    _lux_player_set_preserves_pitch() { return 0; },
    _lux_player_get_time_ranges(handle, kind, output) { this.HEAPU32[output >>> 2] = 1; return 0; },
    _lux_player_get_time_range(handle, kind, index, start, end) {
      this.HEAPF64[start >>> 3] = 0;
      this.HEAPF64[end >>> 3] = 9;
      return 0;
    },
    _lux_player_get_source(handle, output, sizePointer) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU32[sizePointer >>> 2] = 0;
      return 0;
    },
    _lux_player_get_current_time(handle, output) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPF64[output >>> 3] = 2.5;
      return 0;
    },
    _lux_player_set_current_time() { return 0; },
    _lux_player_get_seeking(handle, output) {
      this.HEAPU8[output] = 1;
      return 0;
    },
    _lux_player_get_volume(handle, output) {
      this.HEAPF64[output >>> 3] = 0.75;
      return 0;
    },
    _lux_player_set_volume() { return 0; },
    _lux_player_get_muted(handle, output) {
      this.HEAPU8[output] = 0;
      return 0;
    },
    _lux_player_set_muted() { return 0; },
    _lux_player_get_playback_rate(handle, output) {
      this.HEAPF64[output >>> 3] = 1;
      return 0;
    },
    _lux_player_set_playback_rate() { return 0; },
    _lux_player_get_ready_state(handle, output) {
      this.HEAPU32[output >>> 2] = 3;
      return 0;
    },
    _lux_player_get_network_state(handle, output) {
      this.HEAPU32[output >>> 2] = 2;
      return 0;
    },
    _lux_player_get_statistics(handle, output) {
      assert.equal(this.HEAPU32[output >>> 2], 120);
      this.HEAPU64[(output + 8) >>> 3] =
        (1n << 0n) | (1n << 1n) | (1n << 9n) | (1n << 10n) | (1n << 11n) | (1n << 13n) | (1n << 14n);
      this.HEAPF64[(output + 16) >>> 3] = 1.5;
      this.HEAPU64[(output + 24) >>> 3] = 2n;
      this.HEAPF64[(output + 88) >>> 3] = 125;
      this.HEAPU32[(output + 96) >>> 2] = 1280;
      this.HEAPU32[(output + 100) >>> 2] = 720;
      this.HEAPU32[(output + 108) >>> 2] = 360;
      this.HEAPU32[(output + 112) >>> 2] = 1;
      return 0;
    },
    _lux_player_get_error(handle, info, message, size) {
      this.HEAPU32[(info >>> 2) + 1] = 0;
      this.HEAPU32[size >>> 2] = 0;
      return 0;
    },
    _lux_player_poll_event(handle, event, available) {
      if (!this.handles.has(handle)) return 2;
      if (!this.pendingEvent) {
        this.HEAPU8[available] = 0;
        return 0;
      }
      this.pendingEvent = false;
      this.HEAPU32[(event >>> 2) + 1] = this.eventType;
      const view = new DataView(this.HEAPU8.buffer);
      view.setBigUint64(event + 8, 4n, true);
      view.setFloat64(event + 16, 1.25, true);
      view.setFloat64(event + 24, 9, true);
      this.HEAPU8[available] = 1;
      return 0;
    },
    _lux_player_poll_entry(handle, entry, available) {
      if (this.entries.length !== 0) {
        const next = this.entries.shift();
        const view = new DataView(this.HEAPU8.buffer, entry, 64);
        view.setUint32(4, next.kind, true);
        if (next.kind === 1) {
          view.setBigUint64(48, next.id, true);
          view.setUint32(56, next.result, true);
        } else {
          view.setUint32(12, next.type, true);
          view.setUint32(40, 0, true);
        }
        this.HEAPU8[available] = 1;
        return 0;
      }
      this.HEAPU32[(entry >>> 2) + 1] = 0;
      this.HEAPU32[(entry + 40) >>> 2] = 0;
      return this._lux_player_poll_event(handle, entry + 8, available);
    },
    _lux_player_poll_entry_with_detail(handle, entry, detail, detailSize, available) {
      const snapshot = this.entries[0]?.detail;
      const bytes = snapshot === undefined ? null : new TextEncoder().encode(JSON.stringify(snapshot));
      const capacity = this.HEAPU32[detailSize >>> 2];
      this.HEAPU32[detailSize >>> 2] = bytes?.length ?? 0;
      if (bytes !== null && capacity < bytes.length) {
        this.HEAPU8[available] = 1;
        return 4;
      }
      if (bytes !== null) this.HEAPU8.set(bytes, detail);
      return this._lux_player_poll_entry(handle, entry, available);
    },
    _lux_player_text_track_count(handle, count) {
      this.HEAPU32[count >>> 2] = this.tracks.size;
      return 0;
    },
    _lux_player_text_track_at(handle, index, output) {
      const track = [...this.tracks.keys()][index];
      if (track === undefined) return 1;
      this.HEAPU64[output >>> 3] = track;
      return 0;
    },
    _lux_player_add_text_track(handle, kind, label, labelSize, language, languageSize, output) {
      const id = this.nextTrack++;
      this.tracks.set(id, {
        kind,
        mode: 0,
        label: this.UTF8ToString(label, labelSize),
        language: this.UTF8ToString(language, languageSize)
      });
      this.HEAPU64[output >>> 3] = id;
      return 0;
    },
    _lux_player_add_text_track_from_url(handle, kind, url, urlSize, label, labelSize, language, languageSize, output) {
      const source = this.UTF8ToString(url, urlSize);
      if (source === "") return 1;
      const id = this.nextTrack++;
      this.tracks.set(id, {
        kind,
        mode: 0,
        url: source,
        label: this.UTF8ToString(label, labelSize),
        language: this.UTF8ToString(language, languageSize)
      });
      this.HEAPU64[output >>> 3] = id;
      return 0;
    },
    _lux_text_track_release(track) { return this.tracks.delete(track) ? 0 : 2; },
    _lux_text_track_get_kind(track, output) {
      this.HEAPU32[output >>> 2] = this.tracks.get(track)?.kind ?? 0;
      return this.tracks.has(track) ? 0 : 2;
    },
    _lux_text_track_get_mode(track, output) {
      this.HEAPU32[output >>> 2] = this.tracks.get(track)?.mode ?? 0;
      return this.tracks.has(track) ? 0 : 2;
    },
    _lux_text_track_set_mode(track, mode) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      value.mode = mode;
      return 0;
    },
    _lux_text_track_get_id(track, output, sizePointer) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      this.writeString(value.label.toLowerCase(), output, sizePointer);
      return 0;
    },
    _lux_text_track_get_label(track, output, sizePointer) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      this.writeString(value.label, output, sizePointer);
      return 0;
    },
    _lux_text_track_get_language(track, output, sizePointer) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      this.writeString(value.language, output, sizePointer);
      return 0;
    },
    _lux_text_track_active_cue_count(track, output) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      this.HEAPU32[output >>> 2] = value.mode === 0 ? 0 : (value.cues ?? []).length;
      return 0;
    },
    _lux_text_track_active_cue_at(track, index, output, text, sizePointer) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      const cue = value.mode === 0 ? undefined : value.cues?.[index];
      if (cue === undefined) return 3;
      assert.equal(this.HEAPU32[output >>> 2], 32);
      this.HEAPU32[(output + 4) >>> 2] = 0;
      this.HEAPU64[(output + 8) >>> 3] = cue.id;
      this.HEAPF64[(output + 16) >>> 3] = cue.startTime;
      this.HEAPF64[(output + 24) >>> 3] = cue.endTime;
      return this.writeString(cue.text, text, sizePointer);
    },
    _lux_settings_get() { return 1; },
    _lux_settings_set() { return 0; },
    UTF8ToString(pointer, size) {
      return new TextDecoder().decode(this.HEAPU8.subarray(pointer, pointer + size));
    },
    writeString(value, output, sizePointer) {
      const bytes = new TextEncoder().encode(value);
      const capacity = this.HEAPU32[sizePointer >>> 2];
      this.HEAPU32[sizePointer >>> 2] = bytes.length;
      if (output === 0 || capacity < bytes.length) return bytes.length === 0 ? 0 : 4;
      this.HEAPU8.set(bytes, output);
      return 0;
    },
    stringToUTF8(value, pointer, size) {
      const bytes = new TextEncoder().encode(value);
      this.HEAPU8.set(bytes.subarray(0, size - 1), pointer);
      this.HEAPU8[pointer + Math.min(bytes.length, size - 1)] = 0;
      return Math.min(bytes.length, size - 1);
    },
    lengthBytesUTF8(value) { return new TextEncoder().encode(value).length; }
  };
  return module;
}

function createCueTrack(module, player) {
  const track = player.addTextTrack(0, "English", "en");
  module.tracks.get(track.handle).cues = [
    { id: 9007199254740993n, startTime: 0.5, endTime: 2, text: "\uFEFFHé\0\nworld 🎬" },
    { id: 18446744073709551615n, startTime: 1.25, endTime: 3.5, text: "" },
  ];
  track.mode = 1;
  return track;
}

test("active cues preserve metadata and UTF-8 text in independent snapshots", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = createCueTrack(module, player);
  const baseline = new Set(module.allocations);
  const cues = track.activeCues;
  assert.deepEqual(cues, module.tracks.get(track.handle).cues);
  const next = track.getActiveCues();
  assert.notEqual(next, cues);
  assert.notEqual(next[0], cues[0]);
  track.mode = 0;
  assert.deepEqual(track.activeCues, []);
  track.mode = 2;
  assert.deepEqual(track.activeCues, cues);
  assert.deepEqual(module.allocations, baseline);
  track.dispose();
  assert.throws(() => track.activeCues, (error) => error.status === 2);
  player.dispose();
  module.HEAPU8.fill(0);
  assert.equal(cues[0].text, "\uFEFFHé\0\nworld 🎬");
  assert.equal(cues[1].id, 18446744073709551615n);
});

test("active cue scratch memory is released at every allocation failure", () => {
  for (let failAt = 1; failAt <= 5; failAt += 1) {
    const module = createModule();
    const player = LuxPlayer.create(module);
    const track = createCueTrack(module, player);
    const baseline = new Set(module.allocations);
    const malloc = module._malloc.bind(module);
    let calls = 0;
    module._malloc = (size) => ++calls === failAt ? 0 : malloc(size);
    assert.throws(() => track.getActiveCues(), RangeError);
    assert.deepEqual(module.allocations, baseline);
    track.dispose();
    player.dispose();
  }
});

test("active cue lookup errors release scratch memory without releasing the track", () => {
  for (const failAt of [0, 1, 2, 3, 4]) {
    const module = createModule();
    const player = LuxPlayer.create(module);
    const track = createCueTrack(module, player);
    const baseline = new Set(module.allocations);
    if (failAt === 0) {
      module._lux_text_track_active_cue_count = () => 2;
    } else {
      const lookup = module._lux_text_track_active_cue_at.bind(module);
      let calls = 0;
      module._lux_text_track_active_cue_at = (...args) => ++calls === failAt ? 3 : lookup(...args);
    }
    assert.throws(() => track.activeCues, (error) => error.status === (failAt === 0 ? 2 : 3));
    assert.deepEqual(module.allocations, baseline);
    assert.equal(track.label, "English");
    track.dispose();
    player.dispose();
  }
});

test("active cue reads use refreshed heap views after memory growth", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = createCueTrack(module, player);
  const expected = structuredClone(module.tracks.get(track.handle).cues);
  const malloc = module._malloc.bind(module);
  module._malloc = (size) => {
    const pointer = malloc(size);
    const memory = new ArrayBuffer(module.HEAPU8.length + 65536);
    new Uint8Array(memory).set(module.HEAPU8);
    module.HEAPU8 = new Uint8Array(memory);
    module.HEAPU32 = new Uint32Array(memory);
    module.HEAPU64 = new BigUint64Array(memory);
    module.HEAPF64 = new Float64Array(memory);
    return pointer;
  };
  assert.deepEqual(track.activeCues, expected);
  assert.equal(module.allocations.size, 0);
  track.dispose();
  player.dispose();
});

test("active cue decoding errors release scratch memory", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = createCueTrack(module, player);
  const baseline = new Set(module.allocations);
  const subarray = module.HEAPU8.subarray;
  module.HEAPU8.subarray = () => { throw new Error("decode failed"); };
  assert.throws(() => track.activeCues, /decode failed/);
  assert.deepEqual(module.allocations, baseline);
  module.HEAPU8.subarray = subarray;
  assert.equal(track.label, "English");
  track.dispose();
  player.dispose();
});

test("player creation supplies the legacy wasm config size", () => {
  const module = createModule();
  module.HEAPU8.fill(0xff);
  const create = module._lux_player_create;
  module._lux_player_create = function(config, output) {
    assert.equal(this.HEAPU32[config >>> 2], 12);
    assert.equal(this.HEAPU32[(config >>> 2) + 3], 0xffffffff);
    return create.call(this, config, output);
  };
  const player = LuxPlayer.create(module);
  player.dispose();
});

test("player bindings expose state and dispose every handle", () => {
  const module = createModule();
  const baseline = module.allocations.size;
  for (let index = 0; index < 500; index += 1) {
    const player = LuxPlayer.create(module);
    assert.equal(player.getCurrentTime(), 2.5);
    assert.equal(player.isSeeking(), true);
    assert.equal(player.getVolume(), 0.75);
    assert.equal(player.isMuted(), false);
    assert.equal(player.getPlaybackRate(), 1);
    assert.equal(player.getReadyState(), 3);
    assert.equal(player.getNetworkState(), 2);
    assert.equal(player.currentTime, 2.5);
    assert.equal(player.paused, true);
    assert.equal(player.ended, false);
    assert.equal(player.duration, 9);
    assert.equal(player.canPlayType("video/mp4"), "probably");
    assert.deepEqual(player.buffered, [{ start: 0, end: 9 }]);
    assert.deepEqual(player.seekable, [{ start: 0, end: 9 }]);
    assert.equal(player.preservesPitch, true);
    assert.deepEqual(player.getStatistics(), {
      averageInitialStartupTimeSeconds: 1.5,
      startupFailures: 2n,
      playbackFailurePercentage: null,
      averagePlaybackStalledCount: null,
      averageStalledTimePercentage: null,
      averagePlaybackBitrateKbps: null,
      averageSegmentBitrateBps: null,
      renditionSwitchCount: null,
      droppedFrames: null,
      liveLatencyMs: 125,
      displayWidth: 1280,
      displayHeight: 720,
      overloadHeight: null,
      renditionCapHeight: 360,
      renditionCapReason: "decode"
    });
    player.dispose();
    player.dispose();
  }
  assert.equal(module.handles.size, 0);
  assert.equal(module.allocations.size, baseline);
  assert.equal(module.callbacks.size, 0);
});

test("dates map the C ABI milliseconds to Date and report absence as an invalid Date", () => {
  const module = createModule();
  const baseline = module.allocations.size;
  const player = LuxPlayer.create(module);
  assert.ok(Number.isNaN(player.getStartDate().getTime()));
  assert.ok(Number.isNaN(player.dateAt(1).getTime()));
  module.startDate = 1704067200375n;
  const start = player.getStartDate();
  assert.ok(start instanceof Date);
  assert.equal(start.getTime(), 1704067200375);
  assert.equal(player.dateAt(2.625).getTime(), 1704067203000);
  assert.ok(Number.isNaN(player.dateAt(-1).getTime()));
  assert.ok(Number.isNaN(player.dateAt(Number.NaN).getTime()));
  module.startDate = -2n;
  assert.equal(player.getStartDate().getTime(), -2);
  module.startDate = 9007199254740993n * 1000n;
  assert.ok(Number.isNaN(player.getStartDate().getTime()));
  player.dispose();
  assert.throws(() => player.getStartDate(), /disposed/i);
  assert.equal(module.allocations.size, baseline);
});

test("a text track added from a URL keeps its kind, label, language and source", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const baseline = new Set(module.allocations);
  const track = player.addTextTrackFromUrl("https://example.test/caf\u00e9.vtt", 1, "Deutsch", "de");
  assert.equal(track.kind, 1);
  assert.equal(track.label, "Deutsch");
  assert.equal(track.language, "de");
  assert.equal(module.tracks.get(track.handle).url, "https://example.test/caf\u00e9.vtt");
  assert.equal(player.getTextTracks().length, 1);
  track.dispose();
  assert.deepEqual(module.allocations, baseline);
  player.dispose();
});

test("adding a text track from a URL surfaces the status and releases scratch memory", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const baseline = new Set(module.allocations);
  assert.throws(() => player.addTextTrackFromUrl("", 0, "label", "en"), { status: 1 });
  module._lux_player_add_text_track_from_url = () => 8;
  assert.throws(() => player.addTextTrackFromUrl("https://example.test/a.vtt", 0, "label", "en"), { status: 8 });
  assert.deepEqual(module.allocations, baseline);
  player.dispose();
});

test("date lookup failures surface the status and release scratch memory", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const baseline = new Set(module.allocations);
  module._lux_player_get_start_date = () => 5;
  assert.throws(() => player.getStartDate(), { status: 5 });
  module._lux_player_date_at = () => 2;
  assert.throws(() => player.dateAt(1), { status: 2 });
  assert.deepEqual(module.allocations, baseline);
  player.dispose();
});

test("binding calls release scratch allocations after allocation failures", () => {
  const cases = [
    ["canPlayType", (player) => player.canPlayType("video/mp4"), 2],
    ["setSetting", (player) => player.setSetting("key", "value"), 2],
    ["getSetting", (player) => player.getSetting("key"), 2],
    ["getSource", (player) => player.getSource(), 2],
    ["getError", (player) => player.getError(), 2],
    ["getTextTracks", (player) => player.getTextTracks(), 2],
    ["addTextTrack", (player) => player.addTextTrack(0, "label", "en"), 3],
    ["addTextTrackFromUrl", (player) => player.addTextTrackFromUrl("https://example.test/a.vtt", 0, "label", "en"), 4],
    ["readTimeRanges", (player) => player.readTimeRanges(0), 3],
    ["getStartDate", (player) => player.getStartDate(), 2],
    ["dateAt", (player) => player.dateAt(1), 2],
    ["drainEvents", (player) => player.drainEvents(), 2]
  ];
  for (const [name, invoke, count] of cases) {
    for (let failAt = 1; failAt <= count; failAt += 1) {
      const module = createModule();
      const player = LuxPlayer.create(module);
      const baseline = new Set(module.allocations);
      const malloc = module._malloc.bind(module);
      let calls = 0;
      module._malloc = (size) => ++calls === failAt ? 0 : malloc(size);
      assert.throws(() => invoke(player), RangeError, `${name}, allocation ${failAt}`);
      assert.deepEqual(module.allocations, baseline, `${name}, allocation ${failAt}`);
      player.dispose();
    }
  }
});

test("player creation releases scratch allocations after allocation failures", () => {
  for (let failAt = 1; failAt <= 3; failAt += 1) {
    const module = createModule();
    const malloc = module._malloc.bind(module);
    let calls = 0;
    module._malloc = (size) => ++calls === failAt ? 0 : malloc(size);
    assert.throws(() => LuxPlayer.create(module), RangeError);
    assert.equal(module.allocations.size, 0);
    assert.equal(module.handles.size, 0);
    assert.equal(module.callbacks.size, 0);
  }
});

test("string encoding failure releases all scratch allocations", () => {
  for (const failAt of [1, 2]) {
    const module = createModule();
    const player = LuxPlayer.create(module);
    const baseline = new Set(module.allocations);
    const encode = module.stringToUTF8.bind(module);
    let calls = 0;
    module.stringToUTF8 = (...args) => {
      if (++calls === failAt) {
        throw new Error("encoding failed");
      }
      return encode(...args);
    };
    assert.throws(() => player.setSetting("key", "value"), /encoding failed/);
    assert.deepEqual(module.allocations, baseline);
    player.dispose();
  }
});

test("notify hook pulls events and dispatches them on the JS event loop", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const received = new Promise((resolve) => {
    player.addEventListener("timeupdate", (event) => resolve(event.detail));
  });
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  assert.deepEqual(await received, {
    type: "timeupdate",
    sequence: 4n,
    currentTime: 1.25,
    duration: 9
  });
  player.dispose();
});

test("disposing a player in an event listener stops the event drain", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  player.addEventListener("timeupdate", () => player.dispose());
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  await new Promise((resolve) => queueMicrotask(resolve));
  assert.equal(module.handles.size, 0);
  assert.equal(module.allocations.size, 0);
  assert.equal(module.callbacks.size, 0);
});

test("play promises follow individual completions, not events", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const first = player.play();
  const second = player.play();
  const observed = [];
  first.then(() => observed.push("first"));
  const rejection = assert.rejects(second, { name: "AbortError" });
  module.entries.push(
    { kind: 0, type: 11 },
    { kind: 1, id: module.playIds[1], result: 3 },
    { kind: 1, id: module.playIds[0], result: 0 }
  );
  player.addEventListener("playing", () => assert.deepEqual(observed, []));
  module.notify(module.notifyToken);
  await Promise.all([first, rejection]);
  assert.deepEqual(observed, ["first"]);
  player.dispose();
});

test("play completion without an event and native error codes", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const results = [player.play(), player.play(), player.play()];
  const checks = [
    results[0],
    assert.rejects(results[1], { name: "NotAllowedError" }),
    assert.rejects(results[2], { name: "NotSupportedError" })
  ];
  module.entries.push(...module.playIds.map((id, result) => ({ kind: 1, id, result })));
  module.notify(module.notifyToken);
  await Promise.all(checks);
  player.dispose();
});

test("pause does not preempt a queued play result and disposal aborts pending requests", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const fulfilled = player.play();
  module.entries.push({ kind: 1, id: module.playIds[0], result: 0 });
  player.pause();
  module.notify(module.notifyToken);
  await fulfilled;
  const pending = player.play();
  const rejection = assert.rejects(pending, { name: "AbortError" });
  player.dispose();
  await rejection;
});

test("reentrant play and drain do not consume another request's completion", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const first = player.play();
  let second;
  player.addEventListener("playing", () => {
    second = player.play();
    player.drainEvents();
  });
  module.entries.push(
    { kind: 0, type: 11 },
    { kind: 1, id: module.playIds[0], result: 0 }
  );
  module.notify(module.notifyToken);
  await first;
  let settled = false;
  second.then(() => { settled = true; });
  await Promise.resolve();
  assert.equal(settled, false);
  module.entries.push({ kind: 1, id: module.playIds[1], result: 0 });
  module.notify(module.notifyToken);
  await second;
  player.dispose();
});

test("load waits for native abort and does not cancel later play", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const first = assert.rejects(player.play(), { name: "AbortError" });
  player.load();
  const second = player.play();
  module.entries.push(
    { kind: 1, id: module.playIds[0], result: 3 },
    { kind: 0, type: 3 },
    { kind: 1, id: module.playIds[1], result: 0 }
  );
  module.notify(module.notifyToken);
  await Promise.all([first, second]);
  player.dispose();
});

test("poll failures reject pending plays and later completions remain drainable", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const rejected = assert.rejects(player.play(), /event polling/);
  const poll = module._lux_player_poll_entry;
  module._lux_player_poll_entry = () => 3;
  assert.throws(() => player.drainEvents(), /event polling/);
  await rejected;
  module._lux_player_poll_entry = poll;
  const next = player.play();
  module.entries.push(
    { kind: 1, id: module.playIds[0], result: 3 },
    { kind: 1, id: module.playIds[1], result: 0 }
  );
  player.drainEvents();
  await next;
  player.dispose();
});

class FakeCppException extends Error {
  constructor() {
    super("std::bad_alloc");
    this.name = "bad_alloc";
  }
}

test("an exception that escapes the pump becomes an error event and stops the pump", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const rejected = assert.rejects(player.play(), (error) => {
    assert.equal(error.name, "NotSupportedError");
    assert.match(error.message, /^LUX-8003: Player invariant failed: bad_alloc: std::bad_alloc$/);
    return true;
  });
  const events = [];
  player.addEventListener("error", (event) => events.push(event.detail));
  player.addEventListener("timeupdate", () => events.push("late"));
  let polls = 0;
  module._lux_player_poll_entry_with_detail = () => {
    polls += 1;
    throw new FakeCppException();
  };
  module.notify(module.notifyToken);
  await rejected;
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(polls, 1);
  assert.equal(events.length, 1);
  assert.equal(events[0].type, "error");
  assert.equal(events[0].error.name, "MediaError");
  assert.equal(events[0].error.code, 3);
  assert.equal(events[0].error.luxCode, 8003);
  assert.equal(events[0].error.message, "LUX-8003: Player invariant failed: bad_alloc: std::bad_alloc");
  assert.ok(events[0].error.cause instanceof FakeCppException);
  assert.equal(player.faulted, true);
  assert.equal(player.getError(), events[0].error);
  assert.equal(player.error, events[0].error);
  assert.equal(player.pumpTimer, null);
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  player.scheduleDrain();
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(polls, 1);
  assert.equal(events.length, 1);
  player.dispose();
  assert.equal(module.handles.size, 0);
});

test("an exception from a direct call faults the player and later calls never reach the module", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const events = [];
  player.addEventListener("error", (event) => events.push(event.detail.error));
  module._lux_player_set_current_time = () => {
    throw new WebAssembly.RuntimeError("memory access out of bounds");
  };
  assert.throws(() => { player.currentTime = 3; }, (error) => {
    assert.equal(error.code, 3);
    assert.match(error.message, /^LUX-8003: Player invariant failed: RuntimeError: memory access out of bounds$/);
    return true;
  });
  let reads = 0;
  module._lux_player_get_current_time = () => {
    reads += 1;
    return 0;
  };
  assert.throws(() => player.currentTime, { code: 3 });
  assert.throws(() => player.pause(), { code: 3 });
  assert.equal(reads, 0);
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(events.length, 1);
  assert.equal(events[0], player.error);
  player.dispose();
  player.dispose();
  assert.equal(module.handles.size, 0);
  assert.equal(module.allocations.size, 0);
});

test("a second exception while the player is faulted reports one error event", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const events = [];
  player.addEventListener("error", (event) => events.push(event.detail.error));
  module._lux_player_set_volume = () => { throw new FakeCppException(); };
  module._lux_player_set_muted = () => { throw new Error("second"); };
  assert.throws(() => { player.volume = 0.5; }, { code: 3 });
  assert.throws(() => { player.muted = true; }, { code: 3 });
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(events.length, 1);
  assert.match(events[0].message, /bad_alloc/);
  player.dispose();
});

test("destroying a faulted player tolerates a module that can no longer run", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  module._lux_player_set_loop = () => { throw new FakeCppException(); };
  assert.throws(() => { player.loop = true; }, { code: 3 });
  module._lux_player_destroy = () => { throw new WebAssembly.RuntimeError("unreachable"); };
  player.dispose();
  assert.equal(player.disposed, true);
  assert.equal(module.callbacks.size, 0);
});

test("not-supported play retains its own diagnostic across load", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const result = player.play();
  const detail = {
    code: 3002, category: 2, severity: 2, retryable: false,
    context: [["format", "bad"]], cause: null
  };
  module.entries.push({
    kind: 1, id: module.playIds[0], result: 2,
    detail: { mediaCode: 4, message: "LUX-3002: Unsupported source type", detail }
  });
  player.load();
  module.notify(module.notifyToken);
  await assert.rejects(result, (error) => {
    assert.equal(error.name, "NotSupportedError");
    assert.equal(error.message, "LUX-3002: Unsupported source type");
    assert.equal(error.cause.name, "MediaError");
    assert.equal(error.cause.code, 4);
    assert.deepEqual(error.detail, detail);
    assert.deepEqual(error.cause.detail, detail);
    return true;
  });
  player.dispose();
});

test("not-supported play preserves the diagnostic's network media code", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const result = player.play();
  module.entries.push({
    kind: 1, id: module.playIds[0], result: 2,
    detail: {
      mediaCode: 2, message: "LUX-1003: Network request failed",
      detail: { code: 1003, category: 0, severity: 2, retryable: false, context: [], cause: null }
    }
  });
  player.load();
  module.notify(module.notifyToken);
  await assert.rejects(result, (error) =>
    error.name === "NotSupportedError" && error.cause.code === 2 &&
    error.cause.message === "LUX-1003: Network request failed" && error.detail.code === 1003);
  player.dispose();
});

test("every catalogue error keeps its declared MediaError code through play rejection", async () => {
  assert.ok(errorCatalogue.length > 0);
  assert.deepEqual(
    new Set(errorCatalogue.map((entry) => entry.mediaError)), new Set([1, 2, 3, 4]));
  for (const entry of errorCatalogue) {
    const module = createModule();
    const player = LuxPlayer.create(module);
    const result = player.play();
    const message = `LUX-${entry.code}: ${entry.name}`;
    const detail = {
      code: entry.code, category: errorCategories.indexOf(entry.category), severity: 2,
      retryable: false, context: [], cause: null
    };
    module.entries.push({
      kind: 1, id: module.playIds[0], result: 2,
      detail: { mediaCode: entry.mediaError, message, detail }
    });
    player.load();
    module.notify(module.notifyToken);
    await assert.rejects(result, (error) => {
      assert.equal(error.cause.name, "MediaError", entry.name);
      assert.equal(error.cause.code, entry.mediaError, entry.name);
      assert.equal(error.cause.message, message);
      assert.equal(error.detail.code, entry.code);
      return true;
    });
    player.dispose();
  }
});

test("MediaError rejects codes outside the four HTML categories", () => {
  for (const code of [0, 5, -1, 2.5, "2", null, undefined]) {
    assert.throws(() => mapMediaErrorCode(code), RangeError, String(code));
  }
});

test("play reactions run before the next queued event", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const order = [];
  const play = player.play().then(() => order.push("reaction"));
  const paused = new Promise((resolve) => {
    player.addEventListener("playing", () => {
      order.push("playing");
      module.notify(module.notifyToken);
    });
    player.addEventListener("pause", () => {
      order.push("pause");
      resolve();
    });
  });
  module.entries.push(
    { kind: 0, type: 11 },
    { kind: 1, id: module.playIds[0], result: 0 },
    { kind: 0, type: 19 }
  );
  module.notify(module.notifyToken);
  await Promise.all([play, paused]);
  assert.deepEqual(order, ["playing", "reaction", "pause"]);
  player.dispose();
});

for (const operation of ["load", "setSource"]) {
  test(`${operation} from a play reaction discards old buffered events`, async () => {
    const module = createModule();
    const player = LuxPlayer.create(module);
    const received = [];
    player.addEventListener("pause", () => received.push("old-deferred"));
    player.addEventListener("volumechange", () => received.push("old-buffered"));
    const newEvent = new Promise((resolve) => {
      player.addEventListener("timeupdate", () => {
        received.push("new");
        resolve();
      });
    });
    const reset = () => {
      module.entries = module.entries.filter((entry) => entry.kind === 1);
      module.entries.push({ kind: 0, type: 17 });
      module.notify(module.notifyToken);
      return 0;
    };
    module._lux_player_load = reset;
    module._lux_player_set_source = reset;
    const first = player.play().then(() => {
      if (operation === "load") player.load();
      else player.setSource("https://example.test/a.mp4");
    });
    const second = player.play();
    module.entries.push(
      { kind: 1, id: module.playIds[0], result: 0 },
      { kind: 0, type: 19 },
      { kind: 0, type: 22 },
      { kind: 1, id: module.playIds[1], result: 3 }
    );
    const rejected = assert.rejects(second, { name: "AbortError" });
    module.notify(module.notifyToken);
    await Promise.all([first, rejected, newEvent]);
    assert.deepEqual(received, ["new"]);
    player.dispose();
  });
}

test("a failed load does not discard the deferred event", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const paused = new Promise((resolve) => player.addEventListener("pause", resolve));
  const first = player.play().then(() => {
    module._lux_player_load = () => 1;
    assert.throws(() => player.load(), /load failed/);
  });
  module.entries.push(
    { kind: 1, id: module.playIds[0], result: 0 },
    { kind: 0, type: 19 }
  );
  module.notify(module.notifyToken);
  await Promise.all([first, paused]);
  player.dispose();
});

test("text track handles expose typed metadata and release explicitly", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  assert.equal(track.kind, 0);
  assert.equal(track.label, "English");
  assert.equal(track.language, "en");
  track.mode = 2;
  assert.equal(track.mode, 2);
  track.dispose();
  assert.equal(module.tracks.size, 0);
  player.dispose();
});

function configureFailingTrackEnumeration(module, existingHandle, failedReleaseHandle = null) {
  const trackStorage = new Map([
    [1n, { kind: 0, mode: 0, label: "English", language: "en" }],
    [2n, { kind: 0, mode: 0, label: "French", language: "fr" }],
    [3n, { kind: 0, mode: 0, label: "Spanish", language: "es" }]
  ]);
  const acquiredHandles = new Map([[existingHandle, trackStorage.get(1n)]]);
  const releasedHandles = [];
  module._lux_player_text_track_count = (_player, output) => {
    module.HEAPU32[output >>> 2] = 3;
    return 0;
  };
  module._lux_player_text_track_at = (_player, index, output) => {
    if (index === 2) return 1;
    const handle = 101n + BigInt(index);
    acquiredHandles.set(handle, [...trackStorage.values()][index]);
    module.HEAPU64[output >>> 3] = handle;
    return 0;
  };
  module._lux_text_track_release = (handle) => {
    releasedHandles.push(handle);
    if (handle === failedReleaseHandle) return 2;
    return acquiredHandles.delete(handle) ? 0 : 2;
  };
  module._lux_text_track_get_kind = (handle, output) => {
    const track = acquiredHandles.get(handle);
    if (track === undefined) return 2;
    module.HEAPU32[output >>> 2] = track.kind;
    return 0;
  };
  return { trackStorage, acquiredHandles, releasedHandles };
}

test("failed text track enumeration releases handles without masking lookup errors", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const existing = player.addTextTrack(0, "English", "en");
  const { trackStorage, acquiredHandles, releasedHandles } =
    configureFailingTrackEnumeration(module, existing.handle);
  const baseline = new Set(module.allocations);

  assert.throws(
    () => player.getTextTracks(),
    (error) => !(error instanceof AggregateError) &&
      error.status === 1 && error.message.includes("text track lookup")
  );
  assert.deepEqual(releasedHandles, [101n, 102n]);
  assert.deepEqual([...acquiredHandles.keys()], [existing.handle]);
  assert.equal(existing.kind, 0);
  assert.deepEqual([...trackStorage.keys()], [1n, 2n, 3n]);
  assert.deepEqual(module.allocations, baseline);
  existing.dispose();
  player.dispose();
});

test("failed text track enumeration aggregates release failures after attempting every release", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const existing = player.addTextTrack(0, "English", "en");
  const { trackStorage, acquiredHandles, releasedHandles } =
    configureFailingTrackEnumeration(module, existing.handle, 101n);
  const baseline = new Set(module.allocations);

  assert.throws(() => player.getTextTracks(), (error) => {
    assert.ok(error instanceof AggregateError);
    assert.equal(error.errors.length, 2);
    assert.equal(error.errors[0].status, 1);
    assert.match(error.errors[0].message, /text track lookup/);
    assert.equal(error.errors[1].status, 2);
    assert.match(error.errors[1].message, /text track release/);
    assert.equal(error.cause, error.errors[0]);
    return true;
  });
  assert.deepEqual(releasedHandles, [101n, 102n]);
  assert.deepEqual([...acquiredHandles.keys()], [existing.handle, 101n]);
  assert.equal(existing.kind, 0);
  assert.deepEqual([...trackStorage.keys()], [1n, 2n, 3n]);
  assert.deepEqual(module.allocations, baseline);
  existing.dispose();
  player.dispose();
});

test("JavaScript MediaError categories match the C++ category table", () => {
  const categories = new Map([
    ["network", 2], ["ads", 2], ["manifest", 4], ["demux", 3],
    ["decode", 3], ["drm", 3], ["text", 3], ["player", 3]
  ]);
  for (const [category, code] of categories) {
    assert.equal(mapErrorCategory(category), code);
    assert.equal(mapMediaErrorCode(code), code);
  }
  assert.throws(() => mapMediaErrorCode(0), RangeError);
});

test("browser media payload transfer counts its single explicit copy", () => {
  const transfer = new MediaPayloadTransfer();
  const source = Uint8Array.from([0, 1, 2, 3]);
  const output = transfer.copyForBrowser(source);
  assert.equal(output, source);
  let appended;
  transfer.appendBuffer({ appendBuffer(value) { appended = value; } }, source);
  assert.equal(appended, source);
  class Chunk {
    constructor(options) { this.options = options; }
  }
  const chunk = transfer.createEncodedVideoChunk(Chunk, { type: "key", timestamp: 0 }, source);
  assert.equal(chunk.options.data, source);
  assert.deepEqual(transfer.stats, { samples: 3, copies: 0, bytesCopied: 0 });
  transfer.reset();
  assert.deepEqual(transfer.stats, { samples: 0, copies: 0, bytesCopied: 0 });
});

test("SDK request hooks can be configured and cleared", () => {
  const module = {};
  const hook = ({ url }) => ({ url: `${url}?signed=1` });
  setRequestHook(module, hook);
  assert.equal(module.LuxRequestHook, hook);
  setRequestHook(module, null);
  assert.equal(module.LuxRequestHook, null);
  assert.throws(() => setRequestHook(module, "invalid"), TypeError);
});

function createSettingsModule() {
  const module = createModule();
  module.stored = new Map();
  module._lux_settings_set = function (handle, key, keySize, value, valueSize) {
    this.stored.set(this.UTF8ToString(key, keySize), this.UTF8ToString(value, valueSize));
    return 0;
  };
  module._lux_settings_get = function (handle, key, keySize, output, sizePointer) {
    const text = this.stored.get(this.UTF8ToString(key, keySize));
    if (text === undefined) return 1;
    const bytes = new TextEncoder().encode(text);
    const capacity = this.HEAPU32[sizePointer >>> 2];
    this.HEAPU32[sizePointer >>> 2] = bytes.length;
    if (output === 0 || capacity < bytes.length) return bytes.length === 0 ? 0 : 4;
    this.HEAPU8.set(bytes, output);
    return 0;
  };
  module.UTF8ToString = (pointer, size) => new TextDecoder().decode(module.HEAPU8.subarray(pointer, pointer + size));
  module.lengthBytesUTF8 = (value) => new TextEncoder().encode(value).length;
  module.stringToUTF8 = (value, pointer, capacity) => {
    const bytes = new TextEncoder().encode(value);
    module.HEAPU8.set(bytes.subarray(0, capacity - 1), pointer);
    module.HEAPU8[pointer + Math.min(bytes.length, capacity - 1)] = 0;
    return bytes.length;
  };
  return module;
}

test("typed settings are encoded to and decoded from the C text form", () => {
  const module = createSettingsModule();
  const player = LuxPlayer.create(module);
  const cases = [
    ["network.cmcd.enabled", true, "true"],
    ["network.cmcd.mode", "header", "header"],
    ["abr.max_height", 720, "720"],
    ["abr.cap_to_viewport", false, "false"]
  ];
  for (const [key, value, text] of cases) {
    player.setSetting(key, value);
    assert.equal(module.stored.get(key), text);
    assert.deepEqual(player.getSetting(key), value);
  }
  player.dispose();
});

test("typed settings reject values of the wrong type before calling the module", () => {
  const module = createSettingsModule();
  const player = LuxPlayer.create(module);
  assert.throws(() => player.setSetting("network.cmcd.enabled", "true"), TypeError);
  assert.throws(() => player.setSetting("abr.max_height", "720"), TypeError);
  assert.throws(() => player.setSetting("abr.max_height", 720.5), TypeError);
  assert.throws(() => player.setSetting("abr.max_height", Number.NaN), TypeError);
  assert.throws(() => player.setSetting("network.cmcd.mode", 3), TypeError);
  assert.equal(module.stored.size, 0);
  player.dispose();
});

test("output path preferences are forwarded only to the player's claimed output", () => {
  const module = createSettingsModule();
  const create = module._lux_player_create;
  const outputs = [];
  module._lux_player_create = function (config, output) {
    outputs.push(this.LuxMediaOutputs.claim());
    return create.call(this, config, output);
  };
  const first = LuxPlayer.create(module, { video: new EventTarget() });
  const second = LuxPlayer.create(module, { video: new EventTarget() });
  const path = (index) => module.LuxMediaOutputs.preferredOutputPath(outputs[index]);
  assert.deepEqual([path(0), path(1)], [0, 0]);
  first.setSetting("engine.output_path", "webcodecs");
  second.setSetting("engine.output_path", "mse");
  assert.deepEqual([path(0), path(1)], [2, 1]);
  module._lux_settings_set = () => 1;
  assert.throws(() => first.setSetting("engine.output_path", "invalid"));
  assert.equal(path(0), 2);
  first.dispose();
  second.dispose();
});

test("ManagedMediaSource requires MSE only when standard MediaSource is absent", () => {
  const standard = { MediaSource: class {} };
  const managed = { ManagedMediaSource: class {} };
  const requiresMse = (api) => createMediaOutputs({}, api).deviceRequiresMse();
  assert.deepEqual(
    [requiresMse({}), requiresMse(standard), requiresMse(managed), requiresMse({ ...standard, ...managed })],
    [false, false, true, false]);
});

test("list, double and duration settings round trip", () => {
  const module = createSettingsModule();
  const player = LuxPlayer.create(module);
  const lists = Object.entries(settingKinds).filter(([, kind]) => kind === "string_list");
  const doubles = Object.entries(settingKinds).filter(([, kind]) => kind === "double");
  const durations = Object.entries(settingKinds).filter(([, kind]) => kind === "duration");
  assert.ok(lists.length > 0 && doubles.length > 0 && durations.length > 0);
  player.setSetting(lists[0][0], ["en", "fr"]);
  assert.equal(module.stored.get(lists[0][0]), "en,fr");
  assert.deepEqual(player.getSetting(lists[0][0]), ["en", "fr"]);
  player.setSetting(lists[0][0], []);
  assert.deepEqual(player.getSetting(lists[0][0]), []);
  assert.throws(() => player.setSetting(lists[0][0], ["a,b"]), TypeError);
  assert.throws(() => player.setSetting(lists[0][0], [""]), TypeError);
  assert.throws(() => player.setSetting(lists[0][0], ["en", ""]), TypeError);
  assert.throws(() => player.setSetting(lists[0][0], "en"), TypeError);
  player.setSetting(doubles[0][0], 1.5);
  assert.equal(player.getSetting(doubles[0][0]), 1.5);
  assert.throws(() => player.setSetting(doubles[0][0], Number.POSITIVE_INFINITY), TypeError);
  player.setSetting(durations[0][0], 250);
  assert.equal(module.stored.get(durations[0][0]), "250");
  assert.equal(player.getSetting(durations[0][0]), 250);
  player.dispose();
});

test("unknown setting keys pass their text through for the native registry to judge", () => {
  const module = createSettingsModule();
  const player = LuxPlayer.create(module);
  player.setSetting("vendor.unknown", "text");
  assert.equal(module.stored.get("vendor.unknown"), "text");
  assert.equal(player.getSetting("vendor.unknown"), "text");
  player.dispose();
});

test("generated setting kinds cover every web setting and nothing else", () => {
  const kinds = new Set(Object.values(settingKinds));
  assert.deepEqual([...kinds].sort(), [
    "boolean", "byte_size", "double", "duration", "enum", "integer", "string", "string_list"
  ]);
  assert.equal(Object.isFrozen(settingKinds), true);
  assert.equal(settingKinds["network.cmcd.enabled"], "boolean");
  assert.equal(settingKinds["network.cmcd.mode"], "enum");
});
