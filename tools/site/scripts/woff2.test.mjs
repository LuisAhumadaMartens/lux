import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { brotliCompressSync, brotliDecompressSync, gzipSync } from "node:zlib";

import { encodeWoff2, knownTags } from "./woff2.mjs";

const font = readFileSync(new URL("../public/fonts/open-sans/OpenSans.ttf", import.meta.url));

function sfntTables(data) {
  return new Map(Array.from({ length: data.readUInt16BE(4) }, (_, index) => {
    const entry = 12 + index * 16;
    const offset = data.readUInt32BE(entry + 8);
    return [data.toString("latin1", entry, entry + 4), data.subarray(offset, offset + data.readUInt32BE(entry + 12))];
  }));
}

function decode(woff) {
  let position = 48;
  const length = () => {
    let value = 0;
    let byte;
    do {
      byte = woff[position++];
      value = value * 128 + (byte & 0x7f);
    } while (byte & 0x80);
    return value;
  };
  const entries = Array.from({ length: woff.readUInt16BE(12) }, () => {
    const flags = woff[position++];
    let tag = knownTags[flags & 63];
    if ((flags & 63) === 63) {
      tag = woff.toString("latin1", position, position + 4);
      position += 4;
    }
    return { tag, transform: flags >> 6, length: length() };
  });
  const stream = brotliDecompressSync(woff.subarray(position, position + woff.readUInt32BE(20)));
  let offset = 0;
  const tables = entries.map((entry) => {
    const data = stream.subarray(offset, offset + entry.length);
    offset += entry.length;
    return { ...entry, data };
  });
  assert.equal(offset, stream.length);
  return tables;
}

test("writes a WOFF2 header that describes the file", () => {
  const woff = encodeWoff2(font);
  assert.equal(woff.toString("latin1", 0, 4), "wOF2");
  assert.equal(woff.readUInt32BE(4), font.readUInt32BE(0));
  assert.equal(woff.readUInt32BE(8), woff.length);
  assert.equal(woff.length % 4, 0);
});

test("keeps every table but the signature byte for byte", () => {
  const originals = sfntTables(font);
  const tables = decode(encodeWoff2(font));
  assert.deepEqual(tables.map(({ tag }) => tag).toSorted(), [...originals.keys()].filter((tag) => tag !== "DSIG").toSorted());
  for (const { tag, data, transform } of tables) {
    assert.equal(transform, tag === "glyf" || tag === "loca" ? 3 : 0, tag);
    const expected = Buffer.from(originals.get(tag));
    if (tag === "head") expected.writeUInt16BE(expected.readUInt16BE(16) | 0x0800, 16);
    assert.ok(data.equals(expected), tag);
  }
  assert.equal(tables.findIndex(({ tag }) => tag === "loca"), tables.findIndex(({ tag }) => tag === "glyf") + 1);
});

test("leaves the source font unchanged and is deterministic", () => {
  const before = Buffer.from(font);
  assert.ok(encodeWoff2(font).equals(encodeWoff2(font)));
  assert.ok(font.equals(before));
});

test("is smaller than the gzip transfer of the source font", () => {
  assert.ok(encodeWoff2(font).length < gzipSync(font, { level: 9 }).length * 0.9);
});

test("rejects data that is not a font or is truncated", () => {
  assert.throws(() => encodeWoff2(brotliCompressSync(font)), /Not a TrueType/);
  assert.throws(() => encodeWoff2(Buffer.alloc(4)), /Not a TrueType/);
  assert.throws(() => encodeWoff2(font.subarray(0, font.length / 2)), /past the end/);
});
