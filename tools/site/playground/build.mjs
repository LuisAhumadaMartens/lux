import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { parseArgs } from "node:util";
import { playgroundPolicy, withPolicy } from "../scripts/content-security-policy.mjs";

const repositoryRoot = fileURLToPath(new URL("../../../", import.meta.url));

export function buildPlayground({ output, checker = null }) {
  const destination = resolve(output);
  if (existsSync(destination) && readdirSync(destination).length > 0) {
    throw new Error(`${destination} must be empty or absent`);
  }
  mkdirSync(destination, { recursive: true });
  for (const name of [
    "index.html", "main.mjs", "playground.css", "theme.mjs", "export.mjs", "theme-check-panel.mjs", "preview.vtt",
  ]) {
    cpSync(join(repositoryRoot, "tools/site/playground", name), join(destination, name));
  }
  const page = join(destination, "index.html");
  writeFileSync(page, withPolicy(readFileSync(page, "utf8"), playgroundPolicy));
  cpSync(join(repositoryRoot, "themes/classic/tokens"), join(destination, "tokens"), { recursive: true });
  cpSync(join(repositoryRoot, "design/contract/contract.json"), join(destination, "tokens/contract.json"));
  cpSync(join(repositoryRoot, "test/umbra/demux/fixtures/abr_baseline_160x90.mp4"), join(destination, "preview.mp4"));
  mkdirSync(join(destination, "checker"));
  cpSync(join(repositoryRoot, "web/theme_check.mjs"), join(destination, "checker/theme_check.mjs"));
  if (checker !== null) {
    for (const name of ["lux_theme_check.mjs", "lux_theme_check.wasm"]) {
      cpSync(join(resolve(checker), name), join(destination, "checker", name));
    }
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { values } = parseArgs({ options: { output: { type: "string" }, checker: { type: "string" } } });
  if (!values.output) {
    throw new Error("--output is required");
  }
  buildPlayground({ output: values.output, checker: values.checker ?? null });
}
