import { execFileSync } from "node:child_process";
import { cp, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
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
  "ambient_fill.mjs", "audio_output.mjs", "audio_output.worklet.mjs", "canvas_presenter.mjs",
  "caption_layer.d.mts", "caption_layer.mjs", "caption_mirror.d.mts", "caption_mirror.mjs",
  "generated/icons", "generated/settings.d.mts",
  "generated/settings.mjs", "generated/settings_panel.d.mts", "generated/settings_panel.mjs",
  "generated/ui_strings.mjs", "glass_surface.mjs", "lux.d.ts", "lux.mjs", "lux_captions.d.mts", "lux_captions.mjs",
  "ima_layering_probe.mjs", "ima_sdk_loader.mjs", "lux_ima_ads.d.mts", "lux_ima_ads.mjs", "lux_ima_ads_bridge.mjs", "lux_ima_ads_session.mjs", "lux_ima_dai.d.mts", "lux_ima_dai.mjs",
  "lux_player_element.d.mts", "lux_player_element.mjs", "lux_ui.d.mts", "lux_ui.mjs",
  "lux_ui_schema.mjs", "media_output.mjs", "media_source_driver.mjs", "output_commit.mjs", "presentation.mjs",
  "settings_panel.d.mts", "settings_panel.mjs", "source_buffer_queue.mjs", "swipe_gesture.mjs", "theme_animator.mjs", "theme_fonts.mjs",
  "theme_icons.mjs", "theme_layout.mjs", "theme_motion.mjs", "theme_stage.mjs",
  "theme_values.mjs", "timecode.mjs", "ui_format.d.mts",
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
    "./ima": { types: "./lux_ima_dai.d.mts", import: "./lux_ima_dai.mjs" },
    "./ima-ads": { types: "./lux_ima_ads.d.mts", import: "./lux_ima_ads.mjs" },
    "./settings-panel": { types: "./settings_panel.d.mts", import: "./settings_panel.mjs" },
    "./design-tokens.css": "./design-tokens.css",
    "./engine/single": "./engine/single/lux_web_bindings.mjs",
    "./engine/threaded": "./engine/threaded/lux_web_bindings.mjs",
  },
};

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
    for (const file of ["lux_web_bindings.mjs", "lux_web_bindings.wasm", "lux_web_bindings.wasm.map"]) {
      await cp(join(engine, file), join(destination, file));
    }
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
