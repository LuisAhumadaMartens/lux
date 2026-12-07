export const presetKinds = Object.freeze(["hls", "dash", "progressive"]);

const identifierPattern = /^[a-z0-9]+(?:-[a-z0-9]+)*$/;

function isHttps(value) {
  try {
    return new URL(value).protocol === "https:";
  } catch {
    return false;
  }
}

export function validatePresets(presets) {
  const problems = [];
  if (!Array.isArray(presets) || presets.length === 0) {
    return ["the preset list must be a non-empty array"];
  }
  const seen = new Set();
  for (const [index, preset] of presets.entries()) {
    const name = `preset ${index}`;
    if (preset === null || typeof preset !== "object") {
      problems.push(`${name} must be an object`);
      continue;
    }
    if (typeof preset.id !== "string" || !identifierPattern.test(preset.id)) {
      problems.push(`${name} needs a kebab-case id`);
    } else if (seen.has(preset.id)) {
      problems.push(`${name} repeats the id ${preset.id}`);
    } else {
      seen.add(preset.id);
    }
    if (typeof preset.title !== "string" || preset.title.trim() === "") {
      problems.push(`${name} needs a title`);
    }
    if (!presetKinds.includes(preset.kind)) {
      problems.push(`${name} has the unknown kind ${String(preset.kind)}`);
    }
    for (const field of ["url", "source"]) {
      if (!isHttps(preset[field])) {
        problems.push(`${name} needs an https ${field}`);
      }
    }
    if (typeof preset.terms !== "string" || preset.terms.trim() === "") {
      problems.push(`${name} needs its terms`);
    }
  }
  return problems;
}

export function findPreset(presets, id) {
  return presets.find((preset) => preset.id === id) ?? null;
}
