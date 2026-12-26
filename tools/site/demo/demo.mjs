import { defineLuxPlayer } from "lux/player-element";
import { SettingsModel, renderSettingsPanel } from "lux/settings-panel";
import { findPreset } from "./presets.mjs";
import {
  networkFailureMessage,
  parseSourceUrl,
  permalinkFor,
  readSelection,
  parseSubtitleUrl,
  sourceKind,
  sourceProblemMessages,
  subtitleLabel,
  subtitleProblemMessages,
} from "./state.mjs";

const showingMode = 2;
const subtitlesKind = 0;

const networkErrorCode = 2;

function make(document, tag, attributes = {}, children = []) {
  const node = document.createElement(tag);
  for (const [name, value] of Object.entries(attributes)) {
    if (name === "text") {
      node.textContent = value;
    } else if (value !== false && value !== null && value !== undefined) {
      node.setAttribute(name, value === true ? "" : String(value));
    }
  }
  node.append(...children);
  return node;
}

function setMessage(node, text, tone) {
  node.textContent = text;
  node.setAttribute("data-tone", tone);
  node.hidden = text === "";
}

export async function startDemo({
  document,
  location,
  history,
  storage = null,
  presets,
  themes,
  loadEngine,
  probeOutputPath,
}) {
  defineLuxPlayer();
  const part = (id) => document.getElementById(id);
  const form = part("source-form");
  const input = part("source-input");
  const subtitleInput = part("subtitle-input");
  const presetList = part("preset-list");
  const message = part("message");
  const engineStatus = part("engine-status");
  const permalink = part("permalink");
  const copyButton = part("copy-link");
  const settingsRoot = part("settings");
  const player = part("player");
  const themeSelect = part("theme-select");

  const requested = readSelection(location.search);
  const model = new SettingsModel({ storage, hash: location.hash });
  renderSettingsPanel(model, settingsRoot);

  const selection = { preset: null, src: null, sub: null };
  const extras = {
    "document.fullscreenEnabled": String(document.fullscreenEnabled),
    "document.webkitFullscreenEnabled": String(document.webkitFullscreenEnabled),
    "Element.requestFullscreen": typeof Element.prototype.requestFullscreen,
    "Element.webkitRequestFullscreen": typeof Element.prototype.webkitRequestFullscreen,
    "video.webkitEnterFullscreen": typeof player.videoElement.webkitEnterFullscreen,
  };
  let engine = null;
  let forcedOutputPath = null;

  const themeChoice = () => JSON.stringify([model.get("ui.theme.id"), model.get("ui.theme.options")]);
  let chosenTheme = themeChoice();

  function showThemeChoice() {
    themeSelect.value = model.get("ui.theme.id") || themes[0].id;
  }

  function themeChanged() {
    const wanted = themeChoice();
    if (wanted === chosenTheme) {
      return false;
    }
    chosenTheme = wanted;
    return true;
  }

  themeSelect.append(...themes.map((theme) => make(document, "option", { value: theme.id, text: theme.name })));
  showThemeChoice();
  themeSelect.addEventListener("change", () => {
    const id = themeSelect.value;
    if (id === themes[0].id) {
      model.reset("ui.theme.id");
    } else {
      model.set("ui.theme.id", id);
    }
  });

  function updateStats() {
    player.statsExtras = { ...extras };
  }

  function updatePermalink() {
    const base = permalinkFor(location.href, selection);
    const href = model.permalink(base);
    permalink.value = href;
    try {
      history.replaceState(null, "", href);
    } catch {
      permalink.setAttribute("data-history", "unavailable");
    }
    return href;
  }

  function showPresetState() {
    for (const button of presetList.querySelectorAll("button[data-preset]")) {
      button.setAttribute("aria-pressed", String(button.getAttribute("data-preset") === selection.preset));
    }
  }

  function attachSubtitle(href) {
    let track = null;
    try {
      track = engine.player.addTextTrackFromUrl(href, subtitlesKind, subtitleLabel(href), "");
      track.mode = showingMode;
    } catch (error) {
      setMessage(message, `The subtitles could not be added: ${error?.message ?? error}`, "warning");
    } finally {
      track?.dispose();
    }
  }

  function outputPathInUse() {
    if (!engine || player.getAttribute("src") === null) {
      return "none";
    }
    return player.canvasElement.hidden ? "Media Source Extensions" : "WebCodecs";
  }

  function showOutputPathInUse() {
    extras["Output path in use"] = outputPathInUse();
    updateStats();
  }

  function chooseSource(href, presetId, announce, subtitle = null) {
    selection.preset = presetId;
    selection.src = presetId === null ? href : null;
    selection.sub = subtitle;
    input.value = href;
    subtitleInput.value = subtitle ?? "";
    showPresetState();
    updatePermalink();
    setMessage(message, "", "info");
    if (engine === null) {
      if (announce) {
        setMessage(message, engineStatus.textContent, "warning");
      }
      return false;
    }
    const forcedPath = (presetId === null ? null : findPreset(presets, presetId)?.outputPath) ?? null;
    if (forcedPath !== forcedOutputPath) {
      forcedOutputPath = forcedPath;
      engine.player.setSetting("engine.output_path", forcedPath ?? model.get("engine.output_path"));
    }
    player.setAttribute("src", href);
    part("source-kind").textContent = sourceKind(href);
    if (subtitle !== null) {
      attachSubtitle(subtitle);
    }
    return true;
  }

  function play() {
    if (engine !== null) {
      player.play().catch((error) => {
        if (error?.name !== "AbortError") {
          setMessage(message, `Playback did not start: ${error?.message ?? error}`, "warning");
        }
      });
    }
  }

  for (const preset of presets) {
    const button = make(document, "button", {
      type: "button",
      "data-preset": preset.id,
      "data-kind": preset.kind,
      "aria-pressed": "false",
      text: preset.title,
    });
    button.addEventListener("click", () => {
      if (chooseSource(new URL(preset.url, location.href).href, preset.id, true)) {
        play();
      }
    });
    const details = make(document, "details", { class: "preset-source" }, [
      make(document, "summary", { text: "Source and terms" }),
      make(document, "p", { text: preset.terms }),
      make(document, "a", { href: preset.source, rel: "noreferrer", text: "Where this stream comes from" }),
    ]);
    presetList.append(make(document, "li", { "data-kind": preset.kind }, [button, details]));
  }

  presetList.addEventListener("keydown", (event) => {
    if (event.key !== "ArrowDown" && event.key !== "ArrowUp") {
      return;
    }
    const buttons = [...presetList.querySelectorAll("button[data-preset]")];
    const index = buttons.indexOf(document.activeElement);
    if (index < 0) {
      return;
    }
    const next = buttons[(index + (event.key === "ArrowDown" ? 1 : buttons.length - 1)) % buttons.length];
    next.focus();
    event.preventDefault();
  });

  form.addEventListener("submit", (event) => {
    event.preventDefault();
    const parsed = parseSourceUrl(input.value);
    if (!parsed.ok) {
      setMessage(message, sourceProblemMessages[parsed.reason], "error");
      input.setAttribute("aria-invalid", "true");
      return;
    }
    const subtitle = parseSubtitleUrl(subtitleInput.value);
    if (!subtitle.ok) {
      setMessage(message, subtitleProblemMessages[subtitle.reason], "error");
      subtitleInput.setAttribute("aria-invalid", "true");
      return;
    }
    input.removeAttribute("aria-invalid");
    subtitleInput.removeAttribute("aria-invalid");
    if (chooseSource(parsed.url, null, true, subtitle.url)) {
      play();
    }
  });

  copyButton.addEventListener("click", async () => {
    const href = updatePermalink();
    try {
      await globalThis.navigator.clipboard.writeText(href);
      copyButton.setAttribute("data-copied", "true");
    } catch {
      permalink.select();
    }
  });

  model.subscribe(() => {
    if (!themeChanged()) {
      forcedOutputPath = null;
    }
    showThemeChoice();
    updatePermalink();
  });

  player.addEventListener("error", (event) => {
    const code = event.detail?.error?.code ?? player.player?.error?.code;
    if (code === networkErrorCode) {
      setMessage(message, networkFailureMessage, "error");
    }
  });

  updateStats();
  let engineFailure = "";
  engineStatus.textContent = "Loading the playback engine…";
  engineStatus.setAttribute("data-state", "loading");
  try {
    engine = await loadEngine({
      video: player.videoElement,
      settings: {
        threading: model.get("engine.threading"),
        useWorker: model.get("engine.use_worker"),
      },
    });
  } catch (error) {
    engine = null;
    engineFailure = error?.message ?? String(error);
  }

  if (engine === null) {
    engineStatus.textContent = "The playback engine is not part of this build yet, so streams cannot play. "
      + "Presets, permalinks and settings still work.";
    engineStatus.setAttribute("data-state", "unavailable");
    engineStatus.setAttribute("title", engineFailure);
    document.documentElement.setAttribute("data-engine", "unavailable");
  } else {
    await model.applyTo(engine.player);
    player.attachPlayer(engine.player);
    engineStatus.textContent = `Playback engine ready (${engine.label}).`;
    engineStatus.setAttribute("data-state", "ready");
    document.documentElement.setAttribute("data-engine", "ready");
    extras["WASM variant"] = engine.label;
    extras["Output path in use"] = "none";
    for (const type of ["loadeddata", "playing", "emptied"]) {
      engine.player.addEventListener(type, showOutputPathInUse);
    }
    extras.Isolation = globalThis.crossOriginIsolated === true ? "cross-origin isolated" : "not isolated";
    updateStats();
    probeOutputPath({ preferredPath: model.get("engine.output_path") }).then(
      (result) => {
        extras["Output path"] = `${result.path} (${result.reason})`;
        updateStats();
      },
      () => {
        extras["Output path"] = "unknown";
        updateStats();
      },
    );
  }

  if (requested.preset !== null) {
    const preset = findPreset(presets, requested.preset);
    if (preset === null) {
      setMessage(message, `There is no preset called ${requested.preset}.`, "error");
    } else {
      chooseSource(new URL(preset.url, location.href).href, preset.id, false);
    }
  } else if (requested.src !== null) {
    const parsed = parseSourceUrl(requested.src);
    const subtitle = parseSubtitleUrl(requested.sub);
    if (parsed.ok) {
      chooseSource(parsed.url, null, false, subtitle.ok ? subtitle.url : null);
      if (!subtitle.ok) {
        subtitleInput.value = requested.sub;
        setMessage(message, subtitleProblemMessages[subtitle.reason], "error");
      }
    } else {
      input.value = requested.src;
      setMessage(message, sourceProblemMessages[parsed.reason], "error");
    }
  } else {
    updatePermalink();
  }
  document.documentElement.setAttribute("data-demo", "ready");
  return { model, selection, engine };
}
