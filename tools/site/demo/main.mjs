import { loadEngine, probeOutputPath } from "./engine.mjs";
import { startDemo } from "./demo.mjs";

function availableStorage() {
  try {
    return globalThis.localStorage;
  } catch {
    return null;
  }
}

const presets = await (await fetch(new URL("./presets.json", import.meta.url))).json();

await startDemo({
  document,
  location: globalThis.location,
  history: globalThis.history,
  storage: availableStorage(),
  presets,
  loadEngine,
  probeOutputPath,
});
