const get = id => document.getElementById(id);
const labels = {
  "apple-bipbop-fmp4": ["Bip-bop · fMP4", "HLS"],
  "apple-bipbop-ts": ["Bip-bop · MPEG-TS", "HLS"],
  "big-buck-bunny-dash": ["Big Buck Bunny", "DASH"],
  "tears-of-steel-dash": ["Tears of Steel", "DASH"],
  "flower-progressive": ["Flower", "MP4"],
  "big-buck-bunny-webm": ["Big Buck Bunny · VP9", "WebM"],
  "webcodecs-vp8-vorbis": [window.luxText("Local test · VP8 + tone"), "WebM"]
};

function storage() {
  try { return localStorage; } catch { return null; }
}

async function boot() {
  const [{ loadEngine, probeOutputPath }, { startDemo }, presets, themes] = await Promise.all([
    import("./engine.mjs"),
    import("./demo.mjs"),
    fetch(new URL("./presets.json", import.meta.url)).then(response => response.json()),
    fetch(new URL("./themes.json", import.meta.url)).then(response => response.json()),
  ]);
  for (const preset of presets) {
    if (preset.url.startsWith("./")) preset.url = new URL(preset.url, import.meta.url).href;
  }
  const local = presets.find(p => p.id === "webcodecs-vp8-vorbis");
  local.url = new URL("./media/vp8-vorbis.webm", import.meta.url).href;
  const { engine, selection } = await startDemo({
    document, location, history, storage: storage(), presets, themes, loadEngine, probeOutputPath,
  });
  for (const button of get("preset-list").querySelectorAll("button")) {
    const [label, format] = labels[button.dataset.preset] ?? [button.textContent, button.dataset.kind];
    button.title = button.textContent;
    button.textContent = label;
    const tag = document.createElement("span");
    tag.textContent = format;
    button.prepend(tag);
    const summary = button.nextElementSibling.querySelector("summary");
    summary.title = window.luxText("Source and terms for")+" "+label;
    summary.setAttribute("aria-label", summary.title);
    summary.textContent = "i";
  }
  if (!engine) {
    get("engine-status").textContent = window.luxText("The Lux engine could not load in this browser.");
    return;
  }
  if (document.documentElement.lang !== "en-GB") get("engine-status").textContent = window.luxText("Ready")+" · WebAssembly";
  const player = get("player");
  const poster = get("poster");
  const active = selection.preset;
  if (active && labels[active]) {
    const title = labels[active].join(" · ");
    poster.querySelector("span").textContent = title;
    get("centre").setAttribute("aria-label", window.luxText("Play")+" "+title);
    if (!player.player?.error) poster.classList.add("initial");
  }
  const dismiss = () => poster.classList.remove("initial");
  player.addEventListener("error", dismiss);
  player.addEventListener("playing", dismiss);
  get("centre").disabled = false;
  get("centre").onclick = () => {
    if (active) {
      dismiss();
      player.play().catch(error => {
        get("message").textContent = error.message;
        get("message").hidden = false;
      });
    } else {
      document.querySelector('[data-preset="flower-progressive"]').click();
    }
    player.focus();
  };
  function revealPlayer() {
    if (!player.hasAttribute("src")) return;
    dismiss();
    if (player.getBoundingClientRect().top < 0) player.scrollIntoView({ block: "center" });
  }
  get("preset-list").addEventListener("click", event => {
    if (event.target.closest("button[data-preset]")) revealPlayer();
  });
  get("source-form").addEventListener("submit", () => {
    if (!get("source-form").querySelector("[aria-invalid=true]")) revealPlayer();
  });
  const kind = get("source-kind");
  const update = () => {
    const value = kind.textContent;
    kind.hidden = !value || value === "unknown";
  };
  new MutationObserver(update).observe(kind, { childList: true });
  update();
}

boot().catch(error => {
  get("engine-status").dataset.state = "unavailable";
  get("engine-status").textContent = window.luxText("Could not open the demo.")+" "+error.message;
});
