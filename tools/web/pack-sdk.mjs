import { execFileSync } from "node:child_process";
import { cp, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, dirname, join, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../..", import.meta.url));
const [buildArg, outputArg] = process.argv.slice(2);
if (!buildArg || !outputArg) {
  throw new Error("usage: node tools/web/pack-sdk.mjs <build directory> <output directory>");
}
const builds = resolve(buildArg);
const output = resolve(outputArg);
const variants = { single: "wasm-release", threaded: "wasm-threaded" };
const versionEntries = await Promise.all(Object.values(variants).map(async (preset) => {
  const cache = await readFile(join(builds, preset, "CMakeCache.txt"), "utf8");
  return /^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$/m.exec(cache)?.[1];
}));
const [version] = versionEntries;
if (!version || versionEntries.some((entry) => entry !== version)) {
  throw new Error("The Wasm builds must have the same Lux project version");
}

const sdkFiles = [
  "audio_output.mjs", "audio_output.worklet.mjs", "canvas_presenter.mjs",
  "caption_layer.d.mts", "caption_layer.mjs", "generated/icons", "generated/settings.d.mts",
  "generated/settings.mjs", "generated/settings_panel.d.mts", "generated/settings_panel.mjs",
  "generated/ui_strings.mjs", "lux.d.ts", "lux.mjs", "lux_captions.d.mts", "lux_captions.mjs",
  "lux_player_element.d.mts", "lux_player_element.mjs", "lux_ui.d.mts", "lux_ui.mjs",
  "lux_ui_schema.mjs", "media_output.mjs", "media_source_driver.mjs", "presentation.mjs",
  "settings_panel.d.mts", "settings_panel.mjs", "source_buffer_queue.mjs", "ui_format.d.mts",
  "ui_format.mjs", "webcodecs_decoder.mjs",
];
const manifest = {
  name: "@lux.cat/player",
  version,
  private: true,
  type: "module",
  license: "Apache-2.0",
  exports: {
    ".": { types: "./lux.d.ts", import: "./lux.mjs" },
    "./ui": { types: "./lux_player_element.d.mts", import: "./lux_player_element.mjs" },
    "./settings-panel": { types: "./settings_panel.d.mts", import: "./settings_panel.mjs" },
    "./design-tokens.css": "./design-tokens.css",
    "./engine/single": "./engine/single/lux_web_bindings.mjs",
    "./engine/threaded": "./engine/threaded/lux_web_bindings.mjs",
  },
};

async function copyEngineSourceMap(engine, destination) {
  const filename = "lux_web_bindings.wasm.map";
  const map = JSON.parse(await readFile(join(engine, filename), "utf8"));
  const sources = await Promise.all(map.sources.map(async (source, index) => {
    const path = resolve(engine, source);
    const repoPath = relative(root, path);
    if (/^(antumbra|penumbra|umbra|web)\//.test(repoPath)) {
      const name = repoPath.split("/").map(encodeURIComponent).join("/");
      return { url: `lux://source/${name}`, content: await readFile(path, "utf8") };
    }
    return { url: `lux://external/${index}/${encodeURIComponent(basename(source))}`, content: null };
  }));
  map.sources = sources.map(({ url }) => url);
  map.sourcesContent = sources.map(({ content }) => content);
  await writeFile(join(destination, filename), JSON.stringify(map));
}

const staging = await mkdtemp(join(tmpdir(), "lux-web-sdk-"));
try {
  for (const file of sdkFiles) {
    const destination = join(staging, file);
    await mkdir(dirname(destination), { recursive: true });
    await cp(join(root, "web", file), destination, { recursive: true });
  }
  for (const file of ["LICENSE", "THIRD_PARTY.md"]) {
    await cp(join(root, file), join(staging, file));
  }
  await cp(join(root, "antumbra/generated/design-tokens.css"), join(staging, "design-tokens.css"));
  for (const [variant, preset] of Object.entries(variants)) {
    const engine = join(builds, preset, "web");
    const destination = join(staging, "engine", variant);
    await mkdir(destination, { recursive: true });
    for (const file of ["lux_web_bindings.mjs", "lux_web_bindings.wasm"]) {
      await cp(join(engine, file), join(destination, file));
    }
    await copyEngineSourceMap(engine, destination);
  }
  await writeFile(join(staging, "package.json"), JSON.stringify(manifest, null, 2) + "\n");
  await mkdir(output, { recursive: true });
  const packed = execFileSync("npm", ["pack", "--ignore-scripts", "--offline", "--json", "--pack-destination", output], {
    cwd: staging,
    encoding: "utf8",
  });
  const [{ filename }] = JSON.parse(packed);
  console.log(join(output, filename));
} finally {
  await rm(staging, { recursive: true, force: true });
}
