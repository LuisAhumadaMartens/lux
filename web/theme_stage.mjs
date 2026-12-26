import { themeIcon } from "./theme_icons.mjs";

const TRANSFORMS = new Set(["translate", "rotate", "scale"]);
const HOLDS_ITEMS = ["slot", "progress", "custom"];
const ICON_CONTROLS = Object.freeze({ playPause: "play_pause", volume: "mute", fullscreenToggle: "fullscreen" });

function contents(item) {
  if (item.localName === "button") {
    return [...item.children].flatMap((child) => {
      if (child.localName !== "slot") {
        return [child];
      }
      const assigned = child.assignedElements();
      return assigned.length > 0 ? assigned : [...child.children];
    });
  }
  if (item.localName === "input") {
    return [];
  }
  const track = item.querySelector(":scope > .track");
  return track === null ? [item] : [track];
}

function itemsOfRow(row) {
  return [...row.children].flatMap((child) => (
    HOLDS_ITEMS.some((name) => child.classList.contains(name)) ? [...child.children] : [child]
  )).filter((item) => !item.hidden && !item.classList.contains("spacer"));
}

export class ThemeStage {
  #document;
  #root;
  #parts;
  #controlIcon;
  #region;
  #holds;
  #icons;
  #decorations;
  #iconName;
  #feedback = null;
  #errorIcon = null;
  #errorDrawing;
  #backdrops = new Map();
  #layers = new Map();

  constructor({ document, root, parts, controlIcon, region, holds, icon, decoration, iconName }) {
    this.#document = document;
    this.#root = root;
    this.#parts = parts;
    this.#controlIcon = controlIcon;
    this.#region = region;
    this.#holds = holds;
    this.#icons = icon;
    this.#decorations = decoration;
    this.#iconName = iconName;
  }

  drawing(name) {
    return this.#decorations(name) ?? this.#icons(name);
  }

  icon(name) {
    return this.#icons(name);
  }

  iconName(token) {
    return this.#iconName(token);
  }

  holds() {
    return this.#holds();
  }

  targets(slot, start, name, definition) {
    if (name.startsWith("region.")) {
      const region = this.#region(name.slice("region.".length));
      return region === null || region.hidden ? [] : [this.#regionTarget(region, name, definition)];
    }
    if (name === "items") {
      return [...this.#root.querySelectorAll(".region > .row")].flatMap(itemsOfRow)
        .map((node) => ({ node, drawn: contents(node) }));
    }
    if (name === "track") {
      return [{ node: this.#parts.track }];
    }
    if (name.startsWith("decoration.")) {
      const node = this.#decoration(slot, start, name.slice("decoration.".length));
      return node === null ? [] : [{ node }];
    }
    if (name === "icon" || name.startsWith("icon.")) {
      const icon = this.#icon(slot, start);
      if (icon === null) {
        return [];
      }
      if (name === "icon") {
        return [{ node: icon }];
      }
      const part = name.slice("icon.".length);
      return [...icon.querySelectorAll("[data-part]")]
        .filter((node) => node.getAttribute("data-part") === part)
        .map((node) => ({ node }));
    }
    return [];
  }

  release(slot) {
    for (const node of this.#layers.get(slot) ?? []) {
      node.remove();
    }
    this.#layers.delete(slot);
    if (slot === "seek") {
      this.#feedback?.remove();
      this.#feedback = null;
    }
  }

  showError(shown) {
    const drawing = shown ? this.#icons("error") : undefined;
    if (drawing === this.#errorDrawing) {
      return;
    }
    this.#errorDrawing = drawing;
    this.#errorIcon?.remove();
    this.#errorIcon = null;
    const picture = drawing === undefined ? null : this.#picture("error");
    if (picture !== null) {
      this.#errorIcon = this.#element("error-icon icon");
      this.#errorIcon.setAttribute("data-drawn", "");
      this.#errorIcon.append(picture);
      this.#parts.error.prepend(this.#errorIcon);
    }
  }

  #element(className) {
    const node = this.#document.createElement("div");
    node.className = className;
    node.setAttribute("aria-hidden", "true");
    return node;
  }

  #picture(name) {
    return themeIcon(this.#document, this.#icons(name));
  }

  #regionTarget(region, name, definition) {
    const moves = definition.tracks.some((track) => track.target === name && TRANSFORMS.has(track.property));
    if (!moves) {
      return { node: region };
    }
    const backdrop = this.#backdrop(region);
    const items = [...region.querySelectorAll(":scope > .row")].flatMap(itemsOfRow);
    return {
      node: region,
      drawn: [backdrop.node, ...region.querySelectorAll(":scope > .decoration"), ...items.flatMap(contents)],
      restore: () => {
        backdrop.users -= 1;
        if (backdrop.users === 0) {
          const glass = backdrop.node.querySelector(":scope > .glass");
          if (glass !== null) {
            region.prepend(glass);
          }
          backdrop.node.remove();
          region.removeAttribute("data-backdrop");
          this.#backdrops.delete(region);
        }
      },
    };
  }

  #backdrop(region) {
    let backdrop = this.#backdrops.get(region);
    if (backdrop === undefined) {
      backdrop = { node: this.#element("region-backdrop"), users: 0 };
      const glass = region.querySelector(":scope > .glass");
      if (glass !== null) {
        backdrop.node.append(glass);
      }
      region.setAttribute("data-backdrop", "");
      region.prepend(backdrop.node);
      this.#backdrops.set(region, backdrop);
    }
    backdrop.users += 1;
    return backdrop;
  }

  #icon(slot, start) {
    if (slot === "loading" || slot === "buffering") {
      return this.#parts.spinner.querySelector(":scope > svg");
    }
    if (slot === "seek") {
      return this.#seekFeedback(start)?.querySelector(":scope > svg") ?? null;
    }
    if (slot === "error") {
      return this.#errorIcon?.querySelector(":scope > svg") ?? null;
    }
    if (slot === "captionsToggle") {
      return this.#root.querySelector("button[data-control] .icon[data-icon=\"icon.captions\"] > svg");
    }
    return this.#controlIcon(ICON_CONTROLS[slot])?.querySelector(":scope > svg") ?? null;
  }

  #seekFeedback(start) {
    if (this.#feedback === null) {
      const picture = this.#picture(start.mirrored ? "seek_back" : "seek_forward");
      if (picture === null) {
        return null;
      }
      this.#feedback = this.#element("seek-feedback");
      this.#feedback.setAttribute("data-side", start.mirrored ? "back" : "forward");
      this.#feedback.append(picture);
      this.#root.append(this.#feedback);
    }
    return this.#feedback;
  }

  #decoration(slot, start, name) {
    const loading = slot === "loading" || slot === "buffering";
    const host = loading ? this.#parts.spinner : slot === "seek" ? this.#seekFeedback(start) : null;
    if (host === null) {
      return null;
    }
    const drawing = this.#decorations(name);
    const picture = themeIcon(this.#document, drawing);
    if (picture === null) {
      return null;
    }
    const icon = this.#icons(slot === "seek" ? "seek_forward" : "spinner");
    const layer = this.#element("decoration-layer");
    picture.style.setProperty("width", `${drawing.view_box[2] / (icon?.view_box[2] ?? drawing.view_box[2]) * 100}%`);
    picture.style.setProperty("height", `${drawing.view_box[3] / (icon?.view_box[3] ?? drawing.view_box[3]) * 100}%`);
    layer.append(picture);
    host.append(layer);
    this.#layers.set(slot, [...(this.#layers.get(slot) ?? []), layer]);
    return picture;
  }
}
