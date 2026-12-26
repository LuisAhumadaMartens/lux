import assert from "node:assert/strict";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { createServer } from "node:http";
import { after, before, test } from "node:test";

import { buildDemo, collectSdkFiles, demoFiles, demoMedia, engineFiles, importSpecifiers, repositoryRoot, themeCatalogue } from "../demo/build.mjs";
import { checkPreset, checkPresets, probeAddress } from "../demo/check-presets.mjs";
import { contextOptions, profiles } from "../demo/profiles.mjs";
import { findPreset, presetKinds, presetOutputPaths, validatePresets } from "../demo/presets.mjs";
import {
  maximumSourceLength,
  parseSourceUrl,
  parseSubtitleUrl,
  permalinkFor,
  readSelection,
  sourceKind,
  subtitleLabel,
} from "../demo/state.mjs";

const demoRoot = resolve(repositoryRoot, "tools/site/demo");
const presets = JSON.parse(readFileSync(join(demoRoot, "presets.json"), "utf8"));
const indexHtml = readFileSync(join(demoRoot, "index.html"), "utf8");
const importMap = JSON.parse(/<script type="importmap">([\s\S]*?)<\/script>/.exec(indexHtml)[1]).imports;

function scratch() {
  return mkdtempSync(join(tmpdir(), "lux-demo-test-"));
}

const importsOf = importSpecifiers;
const sdkFiles = collectSdkFiles();

test("parseSourceUrl accepts http and https addresses and normalises them", () => {
  assert.deepEqual(parseSourceUrl("  https://example.com/a b.m3u8 "), { ok: true, url: "https://example.com/a%20b.m3u8" });
  assert.equal(parseSourceUrl("http://example.com/x.mpd").ok, true);
});

test("parseSourceUrl names the reason for each rejection", () => {
  assert.equal(parseSourceUrl("").reason, "empty");
  assert.equal(parseSourceUrl("   ").reason, "empty");
  assert.equal(parseSourceUrl(undefined).reason, "empty");
  assert.equal(parseSourceUrl("example.com/a.mp4").reason, "invalid");
  assert.equal(parseSourceUrl("file:///etc/passwd").reason, "scheme");
  assert.equal(parseSourceUrl("javascript:alert(1)").reason, "scheme");
  assert.equal(parseSourceUrl("https://user:secret@example.com/a.mp4").reason, "credentials");
  assert.equal(parseSourceUrl(`https://example.com/${"a".repeat(maximumSourceLength)}`).reason, "too_long");
});

test("sourceKind recognises playlists and manifests by their path", () => {
  assert.equal(sourceKind("https://a.example/master.m3u8?token=1"), "hls");
  assert.equal(sourceKind("https://a.example/video.ism/.m3u8"), "hls");
  assert.equal(sourceKind("https://a.example/Stream.MPD"), "dash");
  assert.equal(sourceKind("https://a.example/video.ism/.mpd"), "dash");
  assert.equal(sourceKind("https://a.example/clip.mp4"), "progressive");
  assert.equal(sourceKind("not a url"), "unknown");
});

test("permalinks carry the preset or the source and drop everything else", () => {
  const base = "https://lux.cat/demo/?src=old&preset=x&extra=1#set.abr.enabled=false";
  assert.equal(permalinkFor(base, { preset: "flower-progressive", src: null }), "https://lux.cat/demo/?preset=flower-progressive");
  assert.equal(
    permalinkFor(base, { preset: null, src: "https://a.example/a.m3u8?x=1&y=2" }),
    "https://lux.cat/demo/?src=https%3A%2F%2Fa.example%2Fa.m3u8%3Fx%3D1%26y%3D2",
  );
  assert.equal(permalinkFor(base, { preset: null, src: null }), "https://lux.cat/demo/");
});

test("readSelection round-trips a permalink", () => {
  const href = permalinkFor("https://lux.cat/demo/", { preset: null, src: "https://a.example/a.m3u8?x=1&y=2" });
  assert.deepEqual(readSelection(new URL(href).search), { preset: null, src: "https://a.example/a.m3u8?x=1&y=2", sub: null });
  assert.deepEqual(readSelection(""), { preset: null, src: null, sub: null });
  assert.deepEqual(readSelection("?preset=a"), { preset: "a", src: null, sub: null });
});

test("a subtitle address travels in the permalink next to a preset or a source", () => {
  const base = "https://lux.cat/demo/?sub=old#set.abr.enabled=false";
  const sub = "https://a.example/subs/en.vtt?token=1&x=2";
  assert.equal(
    permalinkFor(base, { preset: null, src: "https://a.example/a.mp4", sub }),
    "https://lux.cat/demo/?src=https%3A%2F%2Fa.example%2Fa.mp4&sub=https%3A%2F%2Fa.example%2Fsubs%2Fen.vtt%3Ftoken%3D1%26x%3D2",
  );
  assert.equal(permalinkFor(base, { preset: null, src: null, sub: null }), "https://lux.cat/demo/");
  const href = permalinkFor(base, { preset: "flower-progressive", src: null, sub });
  assert.deepEqual(readSelection(new URL(href).search), { preset: "flower-progressive", src: null, sub });
});

test("subtitle addresses are optional but follow the same rules as stream addresses", () => {
  assert.deepEqual(parseSubtitleUrl(""), { ok: true, url: null });
  assert.deepEqual(parseSubtitleUrl("   "), { ok: true, url: null });
  assert.deepEqual(parseSubtitleUrl(null), { ok: true, url: null });
  assert.deepEqual(parseSubtitleUrl(" https://a.example/en.srt "), { ok: true, url: "https://a.example/en.srt" });
  assert.equal(parseSubtitleUrl("ftp://a.example/en.srt").reason, "scheme");
  assert.equal(parseSubtitleUrl("a.example/en.srt").reason, "invalid");
  assert.equal(parseSubtitleUrl("https://user:secret@a.example/en.srt").reason, "credentials");
  assert.equal(parseSubtitleUrl(`https://a.example/${"x".repeat(maximumSourceLength)}`).reason, "too_long");
});

test("a subtitle track is labelled with its file name", () => {
  assert.equal(subtitleLabel("https://a.example/subs/English%20(SDH).vtt?x=1"), "English (SDH).vtt");
  assert.equal(subtitleLabel("https://a.example/subs/%E0%A4%A.vtt"), "%E0%A4%A.vtt");
  assert.equal(subtitleLabel("https://a.example/"), "Subtitles");
  assert.equal(subtitleLabel("not a url"), "Subtitles");
});

test("the shipped presets are valid and each records its source and terms", () => {
  assert.deepEqual(validatePresets(presets), []);
  for (const kind of presetKinds) {
    assert.ok(presets.some((preset) => preset.kind === kind), `a ${kind} preset exists`);
  }
  for (const preset of presets) {
    assert.equal(sourceKind(new URL(preset.url, "https://lux.cat/demo/").href), preset.kind, preset.id);
  }
  assert.equal(findPreset(presets, presets[0].id), presets[0]);
  assert.equal(findPreset(presets, "missing"), null);
});

test("a preset may name the output path it plays through, and only a known one", () => {
  assert.deepEqual(presetOutputPaths, ["mse", "webcodecs"]);
  const webcodecs = presets.find((preset) => preset.outputPath === "webcodecs");
  assert.ok(webcodecs, "a preset plays on the WebCodecs path");
  assert.equal(new URL(webcodecs.url).pathname, "/demo/media/vp8-vorbis.webm");
  assert.ok(demoMedia.some(({ name }) => webcodecs.url.endsWith(`/${name}`)));
  assert.deepEqual(validatePresets([{ ...presets[0], outputPath: "mse" }, { ...presets[1], outputPath: "webcodecs" }]), []);
  assert.deepEqual(validatePresets([{ ...presets[0], outputPath: "auto" }]), [
    "preset 0 has the unknown output path auto",
  ]);
});

test("validatePresets reports every kind of fault", () => {
  assert.deepEqual(validatePresets([]), ["the preset list must be a non-empty array"]);
  assert.deepEqual(validatePresets({}), ["the preset list must be a non-empty array"]);
  const problems = validatePresets([
    null,
    { id: "Bad Id", title: " ", kind: "rtmp", url: "http://a.example/x", source: "nope", terms: "" },
    { ...presets[0] },
    { ...presets[0] },
  ]);
  assert.deepEqual(problems, [
    "preset 0 must be an object",
    "preset 1 needs a kebab-case id",
    "preset 1 needs a title",
    "preset 1 has the unknown kind rtmp",
    "preset 1 needs an https url",
    "preset 1 needs an https source",
    "preset 1 needs its terms",
    `preset 3 repeats the id ${presets[0].id}`,
  ]);
});

test("the demo imports only the lux package and its own modules", () => {
  const allowed = new Set(Object.keys(importMap));
  for (const file of demoFiles.filter((name) => name.endsWith(".mjs"))) {
    const source = readFileSync(join(demoRoot, file), "utf8");
    for (const specifier of importsOf(source)) {
      if (specifier.startsWith("./")) {
        assert.ok(demoFiles.includes(specifier.slice(2)), `${file} imports its own module ${specifier}`);
      } else {
        assert.ok(allowed.has(specifier), `${file} imports ${specifier}, which is not a public lux export`);
      }
    }
  }
});

test("the import lint rejects internal modules, node built-ins and repository paths", () => {
  const allowed = new Set(Object.keys(importMap));
  const bad = [
    'import x from "../../../web/lux.mjs";',
    'import x from "lux/internal";',
    'import { readFileSync } from "node:fs";',
    'const m = await import("/web/lux.mjs");',
    'import "../../web/fetch_transport.mjs";',
  ];
  for (const source of bad) {
    const specifiers = importsOf(source);
    assert.equal(specifiers.length, 1, source);
    assert.ok(!specifiers[0].startsWith("./") && !allowed.has(specifiers[0]), source);
  }
});

test("the import map points at SDK files that the build copies", () => {
  for (const [name, target] of Object.entries(importMap)) {
    assert.ok(target.startsWith("./lux/"), `${name} resolves inside the packaged SDK`);
    assert.ok(sdkFiles.includes(target.slice("./lux/".length)), `${name} -> ${target} is in the SDK file list`);
  }
});

test("the build copies the demo, the SDK and the tokens, and every relative import resolves", () => {
  const output = scratch();
  try {
    const target = join(output, "demo");
    const result = buildDemo({ output: target });
    assert.equal(result.withEngine, false);
    for (const file of demoFiles) {
      assert.ok(existsSync(join(target, file)), file);
    }
    const html = readFileSync(join(target, "index.html"), "utf8");
    for (const [, href] of html.matchAll(/<link rel="manifest" href="([^"]+)"/g)) {
      assert.ok(existsSync(resolve(target, href)), `manifest ${href} is packaged`);
    }
    assert.ok(existsSync(join(target, "design-tokens.css")));
    for (const { source, name } of demoMedia) {
      assert.deepEqual(readFileSync(join(target, "media", name)), readFileSync(join(repositoryRoot, source)), name);
    }
    assert.ok(readdirSync(join(target, "lux/generated/icons")).includes("play.svg"));
    assert.ok(!existsSync(join(target, "engine")));
    const queue = [...demoFiles, ...sdkFiles.map((file) => `lux/${file}`)].filter((file) => file.endsWith(".mjs"));
    for (const file of queue) {
      const source = readFileSync(join(target, file), "utf8");
      for (const specifier of importsOf(source).filter((value) => value.startsWith("."))) {
        assert.ok(existsSync(resolve(target, dirname(file), specifier)), `${file} imports ${specifier}`);
      }
    }
    for (const file of sdkFiles) {
      assert.ok(existsSync(join(target, "lux", file)), `lux/${file} is copied`);
    }
  } finally {
    rmSync(output, { recursive: true, force: true });
  }
});

function fixtureRoot(files) {
  const root = scratch();
  mkdirSync(join(root, "tools/site/demo"), { recursive: true });
  writeFileSync(join(root, "tools/site/demo/index.html"), indexHtml);
  for (const [name, source] of Object.entries(files)) {
    mkdirSync(dirname(join(root, "web", name)), { recursive: true });
    writeFileSync(join(root, "web", name), source);
  }
  return root;
}

const fixtureEntries = {
  "lux.mjs": "export const lux = 1;\n",
  "fetch_transport.mjs": "export const a = 1;\n",
  "output_selection.mjs": "export const b = 1;\n",
  "settings_panel.mjs": "export const c = 1;\n",
  "wasm-loader.mjs": "export const d = 1;\n",
};

test("collectSdkFiles follows imports, re-exports and module-relative assets", () => {
  const root = fixtureRoot({
    ...fixtureEntries,
    "lux_player_element.mjs": [
      'import { one } from "./one.mjs";',
      'import {',
      '  two,',
      '} from "./nested/two.mjs";',
      'export * from "./reexported.mjs";',
      'import "./effect.mjs";',
      'const lazy = () => import("./lazy.mjs");',
      'import { external } from "lux";',
      'const worklet = new URL("./worklet.mjs", import.meta.url);',
      "",
    ].join("\n"),
    "one.mjs": 'import { shared } from "./nested/shared.mjs";\n',
    "nested/two.mjs": 'export { shared } from "./shared.mjs";\nimport "../up.mjs";\n',
    "nested/shared.mjs": "export const shared = 1;\n",
    "up.mjs": "export const up = 1;\n",
    "reexported.mjs": "export const r = 1;\n",
    "effect.mjs": "export const e = 1;\n",
    "lazy.mjs": "export const l = 1;\n",
    "worklet.mjs": "export const processor = 1;\n",
    "unrelated.mjs": "export const u = 1;\n",
  });
  try {
    assert.deepEqual(collectSdkFiles(root), [
      "effect.mjs",
      "fetch_transport.mjs",
      "lazy.mjs",
      "lux.mjs",
      "lux_player_element.mjs",
      "nested/shared.mjs",
      "nested/two.mjs",
      "one.mjs",
      "output_selection.mjs",
      "reexported.mjs",
      "settings_panel.mjs",
      "up.mjs",
      "wasm-loader.mjs",
      "worklet.mjs",
    ]);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test("collectSdkFiles fails when a module imported by the player element is missing", () => {
  const root = fixtureRoot({
    ...fixtureEntries,
    "lux_player_element.mjs": 'import { LuxCaptions } from "./lux_captions.mjs";\n',
  });
  try {
    assert.throws(() => collectSdkFiles(root), /The SDK module lux_captions.mjs does not exist under web\//);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test("collectSdkFiles refuses an import that leaves web/", () => {
  const root = fixtureRoot({
    ...fixtureEntries,
    "lux_player_element.mjs": 'import "../outside.mjs";\n',
  });
  try {
    writeFileSync(join(root, "outside.mjs"), "export const o = 1;\n");
    assert.throws(() => collectSdkFiles(root), /does not exist under web\//);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test("the theme switcher offers every official theme in index order", () => {
  const index = JSON.parse(readFileSync(join(repositoryRoot, "themes/index.json"), "utf8"));
  const catalogue = themeCatalogue();
  assert.deepEqual(catalogue.map(({ id }) => id), index.themes.map(({ id }) => id));
  assert.ok(catalogue.every(({ name }) => typeof name === "string" && name !== ""));
});

test("the build copies every module a new SDK import reaches", () => {
  const root = fixtureRoot({
    ...fixtureEntries,
    "lux_player_element.mjs": 'import "./fresh.mjs";\n',
    "fresh.mjs": "export const f = 1;\n",
  });
  const output = scratch();
  try {
    for (const file of demoFiles.filter((name) => name !== "index.html")) {
      writeFileSync(join(root, "tools/site/demo", file), file);
    }
    mkdirSync(join(root, "antumbra/generated"), { recursive: true });
    writeFileSync(join(root, "antumbra/generated/design-tokens.css"), "");
    mkdirSync(join(root, "web/generated/icons"), { recursive: true });
    for (const { source } of demoMedia) {
      mkdirSync(join(root, source, ".."), { recursive: true });
      writeFileSync(join(root, source), "media");
    }
    mkdirSync(join(root, "themes/plain"), { recursive: true });
    writeFileSync(join(root, "themes/index.json"), JSON.stringify({ themes: [{ id: "example.plain", path: "plain" }] }));
    writeFileSync(join(root, "themes/plain/theme.json"), JSON.stringify({ name: "Plain" }));
    buildDemo({ output: join(output, "demo"), root });
    assert.deepEqual(JSON.parse(readFileSync(join(output, "demo/themes.json"), "utf8")), [
      { id: "example.plain", name: "Plain" },
    ]);
    assert.ok(existsSync(join(output, "demo/lux/fresh.mjs")));
    assert.ok(!existsSync(join(output, "demo/lux/unrelated.mjs")));
  } finally {
    rmSync(root, { recursive: true, force: true });
    rmSync(output, { recursive: true, force: true });
  }
});

test("the build refuses a non-empty output and a missing engine file", () => {
  const output = scratch();
  try {
    writeFileSync(join(output, "stale.txt"), "stale");
    assert.throws(() => buildDemo({ output }), /must be empty or absent/);
    const engine = scratch();
    try {
      assert.throws(() => buildDemo({ output: join(output, "next"), engine }), /has no lux_web_bindings.mjs/);
    } finally {
      rmSync(engine, { recursive: true, force: true });
    }
  } finally {
    rmSync(output, { recursive: true, force: true });
  }
});

test("the build copies an engine and its optional source map under engine/", () => {
  const output = scratch();
  const engine = scratch();
  try {
    for (const file of engineFiles) {
      writeFileSync(join(engine, file), file);
    }
    const map = "lux_web_bindings.wasm.map";
    const mapContent = JSON.stringify({ version: 3, sources: ["lux://source/web/bindings_entry.cc"] });
    writeFileSync(join(engine, map), mapContent);
    const result = buildDemo({ output: join(output, "demo"), engine });
    assert.equal(result.withEngine, true);
    for (const file of engineFiles) {
      assert.ok(statSync(join(output, "demo/engine", file)).isFile(), file);
    }
    assert.equal(readFileSync(join(output, "demo/engine", map), "utf8"), mapContent);
  } finally {
    rmSync(output, { recursive: true, force: true });
    rmSync(engine, { recursive: true, force: true });
  }
});

const webmHead = Buffer.concat([Buffer.from([0x1a, 0x45, 0xdf, 0xa3]), Buffer.alloc(16)]);
const mp4Head = Buffer.concat([Buffer.from([0, 0, 0, 24]), Buffer.from("ftypisom"), Buffer.alloc(16)]);
const routes = new Map([
  ["/ok.m3u8", { type: "application/x-mpegURL", body: "#EXTM3U\n#EXT-X-VERSION:7\n", status: 200 }],
  ["/bom.m3u8", { type: "application/x-mpegURL", body: "\uFEFF#EXTM3U\n", status: 200 }],
  ["/ok.mpd", { type: "application/dash+xml", body: '<?xml version="1.0"?><MPD xmlns="urn:mpeg:dash:schema:mpd:2011"/>', status: 200 }],
  ["/ok.mp4", { type: "video/mp4", body: mp4Head, status: 206 }],
  ["/ok.webm", { type: "video/webm", body: webmHead, status: 206 }],
  ["/html.m3u8", { type: "text/html", body: "<html>blocked</html>", status: 200 }],
  ["/html.mpd", { type: "text/html", body: "<html>blocked</html>", status: 200 }],
  ["/text.mp4", { type: "video/mp4", body: "plain text, no box", status: 200 }],
  ["/gone.m3u8", { type: "text/plain", body: "gone", status: 404 }],
  ["/nocors.m3u8", { type: "application/x-mpegURL", body: "#EXTM3U\n", status: 200, cors: null }],
  ["/other.m3u8", { type: "application/x-mpegURL", body: "#EXTM3U\n", status: 200, cors: "https://example.org" }],
  ["/exact.m3u8", { type: "application/x-mpegURL", body: "#EXTM3U\n", status: 200, cors: "https://lux.cat" }],
]);
let probeServer;
let probeOrigin;
const seen = [];

before(async () => {
  probeServer = createServer((request, response) => {
    seen.push({ url: request.url, range: request.headers.range, origin: request.headers.origin });
    const route = routes.get(request.url);
    if (request.url === "/redirect.m3u8") {
      response.writeHead(302, { location: "/ok.m3u8", "access-control-allow-origin": "*" }).end();
      return;
    }
    if (request.url === "/hang.m3u8") {
      return;
    }
    if (!route) {
      response.writeHead(404).end();
      return;
    }
    const headers = { "content-type": route.type };
    if (route.cors !== null) {
      headers["access-control-allow-origin"] = route.cors ?? "*";
    }
    response.writeHead(route.status, headers).end(route.body);
  });
  await new Promise((resolveListen) => probeServer.listen(0, "127.0.0.1", resolveListen));
  probeOrigin = `http://127.0.0.1:${probeServer.address().port}`;
});

after(async () => {
  probeServer.closeAllConnections();
  await new Promise((resolveClose) => probeServer.close(resolveClose));
});

const preset = (path, kind) => ({ id: "probe", title: "Probe", kind, url: `${probeOrigin}${path}`, source: "https://example.com/", terms: "test" });

test("checkPreset accepts a reachable stream of each kind and sends a range and an origin", async () => {
  for (const [path, kind] of [["/ok.m3u8", "hls"], ["/bom.m3u8", "hls"], ["/ok.mpd", "dash"], ["/ok.mp4", "progressive"], ["/ok.webm", "progressive"], ["/exact.m3u8", "hls"], ["/redirect.m3u8", "hls"]]) {
    const result = await checkPreset(preset(path, kind));
    assert.deepEqual(result, { id: "probe", ok: true, problems: [] }, path);
  }
  const probe = seen.find((entry) => entry.url === "/ok.m3u8");
  assert.equal(probe.range, "bytes=0-4095");
  assert.equal(probe.origin, "https://lux.cat");
});

test("checkPreset names each way a preset can fail", async () => {
  const cases = [
    ["/gone.m3u8", "hls", ["the server answered 404"]],
    ["/nocors.m3u8", "hls", ["Access-Control-Allow-Origin is missing"]],
    ["/other.m3u8", "hls", ["Access-Control-Allow-Origin is https://example.org"]],
    ["/html.m3u8", "hls", ["the body is not an HLS playlist"]],
    ["/html.mpd", "dash", ["the body is not a DASH manifest"]],
    ["/text.mp4", "progressive", ["the body starts with neither an MP4 file type box nor a WebM header"]],
  ];
  for (const [path, kind, problems] of cases) {
    assert.deepEqual(await checkPreset(preset(path, kind)), { id: "probe", ok: false, problems }, path);
  }
});

test("checkPreset reports a refused connection and a timeout", async () => {
  const refused = await checkPreset({ ...preset("/ok.m3u8", "hls"), url: "http://127.0.0.1:1/x.m3u8" });
  assert.equal(refused.ok, false);
  assert.match(refused.problems[0], /^the request failed: /);
  const slow = await checkPreset(preset("/hang.m3u8", "hls"), { timeoutMs: 200 });
  assert.equal(slow.ok, false);
  assert.match(slow.problems[0], /^the request failed: /);
});

test("checkPreset refuses an address that is not https, or has credentials, before it connects", async () => {
  let requests = 0;
  const fetchFunction = async () => {
    requests += 1;
    return new Response("#EXTM3U\n", { status: 200, headers: { "access-control-allow-origin": "*" } });
  };
  for (const url of ["http://media.example/a.m3u8", "file:///etc/passwd", "javascript:alert(1)", "https://user:secret@media.example/a.m3u8", "not a url"]) {
    const result = await checkPreset({ ...preset("/ok.m3u8", "hls"), url }, { fetchFunction });
    assert.equal(result.ok, false, url);
    assert.match(result.problems[0], /^the request failed: /, url);
  }
  assert.equal(requests, 0);
  assert.equal(probeAddress("https://media.example/a.m3u8?x=1"), "https://media.example/a.m3u8?x=1");
  assert.equal(probeAddress("http://localhost:8080/a.m3u8"), "http://localhost:8080/a.m3u8");
});

test("checkPresets validates the list before it touches the network", async () => {
  const results = await checkPresets([{ id: "Bad" }]);
  assert.equal(results.every((result) => !result.ok), true);
  assert.equal(results[0].id, "presets.json");
  const fetchFunction = async (url) => (url.endsWith("gone.m3u8")
    ? new Response("gone", { status: 404 })
    : new Response("#EXTM3U\n", { status: 200, headers: { "access-control-allow-origin": "*" } }));
  const good = await checkPresets([
    { ...presets[0], id: "up", url: "https://media.example/up.m3u8", kind: "hls" },
    { ...presets[0], id: "down", url: "https://media.example/gone.m3u8", kind: "hls" },
  ], { fetchFunction });
  assert.deepEqual(good, [
    { id: "up", ok: true, problems: [] },
    { id: "down", ok: false, problems: ["the server answered 404"] },
  ]);
});

test("bundled calibration presets resolve beside the demo and need no same-origin CORS header", async () => {
  const demo = new URL("https://preview.example/subtree/demo/");
  for (const [id, name] of [["av-markers", "index"], ["av-markers-switch", "switch"]]) {
    const preset = findPreset(presets, id);
    const result = await checkPreset(preset, {
      demo, origin: demo.origin, fetchFunction: async (href) => {
        assert.equal(href, `${demo.href}media/av-markers/${name}.m3u8`);
        return new Response("#EXTM3U\n");
      },
    });
    assert.deepEqual(result, { id, ok: true, problems: [] });
    assert.notDeepEqual(validatePresets([{ ...preset, url: "./media/../other.m3u8" }]), []);
  }
});

test("the emulation profiles describe a desktop, an iPhone and an Android phone", () => {
  assert.deepEqual(Object.keys(profiles), ["desktop", "iphone", "android"]);
  assert.equal(contextOptions("iphone").isMobile, true);
  assert.match(contextOptions("iphone").userAgent, /iPhone/);
  assert.match(contextOptions("android").userAgent, /Android/);
  assert.equal(contextOptions("desktop").isMobile, undefined);
  assert.throws(() => contextOptions("tablet"), /Unknown profile tablet/);
  const copy = contextOptions("android");
  copy.viewport.width = 1;
  assert.equal(profiles.android.viewport.width, 412);
});
