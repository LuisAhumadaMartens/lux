import { cpSync, existsSync, mkdirSync, readFileSync, readdirSync, statSync } from "node:fs";
import { dirname, join, relative, resolve } from "node:path";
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

export function importSpecifiers(source, { includeAssets = false } = {}) {
  const specifiers = [];
  for (const match of source.matchAll(/(?:^|\n)\s*(?:import|export)\s[^"']*?from\s*["']([^"']+)["']/g)) {
    specifiers.push(match[1]);
  }
  for (const match of source.matchAll(/(?:^|\n)\s*import\s*["']([^"']+)["']/g)) {
    specifiers.push(match[1]);
  }
  for (const match of source.matchAll(/\bimport\(\s*["']([^"']+)["']\s*\)/g)) {
    specifiers.push(match[1]);
  }
  if (includeAssets) {
    for (const match of source.matchAll(/\bnew URL\(\s*["'](\.\.?\/[^"']+)["']\s*,\s*import\.meta\.url\s*\)/g)) {
      specifiers.push(match[1]);
    }
  }
  return specifiers;
}

export function importMapOf(root = repositoryRoot) {
  const html = readFileSync(join(root, "tools/site/demo/index.html"), "utf8");
  const found = /<script type="importmap">([\s\S]*?)<\/script>/.exec(html);
  if (found === null) {
    throw new Error("tools/site/demo/index.html has no import map");
  }
  return JSON.parse(found[1]).imports;
}

export function collectSdkFiles(root = repositoryRoot) {
  const webRoot = join(root, "web");
  const queue = [];
  for (const [name, target] of Object.entries(importMapOf(root))) {
    if (!target.startsWith("./lux/")) {
      throw new Error(`The import map entry ${name} does not point into ./lux/`);
    }
    queue.push(target.slice("./lux/".length));
  }
  const files = new Set();
  while (queue.length > 0) {
    const file = queue.shift();
    if (files.has(file)) {
      continue;
    }
    const path = resolve(webRoot, file);
    if (relative(webRoot, path).startsWith("..") || !existsSync(path) || !statSync(path).isFile()) {
      throw new Error(`The SDK module ${file} does not exist under web/`);
    }
    files.add(file);
    if (!file.endsWith(".mjs")) {
      continue;
    }
    for (const specifier of importSpecifiers(readFileSync(path, "utf8"), { includeAssets: true })) {
      if (specifier.startsWith(".")) {
        queue.push(relative(webRoot, resolve(dirname(path), specifier)));
      }
    }
  }
  return [...files].sort();
}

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
  for (const file of collectSdkFiles(root)) {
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
    const map = "lux_web_bindings.wasm.map";
    if (existsSync(join(source, map))) {
      cpSync(join(source, map), join(destination, "engine", map));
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
