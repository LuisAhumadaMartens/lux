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
import { useTheme } from "./samples/theme_guide_sample.mjs";
import { createMediaOutputs, resolveSourceUrl } from "./media_output.mjs";
import { committedOutputFor, reportOutputCommit } from "./output_commit.mjs";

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
    _lux_player_seek_to_live(handle, output) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU8[output] = this.live === undefined ? 0 : 1;
      if (this.live !== undefined) this.live.atEdge = true;
      return 0;
    },
    _lux_player_is_at_live_edge(handle, output) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU8[output] = this.live?.atEdge === true ? 1 : 0;
      return 0;
    },
    _lux_player_get_live_latency(handle, seconds, available) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPF64[seconds >>> 3] = this.live?.latency ?? 0;
      this.HEAPU8[available] = this.live === undefined ? 0 : 1;
      return 0;
    },
    _lux_player_get_target_latency(handle, seconds, available) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPF64[seconds >>> 3] = this.live?.target ?? 0;
      this.HEAPU8[available] = this.live === undefined ? 0 : 1;
      return 0;
    },
    adBreaks: [],
    currentAdBreakIndex: -1,
    currentAdBreakSequence: [],
    stitchedCalls: [],
    acceptStitched: true,
    serverGuidedCalls: [],
    clientSideCalls: [],
    clientSideReports: [],
    clientSideEnds: 0,
    timedMetadataEnabled: [],
    timedMetadata: [],
    _lux_player_get_content_time(handle, seconds) {
      if (!this.handles.has(handle)) return 2;
      const current = this.adBreaks[this.currentAdBreakIndex];
      this.HEAPF64[seconds >>> 3] = current === undefined ? 12 : current.contentStart;
      return 0;
    },
    contentSeeks: [],
    _lux_player_seek_to_content_time(handle, seconds, output) {
      if (!this.handles.has(handle)) return 2;
      if (!Number.isFinite(seconds)) return 1;
      this.contentSeeks.push(seconds);
      this.HEAPU8[output] = seconds < 100 ? 1 : 0;
      return 0;
    },
    _lux_player_get_current_ad_break_time(handle, seconds) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPF64[seconds >>> 3] = this.adBreaks[this.currentAdBreakIndex] === undefined ? Number.NaN : 3.5;
      return 0;
    },
    writeAdBreak(adBreak, record, id, sizePointer) {
      if (this.HEAPU32[record >>> 2] !== 64) return 1;
      const view = new DataView(this.HEAPU8.buffer, record, 64);
      view.setUint32(4, this.byteLength(adBreak.id), true);
      view.setFloat64(8, adBreak.start, true);
      view.setFloat64(16, adBreak.end, true);
      view.setFloat64(24, adBreak.contentStart, true);
      view.setFloat64(32, adBreak.contentResume, true);
      view.setFloat64(40, adBreak.skipControlOffset ?? 0, true);
      view.setFloat64(48, adBreak.skipControlDuration ?? 0, true);
      view.setUint8(56, adBreak.skipControlOffset === undefined ? 0 : 1);
      view.setUint8(57, adBreak.skipControlDuration === undefined ? 0 : 1);
      view.setUint8(58, adBreak.restrictSkip ? 1 : 0);
      view.setUint8(59, adBreak.restrictJump ? 1 : 0);
      return this.writeStrings([adBreak.id], id, sizePointer);
    },
    readAdBreakRules(view, offset) {
      const rules = {};
      if (view.getUint8(offset + 16) === 1) rules.skipControlOffset = view.getFloat64(offset, true);
      if (view.getUint8(offset + 17) === 1) rules.skipControlDuration = view.getFloat64(offset + 8, true);
      if (view.getUint8(offset + 18) === 1) rules.restrictSkip = true;
      if (view.getUint8(offset + 19) === 1) rules.restrictJump = true;
      return rules;
    },
    canSkip: false,
    skips: 0,
    adRestrictionsEnabled: [],
    adRestrictions: [],
    _lux_player_can_skip_ad_break(handle, output) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU8[output] = this.canSkip ? 1 : 0;
      return 0;
    },
    _lux_player_skip_ad_break(handle, output) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU8[output] = this.canSkip ? 1 : 0;
      if (this.canSkip) this.skips += 1;
      return 0;
    },
    _lux_player_set_ad_restrictions_enabled(handle, enabled) {
      if (!this.handles.has(handle)) return 2;
      this.adRestrictionsEnabled.push(enabled);
      return 0;
    },
    _lux_player_poll_ad_restriction(handle, record, id, idSize, available) {
      if (!this.handles.has(handle)) return 2;
      const view = new DataView(this.HEAPU8.buffer, record, 24);
      if (view.getUint32(0, true) !== 24) return 1;
      const item = this.adRestrictions[0];
      if (item === undefined) {
        this.HEAPU8[available] = 0;
        this.HEAPU32[idSize >>> 2] = 0;
        return 0;
      }
      this.HEAPU8[available] = 1;
      const status = this.writeStrings([item.breakId], id, idSize);
      if (status !== 0) return status;
      view.setUint32(4, item.kind, true);
      view.setUint32(8, this.byteLength(item.breakId), true);
      view.setFloat64(16, item.requested, true);
      this.adRestrictions.shift();
      return 0;
    },
    _lux_player_ad_break_count(handle, count) {
      if (!this.handles.has(handle)) return 2;
      this.HEAPU32[count >>> 2] = this.adBreaks.length;
      return 0;
    },
    _lux_player_ad_break_at(handle, index, record, id, sizePointer) {
      const adBreak = this.adBreaks[index];
      if (adBreak === undefined) return 1;
      return this.writeAdBreak(adBreak, record, id, sizePointer);
    },
    _lux_player_get_current_ad_break(handle, record, id, sizePointer, available) {
      if (!this.handles.has(handle)) return 2;
      if (this.currentAdBreakSequence.length > 0) this.currentAdBreakIndex = this.currentAdBreakSequence.shift();
      const adBreak = this.adBreaks[this.currentAdBreakIndex];
      this.HEAPU8[available] = adBreak === undefined ? 0 : 1;
      if (adBreak === undefined) {
        this.HEAPU32[sizePointer >>> 2] = 0;
        return 0;
      }
      return this.writeAdBreak(adBreak, record, id, sizePointer);
    },
    _lux_player_set_stitched_ad_breaks(handle, breaks, count, ids, idsSize, accepted) {
      if (!this.handles.has(handle)) return 2;
      if ((breaks === 0 && count !== 0) || (ids === 0 && idsSize !== 0)) return 1;
      const call = [];
      let offset = 0;
      for (let index = 0; index < count; index += 1) {
        const view = new DataView(this.HEAPU8.buffer, breaks + index * 48, 48);
        if (view.getUint32(0, true) !== 48) return 1;
        const size = view.getUint32(4, true);
        call.push({ id: this.UTF8ToString(ids + offset, size), start: view.getFloat64(8, true), duration: view.getFloat64(16, true), ...this.readAdBreakRules(view, 24) });
        offset += size;
      }
      if (offset !== idsSize) return 1;
      this.stitchedCalls.push(call);
      this.HEAPU8[accepted] = this.acceptStitched ? 1 : 0;
      return 0;
    },
    readAdBreakRecords(breaks, count, ids, idsSize, recordSize, read) {
      if ((breaks === 0 && count !== 0) || (ids === 0 && idsSize !== 0)) return null;
      const call = [];
      let offset = 0;
      for (let index = 0; index < count; index += 1) {
        const view = new DataView(this.HEAPU8.buffer, breaks + index * recordSize, recordSize);
        if (view.getUint32(0, true) !== recordSize) return null;
        const size = view.getUint32(4, true);
        call.push({ id: this.UTF8ToString(ids + offset, size), ...read(view) });
        offset += size;
      }
      return offset === idsSize ? call : null;
    },
    _lux_player_set_server_guided_ad_breaks(handle, breaks, count, ids, idsSize, accepted) {
      if (!this.handles.has(handle)) return 2;
      const call = this.readAdBreakRecords(breaks, count, ids, idsSize, 64, (view) => {
        const entry = { contentStart: view.getFloat64(8, true), duration: view.getFloat64(16, true) };
        if (view.getUint8(32) === 1) entry.resumeOffset = view.getFloat64(24, true);
        return { ...entry, ...this.readAdBreakRules(view, 40) };
      });
      if (call === null) return 1;
      this.serverGuidedCalls.push(call);
      this.HEAPU8[accepted] = this.acceptStitched ? 1 : 0;
      return 0;
    },
    _lux_player_set_client_side_ad_breaks(handle, breaks, count, ids, idsSize, accepted) {
      if (!this.handles.has(handle)) return 2;
      const call = this.readAdBreakRecords(breaks, count, ids, idsSize, 16, (view) => ({ contentStart: view.getFloat64(8, true) }));
      if (call === null) return 1;
      this.clientSideCalls.push(call);
      this.HEAPU8[accepted] = this.acceptStitched ? 1 : 0;
      return 0;
    },
    _lux_player_report_client_side_ad_break(handle, id, idSize, time, accepted) {
      if (!this.handles.has(handle)) return 2;
      if (id === 0 && idSize !== 0) return 1;
      this.clientSideReports.push([this.UTF8ToString(id, idSize), time]);
      this.HEAPU8[accepted] = this.acceptStitched ? 1 : 0;
      return 0;
    },
    _lux_player_end_client_side_ad_break(handle) {
      if (!this.handles.has(handle)) return 2;
      this.clientSideEnds += 1;
      return 0;
    },
    _lux_player_set_ad_time_mapping(handle, mapping) {
      if (!this.handles.has(handle)) return 2;
      if (this.adTimeMappingStatus !== undefined) return this.adTimeMappingStatus;
      if (mapping === 0) {
        this.adTimeMapping = null;
        return 0;
      }
      const words = this.HEAPU32.slice(mapping >>> 2, (mapping >>> 2) + 7);
      this.adTimeMapping = {
        size: words[0],
        userData: words[1],
        hasMapping: this.callbacks.get(words[2]),
        contentTimeForStreamTime: this.callbacks.get(words[3]),
        streamTimeForContentTime: this.callbacks.get(words[4]),
        previousBreakForStreamTime: this.callbacks.get(words[5]),
        release: words[6]
      };
      return 0;
    },
    _lux_player_set_timed_metadata_enabled(handle, enabled) {
      if (!this.handles.has(handle)) return 2;
      this.timedMetadataEnabled.push(enabled);
      return 0;
    },
    _lux_player_poll_timed_metadata(handle, record, data, dataSize, available) {
      if (!this.handles.has(handle)) return 2;
      const view = new DataView(this.HEAPU8.buffer, record, 40);
      if (view.getUint32(0, true) !== 40) return 1;
      const item = this.timedMetadata[0];
      const capacity = this.HEAPU32[dataSize >>> 2];
      if (item === undefined) {
        this.HEAPU8[available] = 0;
        this.HEAPU32[dataSize >>> 2] = 0;
        return 0;
      }
      const scheme = new TextEncoder().encode(item.scheme);
      const value = new TextEncoder().encode(item.value);
      const size = scheme.length + value.length + item.payload.length;
      this.HEAPU8[available] = 1;
      this.HEAPU32[dataSize >>> 2] = size;
      if (capacity < size) return 4;
      view.setUint32(4, item.kind, true);
      view.setUint32(8, item.id, true);
      view.setUint32(12, scheme.length, true);
      view.setUint32(16, value.length, true);
      view.setUint32(20, item.payload.length, true);
      view.setFloat64(24, item.startTime, true);
      view.setFloat64(32, item.duration, true);
      this.HEAPU8.set(scheme, data);
      this.HEAPU8.set(value, data + scheme.length);
      this.HEAPU8.set(item.payload, data + scheme.length + value.length);
      this.timedMetadata.shift();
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
      const trackId = this.entries[0]?.trackId;
      const bytes = trackId !== undefined
        ? new TextEncoder().encode(trackId)
        : snapshot === undefined ? null : new TextEncoder().encode(JSON.stringify(snapshot));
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
    audioTracks: [],
    videoTracks: [],
    selections: [],
    cueCalls: [],
    writeStrings(parts, output, sizePointer) {
      const bytes = new TextEncoder().encode(parts.join(""));
      const capacity = this.HEAPU32[sizePointer >>> 2];
      this.HEAPU32[sizePointer >>> 2] = bytes.length;
      if (bytes.length === 0) return 0;
      if (output === 0 || capacity < bytes.length) return 4;
      this.HEAPU8.set(bytes, output);
      return 0;
    },
    byteLength(text) { return new TextEncoder().encode(text).length; },
    _lux_player_audio_track_count(handle, count) {
      if (this.trackStatus) return this.trackStatus;
      this.HEAPU32[count >>> 2] = this.audioTracks.length;
      return 0;
    },
    _lux_player_audio_track_at(handle, index, record, strings, sizePointer) {
      const track = this.audioTracks[index];
      if (track === undefined || this.HEAPU32[record >>> 2] !== 24) return 1;
      if (this.trackLookupStatus && strings !== 0) return this.trackLookupStatus;
      const view = new DataView(this.HEAPU8.buffer, record, 24);
      view.setUint32(4, track.kind, true);
      view.setUint32(8, track.enabled ? 1 : 0, true);
      view.setUint32(12, this.byteLength(track.id), true);
      view.setUint32(16, this.byteLength(track.label), true);
      view.setUint32(20, this.byteLength(track.language), true);
      return this.writeStrings([track.id, track.label, track.language], strings, sizePointer);
    },
    _lux_player_video_track_count(handle, count) {
      this.HEAPU32[count >>> 2] = this.videoTracks.length;
      return 0;
    },
    _lux_player_video_track_at(handle, index, record, strings, sizePointer) {
      const track = this.videoTracks[index];
      if (track === undefined || this.HEAPU32[record >>> 2] !== 40) return 1;
      const view = new DataView(this.HEAPU8.buffer, record, 40);
      view.setUint32(4, track.kind, true);
      view.setUint32(8, track.selected ? 1 : 0, true);
      view.setInt32(12, track.height, true);
      view.setBigInt64(16, BigInt(track.bitrateBps), true);
      view.setUint32(24, this.byteLength(track.id), true);
      view.setUint32(28, this.byteLength(track.label), true);
      view.setUint32(32, this.byteLength(track.language), true);
      view.setUint32(36, this.byteLength(track.codec), true);
      return this.writeStrings([track.id, track.label, track.language, track.codec], strings, sizePointer);
    },
    selectTrack(list, flag, kind, id, idSize, output) {
      const name = this.UTF8ToString(id, idSize);
      this.selections.push([kind, name]);
      const found = list.find((track) => track.id === name);
      if (found !== undefined) {
        for (const track of list) track[flag] = track === found;
      }
      this.HEAPU8[output] = found === undefined ? 0 : 1;
      return 0;
    },
    _lux_player_select_audio_track(handle, id, idSize, output) {
      return this.selectTrack(this.audioTracks, "enabled", "audio", id, idSize, output);
    },
    _lux_player_select_video_track(handle, id, idSize, output) {
      return this.selectTrack(this.videoTracks, "selected", "video", id, idSize, output);
    },
    _lux_player_clear_video_track_selection(handle, output) {
      this.selections.push(["video", null]);
      this.HEAPU8[output] = this.videoTracks.length === 0 ? 0 : 1;
      return 0;
    },
    _lux_text_track_cue_count(track, output) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      this.HEAPU32[output >>> 2] = (value.stored ?? []).length;
      return 0;
    },
    _lux_text_track_cue_at(track, index, cue, runs, runCapacity, data, dataSize) {
      const stored = this.tracks.get(track)?.stored?.[index];
      if (stored === undefined || this.HEAPU32[cue >>> 2] !== 112) return 1;
      const runsAvailable = this.HEAPU32[runCapacity >>> 2];
      const dataAvailable = this.HEAPU32[dataSize >>> 2];
      this.HEAPU32[runCapacity >>> 2] = stored.runs.length / 56;
      this.HEAPU32[dataSize >>> 2] = stored.data.length;
      const stride = this.HEAPU32[(cue + 84) >>> 2];
      this.HEAPU8.set(stored.header, cue);
      this.HEAPU32[(cue + 84) >>> 2] = stride;
      if (runsAvailable < stored.runs.length / 56 || dataAvailable < stored.data.length) return 4;
      if (this.cueLookupStatus) return this.cueLookupStatus;
      assert.equal(stride, 56);
      this.HEAPU8.set(stored.runs, runs);
      this.HEAPU8.set(stored.data, data);
      return 0;
    },
    _lux_text_track_add_cue(track, cue, runs, data, dataSize, id, added) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      if (this.cueStatus) return this.cueStatus;
      const view = new DataView(this.HEAPU8.buffer);
      const runCount = view.getUint32(cue + 88, true);
      const header = this.HEAPU8.slice(cue, cue + 112);
      const flags = view.getUint32(cue + 4, true);
      value.stored ??= [];
      const assigned = (flags & 64) !== 0 ? BigInt(value.stored.length + 1) : view.getBigUint64(cue + 8, true);
      const duplicate = value.stored.some((entry) => entry.id === assigned);
      this.HEAPU8[added] = duplicate ? 0 : 1;
      this.HEAPU64[id >>> 3] = duplicate ? 0n : assigned;
      if (!duplicate) {
        new DataView(header.buffer).setBigUint64(8, assigned, true);
        new DataView(header.buffer).setUint32(4, flags & ~64, true);
        value.stored.push({
          id: assigned,
          header,
          runs: this.HEAPU8.slice(runs, runs + (runCount * view.getUint32(cue + 84, true))),
          data: this.HEAPU8.slice(data, data + dataSize)
        });
      }
      return 0;
    },
    _lux_text_track_add_bitmap_cue(track, cue, rgba, rgbaSize, id, added) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      const view = new DataView(this.HEAPU8.buffer, cue, 72);
      if (view.getUint32(0, true) !== 72 || rgbaSize !== view.getUint32(64, true) * view.getUint32(68, true) * 4) {
        return 1;
      }
      value.bitmaps ??= [];
      const flags = view.getUint32(4, true);
      const assigned = (flags & 2) !== 0 ? 77n : view.getBigUint64(8, true);
      value.bitmaps.push({
        id: assigned,
        hasRegion: (flags & 1) !== 0,
        numbers: [16, 24, 32, 40, 48, 56].map((offset) => view.getFloat64(offset, true)),
        width: view.getUint32(64, true),
        height: view.getUint32(68, true),
        rgba: this.HEAPU8.slice(rgba, rgba + rgbaSize)
      });
      this.HEAPU8[added] = 1;
      this.HEAPU64[id >>> 3] = assigned;
      return 0;
    },
    _lux_text_track_remove_cue(track, id) {
      const value = this.tracks.get(track);
      if (value === undefined) return 2;
      value.stored = (value.stored ?? []).filter((entry) => entry.id !== id);
      this.cueCalls.push(["remove", id]);
      return 0;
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

test("canPlayType maps native support levels to HTML media strings and unknown levels to no support", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  for (const [level, expected] of [[0, ""], [1, "maybe"], [2, "probably"], [3, ""], [0xffffffff, ""]]) {
    module._lux_player_can_play_type = (_handle, _type, _typeSize, output) => {
      module.HEAPU32[output >>> 2] = level;
      return 0;
    };
    assert.equal(player.canPlayType("video/mp4"), expected);
  }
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

test("live attributes report NaN and false for on-demand media and follow a live presentation", () => {
  const module = createModule();
  const baseline = module.allocations.size;
  const player = LuxPlayer.create(module);
  assert.equal(player.isAtLiveEdge, false);
  assert.ok(Number.isNaN(player.liveLatency));
  assert.ok(Number.isNaN(player.targetLatency));
  assert.equal(player.seekToLive(), false);
  module.live = { atEdge: false, latency: 18, target: 6 };
  assert.equal(player.isAtLiveEdge, false);
  assert.equal(player.liveLatency, 18);
  assert.equal(player.targetLatency, 6);
  assert.equal(player.seekToLive(), true);
  assert.equal(player.isAtLiveEdge, true);
  player.dispose();
  assert.throws(() => player.seekToLive(), /disposed/i);
  assert.throws(() => player.isAtLiveEdge, /disposed/i);
  assert.throws(() => player.liveLatency, /disposed/i);
  assert.throws(() => player.targetLatency, /disposed/i);
  assert.equal(module.allocations.size, baseline);
});

test("seekToContentTime passes the content time and reports whether the seek started", () => {
  const module = createModule();
  const baseline = module.allocations.size;
  const player = LuxPlayer.create(module);
  assert.equal(player.seekToContentTime(42.5), true);
  assert.equal(player.seekToContentTime(120), false);
  assert.deepEqual(module.contentSeeks, [42.5, 120]);
  assert.throws(() => player.seekToContentTime(Number.NaN), { status: 1 });
  module._lux_player_seek_to_content_time = () => 5;
  assert.throws(() => player.seekToContentTime(1), { status: 5 });
  player.dispose();
  assert.throws(() => player.seekToContentTime(1), /disposed/i);
  assert.equal(module.allocations.size, baseline);
});

test("the liveedgechange event is delivered by name", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const received = new Promise((resolve) => {
    player.addEventListener("liveedgechange", (event) => resolve(event.detail.type), { once: true });
  });
  module.entries.push({ kind: 0, type: 24 });
  module.notify(module.notifyToken);
  assert.equal(await received, "liveedgechange");
  player.dispose();
});

test("live lookup failures surface the status and release scratch memory", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const baseline = new Set(module.allocations);
  module._lux_player_get_live_latency = () => 5;
  assert.throws(() => player.liveLatency, { status: 5 });
  module._lux_player_get_target_latency = () => 2;
  assert.throws(() => player.targetLatency, { status: 2 });
  module._lux_player_is_at_live_edge = () => 2;
  assert.throws(() => player.isAtLiveEdge, { status: 2 });
  module._lux_player_seek_to_live = () => 5;
  assert.throws(() => player.seekToLive(), { status: 5 });
  assert.deepEqual(module.allocations, baseline);
  player.dispose();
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
    ["setAppSetting", (player) => player.setAppSetting("key", "value"), 2],
    ["resetUserSetting", (player) => player.resetUserSetting("key"), 1],
    ["getSetting", (player) => player.getSetting("key"), 2],
    ["getSource", (player) => player.getSource(), 2],
    ["getError", (player) => player.getError(), 2],
    ["getTextTracks", (player) => player.getTextTracks(), 2],
    ["addTextTrack", (player) => player.addTextTrack(0, "label", "en"), 3],
    ["addTextTrackFromUrl", (player) => player.addTextTrackFromUrl("https://example.test/a.vtt", 0, "label", "en"), 4],
    ["readTimeRanges", (player) => player.readTimeRanges(0), 3],
    ["getStartDate", (player) => player.getStartDate(), 2],
    ["dateAt", (player) => player.dateAt(1), 2],
    ["seekToLive", (player) => player.seekToLive(), 1],
    ["isAtLiveEdge", (player) => player.isAtLiveEdge, 1],
    ["liveLatency", (player) => player.liveLatency, 2],
    ["targetLatency", (player) => player.targetLatency, 2],
    ["contentTime", (player) => player.contentTime, 1],
    ["seekToContentTime", (player) => player.seekToContentTime(5), 1],
    ["currentAdBreakTime", (player) => player.currentAdBreakTime, 1],
    ["adBreaks", (player) => player.adBreaks, 1],
    ["currentAdBreak", (player) => player.currentAdBreak, 3],
    ["setStitchedAdBreaks", (player) => player.setStitchedAdBreaks([{ id: "pre", start: 0, duration: 5 }]), 3],
    ["setServerGuidedAdBreaks", (player) => player.setServerGuidedAdBreaks([{ id: "pre", contentStart: 0, duration: 5 }]), 3],
    ["setClientSideAdBreaks", (player) => player.setClientSideAdBreaks([{ id: "pre", contentStart: 0 }]), 3],
    ["reportClientSideAdBreak", (player) => player.reportClientSideAdBreak("pre", 1), 2],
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

const unstartedElement = (changes = {}) => Object.assign(new EventTarget(), {
  paused: true,
  ended: false,
  calls: [],
  play() {
    this.calls.push("play");
    this.paused = false;
    return Promise.reject(new DOMException("interrupted by pause()", "AbortError"));
  },
  pause() {
    this.calls.push("pause");
    this.paused = true;
  },
}, changes);

for (const { name, paused = true, startsPlayback = true, ended = false, startsElement = false, calls } of [
  { name: "unlocks an element that the port has not started", calls: ["play", "pause"] },
  { name: "leaves an element that the port started", startsElement: true, calls: [] },
  { name: "leaves the element when already playing", paused: false, calls: [] },
  { name: "leaves the element when the engine stays paused", startsPlayback: false, calls: [] },
  { name: "leaves an ended element", ended: true, calls: [] },
]) {
  test(`play() ${name}`, () => {
    const module = createModule();
    const video = unstartedElement({ ended });
    let enginePaused = paused;
    module._lux_player_get_paused = function (handle, output) {
      this.HEAPU8[output] = enginePaused ? 1 : 0;
      return 0;
    };
    module._lux_player_play_with_id = function (handle, id) {
      this.playIds.push(id);
      enginePaused &&= !startsPlayback;
      video.paused &&= !startsElement;
      return 0;
    };
    const player = LuxPlayer.create(module, { video });
    player.play().catch(() => {});
    assert.deepEqual(video.calls, calls);
    assert.equal(video.paused, !startsElement);
    player.dispose();
  });
}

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

test("relative source URLs resolve against the base and everything else is left alone", () => {
  const base = "https://page.example/watch/index.html";
  const resolved = [
    ["video.mp4", "https://page.example/watch/video.mp4"],
    ["./video.mp4?t=1#two", "https://page.example/watch/video.mp4?t=1#two"],
    ["/path/master.m3u8", "https://page.example/path/master.m3u8"],
    ["../master.m3u8", "https://page.example/master.m3u8"],
    ["//cdn.example/master.m3u8", "https://cdn.example/master.m3u8"],
  ];
  for (const [source, expected] of resolved) {
    assert.equal(resolveSourceUrl(source, base), expected);
  }
  for (const source of ["", "  ", "HTTPS://CDN.example", "blob:https://page.example/1", "data:video/mp4,a", "http://["]) {
    assert.equal(resolveSourceUrl(source, base), source);
  }
  assert.equal(resolveSourceUrl("video.mp4", undefined), "video.mp4");
  assert.equal(resolveSourceUrl("video.mp4", "about:blank"), "video.mp4");
});

test("setSource hands the engine an absolute URL resolved against the document base", (t) => {
  const module = createModule();
  const sources = [];
  module._lux_player_set_source = (handle, pointer, size) => {
    sources.push(new TextDecoder().decode(module.HEAPU8.slice(pointer, pointer + size)));
    return 0;
  };
  const previous = globalThis.document;
  globalThis.document = { baseURI: "https://page.example/watch/" };
  t.after(() => {
    globalThis.document = previous;
  });
  const player = LuxPlayer.create(module);
  player.setSource("video.mp4");
  player.src = "https://cdn.example/a.m3u8";
  player.dispose();
  assert.deepEqual(sources, ["https://page.example/watch/video.mp4", "https://cdn.example/a.m3u8"]);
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

test("audio and video tracks are read as frozen typed records", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  assert.deepEqual(player.audioTracks, []);
  assert.deepEqual(player.getVideoTracks(), []);
  module.audioTracks = [
    { id: "audio-en", kind: 0, label: "English", language: "en", enabled: true },
    { id: "audio-es", kind: 4, label: "Español 🎧", language: "es", enabled: false },
    { id: "", kind: 9, label: "", language: "", enabled: false }
  ];
  module.videoTracks = [
    { id: "video-low", kind: 0, label: "", language: "", selected: true, height: 360, bitrateBps: 800000, codec: "avc1.64001e" },
    { id: "video-high", kind: 1, label: "HD", language: "en", selected: false, height: 2160, bitrateBps: 5000000000, codec: "hvc1.1.6.L150.90" }
  ];
  assert.deepEqual(player.getAudioTracks(), module.audioTracks);
  assert.deepEqual(player.audioTracks, module.audioTracks);
  assert.deepEqual(player.videoTracks, module.videoTracks);
  assert.ok(Object.isFrozen(player.audioTracks));
  assert.ok(Object.isFrozen(player.videoTracks[1]));
  assert.equal(module.allocations.size, 0);
  player.dispose();
});

test("track selection reports whether the engine accepted the identifier", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  module.audioTracks = [
    { id: "audio-en", kind: 0, label: "", language: "en", enabled: true },
    { id: "audio-ñ", kind: 4, label: "", language: "es", enabled: false }
  ];
  module.videoTracks = [
    { id: "low", kind: 0, label: "", language: "", selected: true, height: 360, bitrateBps: 1, codec: "" },
    { id: "high", kind: 0, label: "", language: "", selected: false, height: 720, bitrateBps: 2, codec: "" }
  ];
  assert.equal(player.selectAudioTrack("audio-ñ"), true);
  assert.equal(player.selectAudioTrack("missing"), false);
  assert.equal(player.selectVideoTrack("high"), true);
  assert.equal(player.clearVideoTrackSelection(), true);
  assert.deepEqual(module.selections, [
    ["audio", "audio-ñ"], ["audio", "missing"], ["video", "high"], ["video", null]
  ]);
  assert.equal(player.audioTracks[1].enabled, true);
  assert.equal(player.videoTracks[1].selected, true);
  assert.throws(() => player.selectAudioTrack(7), TypeError);
  assert.throws(() => player.selectVideoTrack(undefined), TypeError);
  assert.equal(module.selections.length, 4);
  assert.equal(player.faulted, false);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.getAudioTracks(), (error) => error.status === 2);
  assert.throws(() => player.selectVideoTrack("high"), (error) => error.status === 2);
});

test("track enumeration failures surface the status and release scratch memory", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  module.audioTracks = [{ id: "a", kind: 0, label: "A", language: "", enabled: true }];
  module.trackStatus = 5;
  assert.throws(() => player.getAudioTracks(), (error) => error.status === 5);
  assert.equal(module.allocations.size, 0);
  module.trackStatus = 0;
  module.trackLookupStatus = 3;
  assert.throws(() => player.getAudioTracks(), (error) => error.status === 3);
  assert.equal(module.allocations.size, 0);
  const malloc = module._malloc;
  for (let failAt = 1; failAt <= 4; failAt += 1) {
    let calls = 0;
    module.trackLookupStatus = 0;
    module._malloc = function (size) {
      calls += 1;
      return calls === failAt ? 0 : malloc.call(this, size);
    };
    assert.throws(() => player.getAudioTracks(), RangeError);
    assert.equal(module.allocations.size, 0);
  }
  module._malloc = malloc;
  assert.equal(player.getAudioTracks().length, 1);
  player.dispose();
});

function adBreakRecord(entry) {
  return { skipControlOffset: undefined, skipControlDuration: undefined, restrictSkip: false, restrictJump: false, ...entry };
}

test("ad breaks, the current break and content time are read as frozen records", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  assert.deepEqual(player.adBreaks, []);
  assert.equal(player.currentAdBreak, null);
  assert.ok(Number.isNaN(player.currentAdBreakTime));
  assert.equal(player.contentTime, 12);
  module.adBreaks = [
    adBreakRecord({ id: "pre", start: 0, end: 15, contentStart: 0, contentResume: 0 }),
    adBreakRecord({ id: "mid-ñ", start: 75, end: 105, contentStart: 60, contentResume: 60, skipControlOffset: 5, skipControlDuration: 10, restrictSkip: true, restrictJump: true })
  ];
  module.currentAdBreakIndex = 1;
  assert.deepEqual(player.getAdBreaks(), module.adBreaks);
  assert.deepEqual(player.currentAdBreak, module.adBreaks[1]);
  assert.equal(player.currentAdBreakTime, 3.5);
  assert.equal(player.contentTime, 60);
  assert.ok(Object.isFrozen(player.adBreaks));
  assert.ok(Object.isFrozen(player.getCurrentAdBreak()));
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.adBreaks, (error) => error.status === 2);
  assert.throws(() => player.currentAdBreak, (error) => error.status === 2);
});

test("the current ad break is read again when playback moves into a break with a longer identifier", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  module.adBreaks = [
    adBreakRecord({ id: "a", start: 0, end: 10, contentStart: 0, contentResume: 0 }),
    adBreakRecord({ id: "long-id", start: 10, end: 20, contentStart: 0, contentResume: 0 })
  ];
  module.currentAdBreakSequence = [0, 1, 1, 1];
  assert.deepEqual(player.currentAdBreak, module.adBreaks[1]);
  module.adBreaks = ["a", "bb", "ccc", "dddd", "eeeee"].map((id, index) => ({ id, start: index * 10, end: index * 10 + 10, contentStart: 0, contentResume: 0 }));
  module.currentAdBreakSequence = [0, 1, 2, 3, 4];
  assert.throws(() => player.currentAdBreak, (error) => error.status === 4);
  module.currentAdBreakSequence = [0, -1];
  assert.equal(player.currentAdBreak, null);
  assert.equal(module.allocations.size, 0);
  player.dispose();
});

test("stitched ad breaks are packed into records with one identifier buffer", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const breaks = [
    { id: "pre", start: 0, duration: 15 },
    { id: "", start: 40, duration: 5 },
    { id: "mid-ñ", start: 75, duration: 30, skipControlOffset: 5, skipControlDuration: 0.5, restrictSkip: true, restrictJump: true }
  ];
  assert.equal(player.setStitchedAdBreaks(breaks), true);
  assert.equal(player.setStitchedAdBreaks([]), true);
  module.acceptStitched = false;
  assert.equal(player.setStitchedAdBreaks(breaks.slice(0, 1)), false);
  assert.deepEqual(module.stitchedCalls, [breaks, [], breaks.slice(0, 1)]);
  assert.throws(() => player.setStitchedAdBreaks("pre"), TypeError);
  assert.throws(() => player.setStitchedAdBreaks([{ id: 1, start: 0, duration: 1 }]), TypeError);
  assert.throws(() => player.setStitchedAdBreaks([{ id: "a", start: "0", duration: 1 }]), TypeError);
  assert.throws(() => player.setStitchedAdBreaks(new Array(1)), TypeError);
  assert.throws(() => player.setStitchedAdBreaks([{ id: "a", start: 0, duration: 1, skipControlOffset: "5" }]), TypeError);
  assert.throws(() => player.setStitchedAdBreaks([{ id: "a", start: 0, duration: 1, restrictJump: 1 }]), TypeError);
  assert.equal(module.stitchedCalls.length, 3);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.setStitchedAdBreaks([]), (error) => error.status === 2);
});

test("server-guided ad breaks carry an optional resume offset", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const breaks = [
    { id: "replace", contentStart: 30, duration: 15 },
    { id: "insert-ñ", contentStart: 60, duration: 20, resumeOffset: 0, skipControlOffset: 0, restrictSkip: true }
  ];
  assert.equal(player.setServerGuidedAdBreaks(breaks), true);
  assert.equal(player.setServerGuidedAdBreaks([]), true);
  module.acceptStitched = false;
  assert.equal(player.setServerGuidedAdBreaks(breaks.slice(1)), false);
  assert.deepEqual(module.serverGuidedCalls, [breaks, [], breaks.slice(1)]);
  assert.throws(() => player.setServerGuidedAdBreaks("pre"), TypeError);
  assert.throws(() => player.setServerGuidedAdBreaks(new Array(1)), TypeError);
  assert.throws(() => player.setServerGuidedAdBreaks([{ id: "a", start: 0, duration: 1 }]), TypeError);
  assert.throws(() => player.setServerGuidedAdBreaks([{ id: "a", contentStart: 0, duration: 1, resumeOffset: "0" }]), TypeError);
  assert.throws(() => player.setServerGuidedAdBreaks([{ id: "a", contentStart: 0, duration: 1, skipControlDuration: null }]), TypeError);
  assert.throws(() => player.setServerGuidedAdBreaks([{ id: "a", contentStart: 0, duration: 1, restrictSkip: "yes" }]), TypeError);
  assert.equal(module.serverGuidedCalls.length, 3);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.setServerGuidedAdBreaks([]), (error) => error.status === 2);
});

test("client-side ad breaks and the reported break reach the native player", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const breaks = [
    { id: "pre", contentStart: 0 },
    { id: "post", contentStart: Number.POSITIVE_INFINITY }
  ];
  assert.equal(player.setClientSideAdBreaks(breaks), true);
  assert.equal(player.reportClientSideAdBreak("pre", 2.5), true);
  assert.equal(player.reportClientSideAdBreak("", 0), true);
  player.endClientSideAdBreak();
  module.acceptStitched = false;
  assert.equal(player.setClientSideAdBreaks([]), false);
  assert.equal(player.reportClientSideAdBreak("post", 1), false);
  assert.deepEqual(module.clientSideCalls, [breaks, []]);
  assert.deepEqual(module.clientSideReports, [["pre", 2.5], ["", 0], ["post", 1]]);
  assert.equal(module.clientSideEnds, 1);
  assert.throws(() => player.setClientSideAdBreaks([{ id: "a", contentStart: "0" }]), TypeError);
  assert.throws(() => player.setClientSideAdBreaks(new Array(1)), TypeError);
  assert.throws(() => player.reportClientSideAdBreak(1, 0), TypeError);
  assert.throws(() => player.reportClientSideAdBreak("pre", "0"), TypeError);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.setClientSideAdBreaks([]), (error) => error.status === 2);
  assert.throws(() => player.reportClientSideAdBreak("pre", 0), (error) => error.status === 2);
  assert.throws(() => player.endClientSideAdBreak(), (error) => error.status === 2);
});

test("an ad time mapping answers the engine through the Wasm function table", () => {
  const module = createModule();
  const callbacksBefore = module.callbacks.size;
  const player = LuxPlayer.create(module);
  const mapping = {
    contentTimeForStreamTime: (time) => (time < 30 ? Math.min(time, 20) : time - 10),
    streamTimeForContentTime: (time) => (time < 20 ? time : time + 10),
    previousBreakForStreamTime: (time) => (time < 20
      ? null
      : { id: "dai-ñ", start: 20, end: 30, contentStart: 20, contentResume: 20 })
  };
  player.setAdTimeMapping(mapping);
  const record = module.adTimeMapping;
  assert.equal(record.size, 28);
  assert.equal(record.release, 0);
  assert.equal(record.hasMapping(record.userData), 1);
  assert.equal(record.contentTimeForStreamTime(record.userData, 40), 30);
  assert.equal(record.streamTimeForContentTime(record.userData, 25), 35);
  const adBreak = module._malloc(64);
  const id = module._malloc(256);
  assert.equal(record.previousBreakForStreamTime(record.userData, 10, adBreak, id, 256), 0);
  assert.equal(record.previousBreakForStreamTime(record.userData, 25, adBreak, id, 256), 1);
  const view = new DataView(module.HEAPU8.buffer, adBreak, 64);
  assert.equal(module.UTF8ToString(id, view.getUint32(4, true)), "dai-ñ");
  assert.deepEqual([8, 16, 24, 32].map((offset) => view.getFloat64(offset, true)), [20, 30, 20, 20]);
  assert.equal(record.previousBreakForStreamTime(record.userData, 25, adBreak, id, 4), 0);

  const failures = [];
  const previousReportError = globalThis.reportError;
  globalThis.reportError = (error) => failures.push(error.message);
  player.setAdTimeMapping({
    hasMapping: () => false,
    contentTimeForStreamTime: () => {
      throw new Error("mapping failure");
    },
    streamTimeForContentTime: () => "late",
    previousBreakForStreamTime: () => ({ id: "x", start: 1, end: "2", contentStart: 1, contentResume: 1 })
  });
  globalThis.reportError = previousReportError;
  const replaced = module.adTimeMapping;
  assert.equal(replaced.contentTimeForStreamTime, record.contentTimeForStreamTime);
  assert.equal(replaced.hasMapping(replaced.userData), 0);
  globalThis.reportError = (error) => failures.push(error.message);
  assert.ok(Number.isNaN(replaced.contentTimeForStreamTime(replaced.userData, 1)));
  globalThis.reportError = previousReportError;
  assert.ok(Number.isNaN(replaced.streamTimeForContentTime(replaced.userData, 1)));
  assert.equal(replaced.previousBreakForStreamTime(replaced.userData, 1, adBreak, id, 256), 0);
  assert.deepEqual(failures, ["mapping failure"]);

  assert.throws(() => player.setAdTimeMapping({ contentTimeForStreamTime() {} }), TypeError);
  assert.throws(() => player.setAdTimeMapping({ ...mapping, hasMapping: true }), TypeError);
  assert.throws(() => player.setAdTimeMapping("mapping"), TypeError);
  module.adTimeMappingStatus = 5;
  assert.throws(() => player.setAdTimeMapping(null), { status: 5 });
  assert.equal(replaced.hasMapping(replaced.userData), 0);
  delete module.adTimeMappingStatus;
  player.setAdTimeMapping(null);
  assert.equal(module.adTimeMapping, null);
  assert.equal(record.hasMapping(record.userData), 0);
  module._free(adBreak);
  module._free(id);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.equal(module.callbacks.size, callbacksBefore);
  assert.throws(() => player.setAdTimeMapping(mapping), /disposed/i);
});

test("the skip control and ad restrictions reach the caller", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  assert.equal(player.canSkipAdBreak(), false);
  assert.equal(player.skipAdBreak(), false);
  module.canSkip = true;
  assert.equal(player.canSkipAdBreak(), true);
  assert.equal(player.skipAdBreak(), true);
  assert.equal(module.skips, 1);
  const received = [];
  player.setAdRestrictionListener((restriction) => {
    received.push(restriction);
    if (received.length === 1) {
      throw new Error("listener failure");
    }
  });
  const failures = [];
  const previousReportError = globalThis.reportError;
  globalThis.reportError = (error) => failures.push(error.message);
  module.adRestrictions.push(
    { kind: 0, breakId: "mid-ñ", requested: 44 },
    { kind: 1, breakId: "", requested: 2 }
  );
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  await new Promise((resolve) => setImmediate(resolve));
  globalThis.reportError = previousReportError;
  assert.deepEqual(failures, ["listener failure"]);
  assert.deepEqual(received, [
    { kind: "seek", breakId: "mid-ñ", requested: 44 },
    { kind: "playbackRate", breakId: "", requested: 2 }
  ]);
  player.setAdRestrictionListener(null);
  module.adRestrictions.push({ kind: 0, breakId: "a", requested: 1 });
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(received.length, 2);
  assert.deepEqual(module.adRestrictionsEnabled, [1, 0]);
  assert.throws(() => player.setAdRestrictionListener("listener"), TypeError);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.canSkipAdBreak(), (error) => error.status === 2);
  assert.throws(() => player.skipAdBreak(), (error) => error.status === 2);
  assert.throws(() => player.setAdRestrictionListener(null), (error) => error.status === 2);
});

test("timed metadata reaches the listener after the queued events", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const order = [];
  const received = [];
  player.addEventListener("timeupdate", () => order.push("timeupdate"));
  player.setTimedMetadataListener((metadata) => {
    order.push("metadata");
    received.push(metadata);
    if (received.length === 1) {
      throw new Error("listener failure");
    }
  });
  const failures = [];
  const previousReportError = globalThis.reportError;
  globalThis.reportError = (error) => failures.push(error.message);
  module.timedMetadata.push(
    { kind: 0, id: 99, scheme: "urn:example:ads", value: "7", startTime: 5, duration: 2, payload: Uint8Array.of(1, 2, 3) },
    { kind: 1, id: 0, scheme: "", value: "", startTime: Number.NaN, duration: Number.NaN, payload: Uint8Array.of(0x49, 0x44, 0x33) }
  );
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  await new Promise((resolve) => setImmediate(resolve));
  globalThis.reportError = previousReportError;
  assert.deepEqual(order, ["timeupdate", "metadata", "metadata"]);
  assert.deepEqual(failures, ["listener failure"]);
  assert.deepEqual(received[0], {
    kind: "emsg", schemeIdUri: "urn:example:ads", value: "7", id: 99, startTime: 5, duration: 2, payload: Uint8Array.of(1, 2, 3)
  });
  assert.equal(received[1].kind, "id3");
  assert.equal(received[1].schemeIdUri, "");
  assert.ok(Number.isNaN(received[1].startTime));
  assert.deepEqual(received[1].payload, Uint8Array.of(0x49, 0x44, 0x33));
  player.setTimedMetadataListener(null);
  module.timedMetadata.push({ kind: 1, id: 0, scheme: "", value: "", startTime: 1, duration: 0, payload: new Uint8Array(0) });
  module.pendingEvent = true;
  module.notify(module.notifyToken);
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(received.length, 2);
  assert.deepEqual(module.timedMetadataEnabled, [1, 0]);
  assert.throws(() => player.setTimedMetadataListener("listener"), TypeError);
  assert.equal(module.allocations.size, 0);
  player.dispose();
  assert.throws(() => player.setTimedMetadataListener(null), (error) => error.status === 2);
});

test("track list events carry the track identifier from the entry detail", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const seen = [];
  for (const name of [
    "audiotrackadd", "audiotrackremove", "audiotrackschange", "videotrackadd", "videotrackremove",
    "videotrackschange", "texttrackadd", "texttrackremove", "texttrackschange"
  ]) {
    player.addEventListener(name, (event) => seen.push([event.type, event.detail.type, event.detail.trackId]));
  }
  module.entries.push(
    { kind: 0, type: 25, trackId: "audio-ñ" },
    { kind: 0, type: 26, trackId: "" },
    { kind: 0, type: 27 },
    { kind: 0, type: 28, trackId: "video-high" },
    { kind: 0, type: 29, trackId: "video-low" },
    { kind: 0, type: 30 },
    { kind: 0, type: 31 },
    { kind: 0, type: 32 },
    { kind: 0, type: 33 }
  );
  module.callbacks.get(player.notifyPointer)(player.token);
  await Promise.resolve();
  await Promise.resolve();
  assert.deepEqual(seen, [
    ["audiotrackadd", "audiotrackadd", "audio-ñ"],
    ["audiotrackremove", "audiotrackremove", ""],
    ["audiotrackschange", "audiotrackschange", undefined],
    ["videotrackadd", "videotrackadd", "video-high"],
    ["videotrackremove", "videotrackremove", "video-low"],
    ["videotrackschange", "videotrackschange", undefined],
    ["texttrackadd", "texttrackadd", undefined],
    ["texttrackremove", "texttrackremove", undefined],
    ["texttrackschange", "texttrackschange", undefined]
  ]);
  assert.equal(module.allocations.size, 0);
  player.dispose();
});

test("DRM session events carry the key system, session and key statuses", async () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const seen = [];
  for (const name of ["keystatuschange", "drmsessionupdate"]) {
    player.addEventListener(name, (event) => seen.push(event.detail));
  }
  const session = {
    keySystem: "org.w3.clearkey",
    sessionId: "1",
    keyStatuses: [
      { keyId: "000102030405060708090a0b0c0d0e0f", status: "usable" },
      { keyId: "0f0e0d0c0b0a09080706050403020100", status: "output-restricted" }
    ]
  };
  module.entries.push({ kind: 0, type: 35, detail: session }, { kind: 0, type: 34, detail: session });
  module.callbacks.get(player.notifyPointer)(player.token);
  await Promise.resolve();
  await Promise.resolve();
  assert.deepEqual(seen.map((data) => data.type), ["drmsessionupdate", "keystatuschange"]);
  for (const data of seen) {
    assert.equal(data.keySystem, "org.w3.clearkey");
    assert.equal(data.sessionId, "1");
    assert.deepEqual(data.keyStatuses, session.keyStatuses);
    assert.ok(Object.isFrozen(data.keyStatuses));
    assert.equal(data.trackId, undefined);
  }
  assert.equal(module.allocations.size, 0);
  player.dispose();
});

const richCue = Object.freeze({
  id: 9223372036854775813n,
  startTime: 0.1,
  endTime: 4.75,
  runs: [
    {
      text: "Hé\0llo 🎬", voice: "Ada", language: "fr", classes: ["loud", "", "a.b"], timestamp: 1.5,
      hasTimestamp: true, bold: true, italic: false, underline: true, fontFamily: "Lux Sans", fontSize: 1.25,
      foregroundArgb: 0x80ff0001, hasForegroundColor: true, backgroundArgb: 0x40102030,
      hasBackgroundColor: true, color: "#ff0001"
    },
    {
      text: "", voice: "", language: "", classes: [], timestamp: 0, hasTimestamp: false, bold: false,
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
});

test("styled cues round trip every field through the flat record", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  assert.deepEqual(track.cues, []);
  assert.equal(track.addCue(richCue), richCue.id);
  assert.equal(track.addCue(richCue), null);
  const [stored] = track.getCues();
  assert.deepEqual(stored, richCue);
  assert.ok(Object.isFrozen(stored));
  assert.ok(Object.isFrozen(stored.runs[0].classes));
  const header = new DataView(module.tracks.get(track.handle).stored[0].header.buffer);
  assert.equal(header.getUint32(0, true), 112);
  assert.equal(header.getUint32(4, true), 4 | 8 | 16 | 32 | 128);
  assert.equal(header.getUint32(84, true), 56);
  assert.equal(header.getUint32(88, true), 2);
  assert.equal(module.allocations.size, 0);
  track.removeCue(richCue.id);
  assert.deepEqual(module.cueCalls, [["remove", richCue.id]]);
  assert.deepEqual(track.cues, []);
  player.dispose();
});

test("a complete cue written before the growing-right member keeps right-to-left lines", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  const { verticalGrowingRight, ...legacyCue } = richCue;
  assert.equal(verticalGrowingRight, true);
  assert.equal(Object.hasOwn(legacyCue, "verticalGrowingRight"), false);
  assert.equal(track.addCue(legacyCue), richCue.id);
  const [stored] = track.getCues();
  assert.equal(stored.verticalGrowingRight, false);
  assert.deepEqual(stored, { ...legacyCue, verticalGrowingRight: false });
  const header = new DataView(module.tracks.get(track.handle).stored[0].header.buffer);
  assert.equal(header.getUint32(4, true), 4 | 8 | 16 | 32);
  player.dispose();
});

test("omitted cue fields take the native defaults and an omitted id is assigned by the track", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  assert.equal(track.addCue({ startTime: 1, endTime: 2, runs: [{ text: "plain" }] }), 1n);
  assert.equal(track.addCue({ startTime: 3, endTime: 4 }), 2n);
  assert.deepEqual(track.cues[0], {
    id: 1n,
    startTime: 1,
    endTime: 2,
    runs: [{
      text: "plain", voice: "", language: "", classes: [], timestamp: 0, hasTimestamp: false, bold: false,
      italic: false, underline: false, fontFamily: "", fontSize: 0, foregroundArgb: 0xffffffff,
      hasForegroundColor: false, backgroundArgb: 0, hasBackgroundColor: false, color: ""
    }],
    region: "",
    line: 0,
    position: 50,
    size: 100,
    alignment: "center",
    positionAlignment: "auto",
    lineAlignment: "start",
    snapToLines: true,
    lineAuto: true,
    fadeInSeconds: 0,
    fadeOutSeconds: 0,
    vertical: false,
    verticalGrowingRight: false,
    sizeIsRegionExtent: false,
    rightToLeft: false,
    rubyAnnotation: "",
    assPlacement: 0,
    assScriptHeight: 0,
    constrainSizeToAnchor: false
  });
  assert.deepEqual(track.cues[1].runs, []);
  player.dispose();
});

test("malformed cue values are rejected before the module is called", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  const cases = [
    [null, TypeError],
    ["cue", TypeError],
    [{ startTime: 0, endTime: 1, id: 5 }, TypeError],
    [{ startTime: 0, endTime: 1, id: -1n }, RangeError],
    [{ startTime: 0, endTime: 1, id: 1n << 64n }, RangeError],
    [{ startTime: 0, endTime: 1, runs: "text" }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [null] }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [{ text: 7 }] }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [{ classes: "loud" }] }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [{ classes: [7] }] }, TypeError],
    [{ startTime: 0, endTime: 1, runs: new Array(2) }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [{ classes: new Array(2) }] }, TypeError],
    [{ startTime: 0, endTime: 1, runs: [{ classes: [undefined] }] }, TypeError],
    [{ startTime: 0, endTime: 1, region: 3 }, TypeError]
  ];
  for (const [cue, type] of cases) {
    assert.throws(() => track.addCue(cue), type);
  }
  assert.throws(() => track.removeCue(1), TypeError);
  assert.throws(() => track.removeCue(-1n), RangeError);
  assert.throws(() => track.addBitmapCue(null), TypeError);
  assert.throws(() => track.addBitmapCue({ startTime: 0, endTime: 1, width: 1, height: 1, rgba: [0, 0, 0, 0] }), TypeError);
  assert.throws(() => track.addBitmapCue({
    id: "1", startTime: 0, endTime: 1, width: 1, height: 1, rgba: new Uint8Array(4)
  }), TypeError);
  assert.equal(module.tracks.get(track.handle).stored, undefined);
  assert.deepEqual(module.cueCalls, []);
  assert.equal(module.allocations.size, 0);
  assert.equal(player.faulted, false);
  player.dispose();
});

test("bitmap cues copy their pixels and placement into the module", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(1, "Images", "en");
  const rgba = new Uint8ClampedArray([1, 2, 3, 4, 5, 6, 7, 8]);
  assert.equal(track.addBitmapCue({
    id: 18446744073709551615n, startTime: 0.5, endTime: 3.25, rgba, width: 2, height: 1, hasRegion: true,
    regionXPercent: 10, regionYPercent: 80.5, regionWidthPercent: 60, regionHeightPercent: 12.25
  }), 18446744073709551615n);
  assert.equal(track.addBitmapCue({ startTime: 1, endTime: 2, rgba: new Uint8Array(4), width: 1, height: 1 }), 77n);
  rgba.fill(0);
  assert.deepEqual(module.tracks.get(track.handle).bitmaps, [
    {
      id: 18446744073709551615n, hasRegion: true, numbers: [0.5, 3.25, 10, 80.5, 60, 12.25], width: 2, height: 1,
      rgba: new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8])
    },
    { id: 77n, hasRegion: false, numbers: [1, 2, 0, 0, 100, 100], width: 1, height: 1, rgba: new Uint8Array(4) }
  ]);
  assert.throws(
    () => track.addBitmapCue({ startTime: 0, endTime: 1, rgba: new Uint8Array(3), width: 1, height: 1 }),
    (error) => error.status === 1);
  assert.equal(module.allocations.size, 0);
  player.dispose();
});

test("cue calls release scratch memory at every allocation and lookup failure", () => {
  const module = createModule();
  const player = LuxPlayer.create(module);
  const track = player.addTextTrack(0, "English", "en");
  assert.equal(track.addCue(richCue), richCue.id);
  const malloc = module._malloc;
  const failing = (operation, attempts) => {
    for (let failAt = 1; failAt <= attempts; failAt += 1) {
      let calls = 0;
      module._malloc = function (size) {
        calls += 1;
        return calls === failAt ? 0 : malloc.call(this, size);
      };
      assert.throws(operation, RangeError);
      assert.equal(module.allocations.size, 0);
    }
    module._malloc = malloc;
  };
  failing(() => track.getCues(), 6);
  failing(() => track.addCue({ startTime: 0, endTime: 1 }), 5);
  failing(() => track.addBitmapCue({ startTime: 0, endTime: 1, rgba: new Uint8Array(4), width: 1, height: 1 }), 4);
  module.cueLookupStatus = 3;
  assert.throws(() => track.getCues(), (error) => error.status === 3);
  assert.equal(module.allocations.size, 0);
  module.cueLookupStatus = 0;
  module.cueStatus = 5;
  assert.throws(() => track.addCue({ startTime: 0, endTime: 1 }), (error) => error.status === 5);
  assert.equal(module.allocations.size, 0);
  assert.equal(track.getCues().length, 1);
  track.dispose();
  assert.throws(() => track.getCues(), (error) => error.status === 2);
  assert.throws(() => track.addCue(richCue), (error) => error.status === 2);
  assert.throws(() => track.removeCue(1n), (error) => error.status === 2);
  player.dispose();
});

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

function layerSettings(module) {
  const layers = { app: new Map(), user: new Map() };
  const store = (layer) => function (handle, key, keySize, value, valueSize) {
    layers[layer].set(this.UTF8ToString(key, keySize), this.UTF8ToString(value, valueSize));
    return 0;
  };
  module._lux_settings_set = store("user");
  module._lux_settings_set_app = store("app");
  module._lux_settings_reset_user = function (handle, key, keySize) {
    layers.user.delete(this.UTF8ToString(key, keySize));
    return 0;
  };
  module._lux_settings_get = function (handle, key, keySize, output, sizePointer) {
    const name = this.UTF8ToString(key, keySize);
    const text = layers.user.get(name) ?? layers.app.get(name);
    if (text === undefined) return 1;
    const bytes = new TextEncoder().encode(text);
    const capacity = this.HEAPU32[sizePointer >>> 2];
    this.HEAPU32[sizePointer >>> 2] = bytes.length;
    if (output === 0 || capacity < bytes.length) return bytes.length === 0 ? 0 : 4;
    this.HEAPU8.set(bytes, output);
    return 0;
  };
  return layers;
}

test("app values sit below user values until the user preference is reset", () => {
  const module = createSettingsModule();
  const layers = layerSettings(module);
  const player = LuxPlayer.create(module);
  player.setAppSetting("abr.max_height", 1080);
  assert.equal(layers.app.get("abr.max_height"), "1080");
  assert.equal(layers.user.size, 0);
  assert.equal(player.getSetting("abr.max_height"), 1080);
  player.setSetting("abr.max_height", 480);
  assert.equal(layers.user.get("abr.max_height"), "480");
  player.setAppSetting("abr.max_height", 720);
  assert.equal(player.getSetting("abr.max_height"), 480);
  player.resetUserSetting("abr.max_height");
  assert.equal(layers.user.size, 0);
  assert.equal(player.getSetting("abr.max_height"), 720);
  player.dispose();
});

test("app settings and resets are typed and report module failures", () => {
  const module = createSettingsModule();
  const layers = layerSettings(module);
  const player = LuxPlayer.create(module);
  assert.throws(() => player.setAppSetting("abr.max_height", "720"), TypeError);
  assert.throws(() => player.setAppSetting("network.cmcd.enabled", 1), TypeError);
  assert.equal(layers.app.size, 0);
  module._lux_settings_set_app = () => 1;
  assert.throws(() => player.setAppSetting("abr.max_height", 720), { status: 1 });
  module._lux_settings_reset_user = () => 1;
  assert.throws(() => player.resetUserSetting("missing.key"), { status: 1 });
  player.dispose();
});

test("output path preferences follow the effective value across layers", () => {
  const module = createSettingsModule();
  layerSettings(module);
  const create = module._lux_player_create;
  const outputs = [];
  module._lux_player_create = function (config, output) {
    outputs.push(this.LuxMediaOutputs.claim());
    return create.call(this, config, output);
  };
  const player = LuxPlayer.create(module, { video: new EventTarget() });
  const path = () => module.LuxMediaOutputs.preferredOutputPath(outputs[0]);
  player.setAppSetting("engine.output_path", "mse");
  assert.equal(path(), 1);
  player.setSetting("engine.output_path", "webcodecs");
  assert.equal(path(), 2);
  player.setAppSetting("engine.output_path", "auto");
  assert.equal(path(), 2);
  player.resetUserSetting("engine.output_path");
  assert.equal(path(), 0);
  player.dispose();
});

test("the committed output follows the engine, resets on emptied and stops after dispose", () => {
  const module = createSettingsModule();
  const video = new EventTarget();
  const player = LuxPlayer.create(module, { video });
  const paths = [];
  player.addEventListener("outputcommitted", (event) => paths.push(event.detail.path));
  assert.equal(player.committedOutput, null);
  reportOutputCommit(video, "mse");
  assert.equal(player.committedOutput, "mse");
  player.dispatchPlayerEvent({ type: "emptied" });
  assert.equal(player.committedOutput, null);
  reportOutputCommit(video, "webcodecs");
  assert.deepEqual(paths, ["mse", "webcodecs"]);
  player.dispose();
  reportOutputCommit(video, "mse");
  assert.deepEqual(paths, ["mse", "webcodecs"]);
  const bare = LuxPlayer.create(createSettingsModule());
  assert.equal(bare.committedOutput, null);
  bare.dispose();
});

test("creating a media source controller reports the MSE output for its element", () => {
  const element = new EventTarget();
  const outputs = createMediaOutputs({}, {});
  outputs.offer({ element, mediaSource: "auto", preferredOutputPath: 0 });
  const id = outputs.claim();
  assert.equal(committedOutputFor(element), null);
  outputs.createController(id, 5);
  assert.equal(committedOutputFor(element), "mse");
  outputs.destroyController(5);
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

function themeModule(reports) {
  const module = createSettingsModule();
  module.registrations = [];
  module._lux_theme_register = function (handle, registration, registered) {
    const fields = this.HEAPU32.subarray(registration >>> 2, (registration >>> 2) + 6);
    module.registrations.push({
      structSize: fields[0],
      flags: fields[1],
      bundle: Array.from(this.HEAPU8.subarray(fields[2], fields[2] + fields[3])),
      digest: fields[4] === 0 ? null : this.UTF8ToString(fields[4], fields[5])
    });
    const next = reports.shift();
    module.report = next.report;
    this.HEAPU8[registered] = next.registered ? 1 : 0;
    return next.status;
  };
  module._lux_theme_read_report = function (handle, output, sizePointer) {
    if (module.reportStatus !== undefined) return module.reportStatus;
    const bytes = new TextEncoder().encode(module.report ?? "");
    const capacity = this.HEAPU32[sizePointer >>> 2];
    this.HEAPU32[sizePointer >>> 2] = bytes.length;
    if (output === 0 || capacity < bytes.length) return bytes.length === 0 ? 0 : 4;
    this.HEAPU8.set(bytes, output);
    return 0;
  };
  return module;
}

test("a theme bundle is registered with its options and the report comes back parsed", () => {
  const accepted = { operation: "registration", registered: true, version: "1.2.0", applied: false, id: "cat.example.theme.dusk", diagnostics: [] };
  const refused = { ...accepted, registered: false, diagnostics: [{ severity: "error", rule: "theme.registry.digest", file: "theme.json", member: "", message: "no" }] };
  const module = themeModule([
    { status: 0, registered: true, report: JSON.stringify(accepted) },
    { status: 0, registered: false, report: JSON.stringify(refused) },
    { status: 0, registered: false, report: JSON.stringify(refused) }
  ]);
  const player = LuxPlayer.create(module);
  const allocated = module.allocations.size;
  assert.equal(player.getThemeReport(), null);
  assert.deepEqual(player.registerTheme(new Uint8Array([1, 2, 3])), accepted);
  const view = new Uint8Array([9, 4, 5, 6, 9]).subarray(1, 4);
  assert.deepEqual(player.registerTheme(view.buffer.slice(1, 4), { digest: "ab12", allowDowngrade: true, allowPublisherChange: true }), refused);
  assert.deepEqual(player.registerTheme(new DataView(view.buffer, 1, 3)), refused);
  assert.deepEqual(module.registrations, [
    { structSize: 24, flags: 0, bundle: [1, 2, 3], digest: null },
    { structSize: 24, flags: 3, bundle: [4, 5, 6], digest: "ab12" },
    { structSize: 24, flags: 0, bundle: [4, 5, 6], digest: null }
  ]);
  assert.deepEqual(player.getThemeReport(), refused);
  assert.equal(module.allocations.size, allocated);
  assert.throws(() => player.registerTheme("bundle"), TypeError);
  player.dispose();
});

test("the design guide sample selects the theme it registered and stops at a refusal", () => {
  const accepted = { operation: "registration", registered: true, version: "1.0.0", applied: false, id: "com.example.theme.dusk", diagnostics: [] };
  const refused = { ...accepted, registered: false, id: "" };
  const module = themeModule([
    { status: 0, registered: false, report: JSON.stringify(refused) },
    { status: 0, registered: true, report: JSON.stringify(accepted) }
  ]);
  const player = LuxPlayer.create(module);
  const chosen = [];
  player.setSetting = (key, value) => {
    chosen.push([key, value]);
    module.report = JSON.stringify({ operation: "selection", applied: true, id: value, diagnostics: [] });
  };
  assert.deepEqual(useTheme(player, new Uint8Array([1])), refused);
  assert.deepEqual(chosen, []);
  assert.deepEqual(useTheme(player, new Uint8Array([2])), { operation: "selection", applied: true, id: accepted.id, diagnostics: [] });
  assert.deepEqual(chosen, [["ui.theme.id", accepted.id]]);
  player.dispose();
});

test("a build that cannot register themes says why or reports the status", () => {
  const unavailable = { operation: "registration", registered: false, version: "", applied: false, id: "", diagnostics: [{ severity: "error", rule: "theme.registry.unavailable", file: "", member: "", message: "this build has no runtime theme loader" }] };
  const module = themeModule([
    { status: 3, registered: false, report: JSON.stringify(unavailable) },
    { status: 1, registered: false, report: "" },
    { status: 3, registered: false, report: "" }
  ]);
  const player = LuxPlayer.create(module);
  assert.deepEqual(player.registerTheme(new Uint8Array([1])), unavailable);
  assert.throws(() => player.registerTheme(new Uint8Array([1])), { status: 1 });
  module.reportStatus = 3;
  assert.equal(player.getThemeReport(), null);
  assert.throws(() => player.registerTheme(new Uint8Array([1])), { status: 3 });
  module.reportStatus = 2;
  assert.throws(() => player.getThemeReport(), { status: 2 });
  player.dispose();
  const older = createSettingsModule();
  const bare = LuxPlayer.create(older);
  assert.equal(bare.getThemeReport(), null);
  assert.throws(() => bare.registerTheme(new Uint8Array([1])), { status: 3 });
  bare.dispose();
});
