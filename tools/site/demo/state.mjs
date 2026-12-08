export const maximumSourceLength = 2048;

const dashExtensions = new Set([".mpd"]);
const hlsExtensions = new Set([".m3u8", ".m3u"]);

export function parseSourceUrl(text) {
  const trimmed = typeof text === "string" ? text.trim() : "";
  if (trimmed === "") {
    return { ok: false, reason: "empty" };
  }
  return parseAddress(trimmed);
}

export function parseSubtitleUrl(text) {
  const trimmed = typeof text === "string" ? text.trim() : "";
  if (trimmed === "") {
    return { ok: true, url: null };
  }
  return parseAddress(trimmed);
}

export function subtitleLabel(href) {
  let path;
  try {
    path = new URL(href).pathname;
  } catch {
    return "Subtitles";
  }
  const name = decodeURIComponentOrSelf(path.slice(path.lastIndexOf("/") + 1));
  return name === "" ? "Subtitles" : name;
}

function decodeURIComponentOrSelf(text) {
  try {
    return decodeURIComponent(text);
  } catch {
    return text;
  }
}

function parseAddress(trimmed) {
  if (trimmed.length > maximumSourceLength) {
    return { ok: false, reason: "too_long" };
  }
  let url;
  try {
    url = new URL(trimmed);
  } catch {
    return { ok: false, reason: "invalid" };
  }
  if (url.protocol !== "http:" && url.protocol !== "https:") {
    return { ok: false, reason: "scheme" };
  }
  if (url.username !== "" || url.password !== "") {
    return { ok: false, reason: "credentials" };
  }
  return { ok: true, url: url.href };
}

export function sourceKind(href) {
  let path;
  try {
    path = new URL(href).pathname.toLowerCase();
  } catch {
    return "unknown";
  }
  const extension = path.slice(path.lastIndexOf("."));
  if (hlsExtensions.has(extension)) {
    return "hls";
  }
  if (dashExtensions.has(extension)) {
    return "dash";
  }
  if (path.endsWith("/.m3u8")) {
    return "hls";
  }
  if (path.endsWith("/.mpd")) {
    return "dash";
  }
  return "progressive";
}

export function readSelection(search) {
  const parameters = new URLSearchParams(search);
  return {
    preset: parameters.get("preset"),
    src: parameters.get("src"),
    sub: parameters.get("sub"),
  };
}

export function permalinkFor(href, selection) {
  const url = new URL(href);
  url.search = "";
  url.hash = "";
  if (selection?.preset) {
    url.searchParams.set("preset", selection.preset);
  } else if (selection?.src) {
    url.searchParams.set("src", selection.src);
  }
  if (selection?.sub) {
    url.searchParams.set("sub", selection.sub);
  }
  return url.href;
}

export const sourceProblemMessages = Object.freeze({
  empty: "Enter the address of an HLS playlist, a DASH manifest or a media file.",
  too_long: "That address is longer than 2048 characters.",
  invalid: "That is not a complete web address. Start it with https://.",
  scheme: "Only http and https addresses can be played in a browser.",
  credentials: "Addresses with a user name or password are not accepted. Use a signed URL instead.",
});

export const subtitleProblemMessages = Object.freeze({
  too_long: "The subtitle address is longer than 2048 characters.",
  invalid: "The subtitle address is not a complete web address. Start it with https://.",
  scheme: "Only http and https subtitle addresses can be loaded in a browser.",
  credentials: "Subtitle addresses with a user name or password are not accepted. Use a signed URL instead.",
});

export const networkFailureMessage =
  "The browser could not fetch this stream. The server must allow cross-origin requests from this page "
  + "by sending Access-Control-Allow-Origin, and an https page cannot load http media. "
  + "Check the address, or choose one of the presets.";
