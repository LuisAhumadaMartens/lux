import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import test from "node:test";
import { demoMedia, repositoryRoot } from "../demo/build.mjs";
import { homeSource, requiresManagedMediaSource } from "../public/demo/home-source.mjs";

const base = "https://lux.cat/demo/home.mjs";

class MediaSource {}
class ManagedMediaSource {}

test("browsers with Media Source Extensions keep the WebCodecs clip", () => {
  assert.deepEqual(homeSource(base, { MediaSource, ManagedMediaSource }), {
    url: "https://lux.cat/demo/media/hero/hero.webm",
    outputPath: "webcodecs",
  });
  assert.equal(homeSource(base, { MediaSource }).outputPath, "webcodecs");
});

test("browsers with only ManagedMediaSource get fragmented MP4 over HLS", () => {
  assert.equal(requiresManagedMediaSource({ ManagedMediaSource }), true);
  assert.deepEqual(homeSource(base, { ManagedMediaSource }), {
    url: "https://lux.cat/demo/media/hero/index.m3u8",
    outputPath: null,
  });
});

test("browsers with neither keep the WebCodecs clip", () => {
  assert.equal(requiresManagedMediaSource({}), false);
  assert.equal(homeSource(base, {}).outputPath, "webcodecs");
});

const shipped = new Map(demoMedia.map(({ source, name }) => [`media/${name}`, resolve(repositoryRoot, source)]));

function shippedFile(url) {
  const path = url.slice(new URL(".", base).href.length);
  assert.ok(shipped.has(path), `the demo build ships ${path}`);
  return readFileSync(shipped.get(path));
}

test("the WebCodecs clip is VP8 and Opus, so that WebKit can decode its sound", () => {
  const clip = shippedFile(homeSource(base, { MediaSource }).url).toString("latin1");
  assert.match(clip, /V_VP8/);
  assert.match(clip, /A_OPUS/);
  assert.doesNotMatch(clip, /A_VORBIS/);
});

test("the HLS clip is H.264 and AAC, and the demo build ships every file it names", () => {
  const playlistUrl = homeSource(base, { ManagedMediaSource }).url;
  const playlist = shippedFile(playlistUrl).toString("utf8");
  const initialisation = /^#EXT-X-MAP:URI="([^"]+)"$/m.exec(playlist);
  assert.ok(initialisation, "the playlist names an initialisation segment");
  const init = shippedFile(new URL(initialisation[1], playlistUrl).href).toString("latin1");
  assert.match(init, /avc1/);
  assert.match(init, /mp4a/);
  const segments = playlist.split("\n").filter((line) => line !== "" && !line.startsWith("#"));
  assert.ok(segments.length > 0, "the playlist names media segments");
  for (const segment of segments) {
    assert.ok(shippedFile(new URL(segment, playlistUrl).href).length > 0);
  }
  assert.match(playlist, /^#EXT-X-ENDLIST$/m);
});
