const SECTION_NAMES = ["controls", "menu", "seek_bar", "focus", "announcements", "modes"];
const MAPPED_KEYS = new Set([
  "Space", "k", "j", "l", "m", "f", "ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Enter", "Escape", "Tab", "Shift+Tab",
]);

const CONTROL_DEFAULTS = {
  visible: true, enabled: true, focusable: true, pressed: null, expanded: null,
};

export function controlsSection(overrides = {}) {
  const item = (fields) => ({ ...CONTROL_DEFAULTS, ...fields });
  const playing = overrides.playing === true;
  return {
    version: 1,
    items: [
      item({
        control_id: 2, name: "seek_bar", kind: "slider", role: "slider", slot: "progress", label_key: "control.seek",
        icon_token: "icon.seek", value_min: 0, value_max: 1, value_now: overrides.fraction ?? 0,
        value_text: overrides.seekText ?? { key: "value.time_of_total", args: { elapsed_s: overrides.elapsed ?? 0, total_s: overrides.total ?? 100 } },
      }),
      item({
        control_id: 1, name: "play_pause", kind: "button", role: "button", slot: "leading",
        label_key: playing ? "control.pause" : "control.play", icon_token: playing ? "icon.pause" : "icon.play",
      }),
      item({
        control_id: 3, name: "mute", kind: "toggle_button", role: "button", slot: "leading", pressed: overrides.muted === true,
        label_key: "control.mute", icon_token: overrides.muted === true ? "icon.volume_off" : "icon.volume_on",
      }),
      item({
        control_id: 4, name: "volume", kind: "slider", role: "slider", slot: "leading", label_key: "control.volume",
        icon_token: "icon.volume", value_min: 0, value_max: 1, value_now: overrides.volume ?? 1,
        value_text: { key: "value.percent", args: { percent: Math.round((overrides.volume ?? 1) * 100) } },
      }),
      item({
        control_id: 5, name: "settings", kind: "menu_button", role: "button", slot: "trailing", expanded: overrides.menuOpen === true,
        label_key: "control.settings", icon_token: "icon.settings",
      }),
      item({
        control_id: 6, name: "fullscreen", kind: "toggle_button", role: "button", slot: "trailing", pressed: false,
        label_key: "control.fullscreen", icon_token: "icon.fullscreen_enter",
      }),
      item({
        control_id: 7, name: "skip_ad", kind: "button", role: "button", slot: "trailing", visible: false, enabled: false,
        focusable: false, label_key: "control.skip_ad", icon_token: "icon.skip_ad",
      }),
    ],
  };
}

export function defaultSections(overrides = {}) {
  const duration = overrides.duration ?? 100_000_000;
  return {
    controls: controlsSection(overrides),
    menu: { version: 1, open: false, path: [], highlighted: 0, root: null },
    seek_bar: {
      version: 1,
      playhead: { position_us: overrides.position ?? 0, rate: overrides.rate ?? 0, anchor_us: 0 },
      duration_us: duration,
      duration_known: true,
      live: overrides.live ?? false,
      window_us: [0, duration],
      buffered_us: overrides.buffered ?? [],
      scrub: null,
    },
    focus: { version: 1, target: null, restore: "play_pause", edges: [] },
    announcements: { version: 1, queue: [] },
    modes: {
      version: 1,
      phase: overrides.phase ?? "paused",
      spinner: false,
      error: null,
      chrome_visible: true,
      ad: {
        active: false, owner: "ui", skip: "not_skippable", phase: "loading", provider_owns_skip: false, show_countdown: true,
        show_pod_position: true, countdown_seconds: 0, pod_index: 0, pod_size: 0,
      },
      presentation: "inline",
      pip: { suspended: false, held: false, restore: "inline", captions_mirrored: false },
      layout: overrides.layout ?? "desktop",
      rtl: false,
    },
  };
}

export class FakeLuxUi extends EventTarget {
  constructor(player, options, sections = defaultSections()) {
    super();
    this.player = player;
    this.options = options;
    this.sections = structuredClone(sections);
    this.versions = SECTION_NAMES.map(() => 1);
    this.pendingChanged = 63;
    this.calls = [];
    this.disposed = false;
    this.clock = null;
    this.sectionReads = 0;
    this.handledKeys = new Set(MAPPED_KEYS);
  }

  dispatch(kind, options = {}) {
    this.calls.push(["dispatch", kind, options]);
  }

  dispatchKey(event) {
    const key = typeof event === "string" ? event : event.key === " " ? "Space" : event.shiftKey && event.key === "Tab" ? "Shift+Tab" : event.key;
    this.calls.push(["key", key]);
    return this.handledKeys.has(key);
  }

  notifyPresentation(mode) {
    this.calls.push(["presentation", mode]);
  }

  takeFrame() {
    const changed = this.pendingChanged;
    this.pendingChanged = 0;
    return { changed, versions: [...this.versions], now: this.now() };
  }

  section(name) {
    this.sectionReads += 1;
    return this.sections[name];
  }

  now() {
    return this.clock ?? performance.now() * 1000;
  }

  dispose() {
    this.calls.push(["dispose"]);
    this.disposed = true;
  }

  update(patch) {
    SECTION_NAMES.forEach((name, index) => {
      if (Object.hasOwn(patch, name)) {
        this.sections[name] = structuredClone({ ...this.sections[name], ...patch[name] });
        this.versions[index] += 1;
        this.pendingChanged |= 1 << index;
      }
    });
    this.emitFrame();
  }

  replace(sections) {
    SECTION_NAMES.forEach((name, index) => {
      this.sections[name] = structuredClone(sections[name]);
      this.versions[index] += 1;
      this.pendingChanged |= 1 << index;
    });
    this.emitFrame();
  }

  emitFrame() {
    this.dispatchEvent(new CustomEvent("frame", { detail: this.takeFrame() }));
  }

  emitEffect(detail) {
    this.dispatchEvent(new CustomEvent("effect", { detail }));
  }

  intents(kind) {
    return this.calls.filter((call) => call[0] === "dispatch" && (kind === undefined || call[1] === kind)).map((call) => call[1]);
  }
}
