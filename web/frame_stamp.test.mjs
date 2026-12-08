import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import {
  frameStampMaxFrame,
  frameStampMaxStream,
  readFrameStamp,
  readQuarterStamp,
  unpackFrameStamp,
} from "./frame_stamp.mjs";

const fixtures = fileURLToPath(new URL("../test/fixtures/web/stamped/", import.meta.url));

function manifest() {
  return readFileSync(`${fixtures}manifest.txt`, "utf8")
    .trim()
    .split("\n")
    .map((line) => {
      const [file, size, word] = line.split(" ");
      const [width, height] = size.split("x").map(Number);
      return { file, width, height, word: word === "none" ? null : Number(word) };
    });
}

function drawn(word, width, height, stride = width) {
  const bytes = new Uint8Array(stride * height).fill(128);
  const cells = 64;
  for (let index = 0; index < cells; index += 1) {
    const light = index < 32 ? (word >>> (31 - index)) & 1 : 1 - ((word >>> (63 - index)) & 1);
    const left = Math.floor(((index % 8) * width) / 16);
    const right = Math.floor((((index % 8) + 1) * width) / 16);
    const top = Math.floor((Math.floor(index / 8) * height) / 16);
    const bottom = Math.floor(((Math.floor(index / 8) + 1) * height) / 16);
    for (let y = top; y < bottom; y += 1) {
      bytes.fill(light ? 235 : 16, y * stride + left, y * stride + right);
    }
  }
  return bytes;
}

test("reads every frame of the exported clip as the generator stamped it", () => {
  const entries = manifest();
  assert.ok(entries.length >= 7);
  for (const entry of entries) {
    const bytes = new Uint8Array(readFileSync(`${fixtures}${entry.file}`));
    const word = readFrameStamp({ bytes, width: entry.width, height: entry.height });
    assert.equal(word, entry.word, entry.file);
  }
});

test("the exported set holds a half-size frame and a frame without a stamp", () => {
  const entries = manifest();
  assert.ok(entries.some((entry) => entry.file.startsWith("half_") && entry.word !== null));
  assert.ok(entries.some((entry) => entry.word === null));
});

test("reads back what was drawn at every size from 64 by 64, with padded rows", () => {
  const word = (0x80000000 | (5 << 24) | 123456) >>> 0;
  for (const [width, height, padding] of [
    [64, 64, 0],
    [65, 67, 3],
    [128, 72, 16],
    [321, 181, 5],
    [1920, 1080, 64],
  ]) {
    const stride = width + padding;
    const bytes = drawn(word, width, height, stride);
    assert.equal(readFrameStamp({ bytes, width, height, stride }), word, `${width}x${height}`);
  }
});

test("reads ten-bit frames in both layouts", () => {
  const word = (0x80000000 | (1 << 24) | 77) >>> 0;
  const eight = drawn(word, 64, 64);
  const wide = (shift) => {
    const bytes = new Uint8Array(64 * 64 * 2);
    eight.forEach((value, index) => {
      const sample = value << shift;
      bytes[index * 2] = sample & 0xff;
      bytes[index * 2 + 1] = sample >> 8;
    });
    return bytes;
  };
  assert.equal(readFrameStamp({ bytes: wide(2), width: 64, height: 64, bytesPerSample: 2, shift: 2 }), word);
  assert.equal(readFrameStamp({ bytes: wide(8), width: 64, height: 64, bytesPerSample: 2, shift: 8 }), word);
});

test("reads a picture without a stamp, a covered cell and a missing marker as none", () => {
  const word = (0x80000000 | 9) >>> 0;
  assert.equal(readFrameStamp({ bytes: new Uint8Array(64 * 64).fill(128), width: 64, height: 64 }), null);
  const covered = drawn(word, 64, 64);
  for (let y = 0; y < 4; y += 1) {
    covered.fill(20, y * 64, y * 64 + 4);
  }
  assert.equal(readFrameStamp({ bytes: covered, width: 64, height: 64 }), null);
  assert.equal(readFrameStamp({ bytes: drawn(9, 64, 64), width: 64, height: 64 }), null);
});

test("refuses geometry it cannot read", () => {
  const bytes = new Uint8Array(64 * 64);
  assert.equal(readFrameStamp({ bytes, width: 63, height: 64 }), null);
  assert.equal(readFrameStamp({ bytes, width: 64, height: 63 }), null);
  assert.equal(readFrameStamp({ bytes, width: 64, height: 64, stride: 63 }), null);
  assert.equal(readFrameStamp({ bytes: bytes.subarray(0, 64 * 31 + 63), width: 64, height: 64 }), null);
  assert.equal(readFrameStamp({ bytes, width: 64, height: 64, bytesPerSample: 3 }), null);
  assert.equal(readFrameStamp({ bytes, width: 64, height: 64, shift: 9 }), null);
});

test("reads the quarter that a canvas holds as the whole picture reads it", () => {
  const word = (0x80000000 | (63 << 24) | frameStampMaxFrame) >>> 0;
  const picture = drawn(word, 256, 256);
  const quarter = new Uint8Array(128 * 128);
  for (let y = 0; y < 128; y += 1) {
    quarter.set(picture.subarray(y * 256, y * 256 + 128), y * 128);
  }
  assert.equal(readQuarterStamp({ bytes: quarter, size: 128 }), word);
  assert.equal(readFrameStamp({ bytes: picture, width: 256, height: 256 }), word);
  assert.equal(readQuarterStamp({ bytes: new Uint8Array(128 * 128).fill(90), size: 128 }), null);
  assert.equal(readQuarterStamp({ bytes: new Uint8Array(4), size: 128 }), null);
});

test("unpacks the stream and the frame of a word and refuses anything else", () => {
  assert.deepEqual(unpackFrameStamp(0x83000019), { stream: 3, frame: 25 });
  assert.deepEqual(unpackFrameStamp(0x80000000), { stream: 0, frame: 0 });
  assert.deepEqual(unpackFrameStamp(0xbfffffff), {
    stream: frameStampMaxStream,
    frame: frameStampMaxFrame,
  });
  assert.equal(unpackFrameStamp(0x03000019), null);
  assert.equal(unpackFrameStamp(-1), null);
  assert.equal(unpackFrameStamp(2 ** 32), null);
  assert.equal(unpackFrameStamp(1.5), null);
});
