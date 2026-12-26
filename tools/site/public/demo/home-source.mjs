export function requiresManagedMediaSource(api = globalThis) {
  return typeof api.MediaSource !== "function" && typeof api.ManagedMediaSource === "function";
}

export function homeSource(base, api = globalThis) {
  if (requiresManagedMediaSource(api)) {
    return { url: new URL("./media/hero/index.m3u8", base).href, outputPath: null };
  }
  return { url: new URL("./media/hero/hero.webm", base).href, outputPath: "webcodecs" };
}
