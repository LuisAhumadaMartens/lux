import { cpSync, existsSync, mkdirSync, readdirSync, statSync } from "node:fs";
import { join, resolve } from "node:path";
import { parseArgs } from "node:util";
import { fileURLToPath, pathToFileURL } from "node:url";

const here = fileURLToPath(new URL(".", import.meta.url));
export const repositoryRoot = resolve(here, "../../..");

export const demoFiles = Object.freeze([
  "index.html",
  "main.mjs",
  "demo.mjs",
  "engine.mjs",
  "state.mjs",
  "presets.mjs",
  "presets.json",
  "demo.css",
]);

export const sdkFiles = Object.freeze([
  "lux.mjs",
  "lux_ui.mjs",
  "media_output.mjs",
  "media_source_driver.mjs",
  "source_buffer_queue.mjs",
  "fetch_transport.mjs",
  "output_selection.mjs",
  "lux_player_element.mjs",
  "caption_layer.mjs",
  "lux_captions.mjs",
  "presentation.mjs",
  "settings_panel.mjs",
  "ui_format.mjs",
  "wasm-loader.mjs",
  "generated/settings.mjs",
  "generated/settings_panel.mjs",
  "generated/ui_strings.mjs",
]);

export const engineFiles = Object.freeze(["lux_web_bindings.mjs", "lux_web_bindings.wasm"]);

export function buildDemo({ output, engine = null, root = repositoryRoot }) {
  const destination = resolve(output);
  if (existsSync(destination) && readdirSync(destination).length > 0) {
    throw new Error(`${destination} must be empty or absent`);
  }
  mkdirSync(destination, { recursive: true });
  for (const file of demoFiles) {
    cpSync(join(root, "tools/site/demo", file), join(destination, file));
  }
  cpSync(join(root, "antumbra/generated/design-tokens.css"), join(destination, "design-tokens.css"));
  const sdk = join(destination, "lux");
  for (const file of sdkFiles) {
    mkdirSync(join(sdk, file, ".."), { recursive: true });
    cpSync(join(root, "web", file), join(sdk, file));
  }
  cpSync(join(root, "web/generated/icons"), join(sdk, "generated/icons"), { recursive: true });
  let withEngine = false;
  if (engine !== null) {
    const source = resolve(engine);
    for (const file of engineFiles) {
      if (!existsSync(join(source, file)) || !statSync(join(source, file)).isFile()) {
        throw new Error(`The engine directory ${source} has no ${file}`);
      }
    }
    mkdirSync(join(destination, "engine"), { recursive: true });
    for (const file of engineFiles) {
      cpSync(join(source, file), join(destination, "engine", file));
    }
    withEngine = true;
  }
  return { output: destination, withEngine };
}

function main() {
  const { values } = parseArgs({
    options: {
      output: { type: "string" },
      engine: { type: "string" },
    },
  });
  if (!values.output) {
    throw new Error("--output is required");
  }
  const result = buildDemo({ output: values.output, engine: values.engine ?? null });
  console.log(`output=${result.output}`);
  console.log(`engine=${result.withEngine}`);
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  main();
}
