import { resolve } from "node:path";
import { parseArgs } from "node:util";
import { fileURLToPath, pathToFileURL } from "node:url";
import { contextOptions, profiles } from "./profiles.mjs";

export const defaultPreset = "flower-progressive";

export async function runSmoke({
  url,
  playwright,
  profile = "desktop",
  preset = defaultPreset,
  timeoutMs = 90000,
  browserName = "chromium",
}) {
  const browser = await playwright[browserName].launch({ headless: true });
  const context = await browser.newContext(contextOptions(profile));
  try {
    const page = await context.newPage();
    const errors = [];
    page.on("pageerror", (error) => errors.push(error.message));
    const target = new URL(url);
    await page.goto(target.href, { waitUntil: "load", timeout: timeoutMs });
    await page.waitForSelector("html[data-demo=ready]", { timeout: timeoutMs });
    if (errors.length > 0) {
      throw new Error(`The page raised errors: ${errors.join("; ")}`);
    }
    const presets = await page.locator("#preset-list button[data-preset]").count();
    if (presets === 0) {
      throw new Error("The page lists no presets");
    }
    const engine = await page.locator("html").getAttribute("data-engine");
    if (engine !== "ready") {
      return { profile, engine, presets, played: false };
    }
    await page.locator(`button[data-preset="${preset}"]`).click();
    await page.waitForFunction(
      () => document.getElementById("player").currentTime > 0,
      undefined,
      { timeout: timeoutMs },
    );
    return { profile, engine, presets, played: true };
  } finally {
    await context.close();
    await browser.close();
  }
}

async function main() {
  const { values } = parseArgs({
    options: {
      url: { type: "string" },
      profile: { type: "string", multiple: true },
      preset: { type: "string", default: defaultPreset },
      timeout: { type: "string", default: "90000" },
    },
  });
  if (!values.url) {
    throw new Error("--url is required");
  }
  const playwright = process.env.LUX_PLAYWRIGHT_PATH
    ? await import(pathToFileURL(resolve(process.env.LUX_PLAYWRIGHT_PATH)))
    : await import("playwright");
  const names = values.profile?.length ? values.profile : Object.keys(profiles);
  let failed = false;
  for (const profile of names) {
    try {
      const result = await runSmoke({
        url: values.url,
        playwright,
        profile,
        preset: values.preset,
        timeoutMs: Number(values.timeout),
      });
      console.log(JSON.stringify(result));
      if (!result.played) {
        console.log(`::warning::The ${profile} profile found the engine ${result.engine}, so no preset was played`);
      }
    } catch (error) {
      failed = true;
      console.log(`::error::The ${profile} profile failed: ${error.message}`);
    }
  }
  if (failed) {
    process.exitCode = 1;
  }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await main();
}
