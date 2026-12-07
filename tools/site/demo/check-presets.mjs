import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { resolve } from "node:path";
import { validatePresets } from "./presets.mjs";

export const probeBytes = 4096;

function sniff(kind, bytes) {
  const text = new TextDecoder("utf-8", { fatal: false }).decode(bytes);
  if (kind === "hls") {
    return text.replace(/^﻿/, "").startsWith("#EXTM3U") ? null : "the body is not an HLS playlist";
  }
  if (kind === "dash") {
    return text.includes("<MPD") ? null : "the body is not a DASH manifest";
  }
  const isMp4 = bytes.length >= 8 && String.fromCharCode(...bytes.slice(4, 8)) === "ftyp";
  const isWebm = bytes.length >= 4 && bytes[0] === 0x1a && bytes[1] === 0x45 && bytes[2] === 0xdf && bytes[3] === 0xa3;
  return isMp4 || isWebm ? null : "the body starts with neither an MP4 file type box nor a WebM header";
}

async function readPrefix(response, limit) {
  const reader = response.body.getReader();
  const chunks = [];
  let length = 0;
  while (length < limit) {
    const { done, value } = await reader.read();
    if (done) {
      break;
    }
    chunks.push(value);
    length += value.length;
  }
  await reader.cancel().catch(() => {});
  const bytes = new Uint8Array(Math.min(length, limit));
  let offset = 0;
  for (const chunk of chunks) {
    const take = Math.min(chunk.length, bytes.length - offset);
    bytes.set(chunk.subarray(0, take), offset);
    offset += take;
  }
  return bytes;
}

export async function checkPreset(preset, { fetchFunction = fetch, origin = "https://lux.cat", timeoutMs = 20000 } = {}) {
  const problems = [];
  try {
    const response = await fetchFunction(preset.url, {
      method: "GET",
      headers: { Range: `bytes=0-${probeBytes - 1}`, Origin: origin },
      redirect: "follow",
      signal: AbortSignal.timeout(timeoutMs),
    });
    if (response.status !== 200 && response.status !== 206) {
      problems.push(`the server answered ${response.status}`);
      await response.body?.cancel().catch(() => {});
    } else {
      const allowed = response.headers.get("access-control-allow-origin");
      if (allowed !== "*" && allowed !== origin) {
        problems.push(`Access-Control-Allow-Origin is ${allowed === null ? "missing" : allowed}`);
      }
      const problem = sniff(preset.kind, await readPrefix(response, probeBytes));
      if (problem !== null) {
        problems.push(problem);
      }
    }
  } catch (error) {
    problems.push(`the request failed: ${error?.cause?.code ?? error?.message ?? error}`);
  }
  return { id: preset.id, ok: problems.length === 0, problems };
}

export async function checkPresets(presets, options) {
  const faults = validatePresets(presets);
  if (faults.length > 0) {
    return faults.map((fault) => ({ id: "presets.json", ok: false, problems: [fault] }));
  }
  return Promise.all(presets.map((preset) => checkPreset(preset, options)));
}

async function main() {
  const file = resolve(fileURLToPath(new URL(".", import.meta.url)), "presets.json");
  const results = await checkPresets(JSON.parse(readFileSync(file, "utf8")));
  for (const result of results) {
    console.log(`${result.ok ? "ok" : "FAIL"} ${result.id}${result.problems.length > 0 ? `: ${result.problems.join("; ")}` : ""}`);
  }
  if (results.some((result) => !result.ok)) {
    process.exitCode = 1;
  }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await main();
}
