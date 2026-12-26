import { ThemeAnimator } from "/web/theme_animator.mjs";
import { themeIcon } from "/web/theme_icons.mjs";
import { drawings } from "/theme-animation-drawings.mjs";

const nodes = new Map();
const library = { ...drawings };
let sequence = 0;

function mount(name, drawing) {
  const host = document.createElement("div");
  host.id = name;
  host.className = "icon";
  host.append(themeIcon(document, library[drawing]));
  document.querySelector("#stage").append(host);
  return host.firstChild;
}

export function define(more) {
  Object.assign(library, more);
}

export function reset(layout) {
  animator.reset();
  sequence = 0;
  nodes.clear();
  document.querySelector("#stage").replaceChildren();
  for (const [name, drawing] of Object.entries(layout)) {
    if (drawing === "box") {
      const box = document.createElement("div");
      box.className = "box";
      box.id = name;
      document.querySelector("#stage").append(box);
      nodes.set(name, [box]);
    } else {
      nodes.set(name, [mount(name, drawing)]);
    }
  }
}

const stage = {
  drawing: (name) => library[name],
  icon: (name) => library[name],
  iconName: (token) => token,
  holds: () => [...nodes.entries()].filter(([key]) => key.startsWith("held")).map(([, [node]]) => node),
  release() {},
  targets(slot, start, name) {
    if (name === "items") {
      return [...nodes.entries()].filter(([key]) => key.startsWith("item")).map(([, [node]]) => ({ node }));
    }
    if (nodes.has(name)) {
      return [{ node: nodes.get(name)[0] }];
    }
    const [head, part] = name.split(".");
    const found = nodes.get(head)?.[0];
    if (found === undefined) {
      return [];
    }
    if (part === undefined) {
      return [{ node: found }];
    }
    return [...found.querySelectorAll(`[data-part="${part}"]`)].map((node) => ({ node }));
  },
};

export const timings = { scripted: [] };

const view = new Proxy(window, {
  get(target, property) {
    if (property === "requestAnimationFrame") {
      return (callback) => target.requestAnimationFrame((time) => {
        timings.scripted.push(callback);
        callback(time);
      });
    }
    const value = target[property];
    return typeof value === "function" && property !== "CSS" ? value.bind(target) : value;
  },
});

export const animator = new ThemeAnimator({ view, stage });

export function chrome(visible) {
  animator.update({ give_way: false, loops: [], starts: [] }, {}, visible);
}

export function play(slot, definition, options = {}) {
  sequence += 1;
  animator.update({
    give_way: false,
    loops: options.loop ? [{ slot, static_icon: false }] : [],
    starts: options.loop ? [] : [{
      sequence, slot, direction: options.direction ?? "forwards", mirrored: options.mirrored === true,
      at_end: options.atEnd === true, from: options.from ?? "", to: options.to ?? "",
    }],
  }, { [slot]: definition });
}

const settle = () => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));

function hold(time) {
  for (const animation of document.getAnimations()) {
    animation.pause();
    animation.currentTime = time;
  }
}

export async function seek(time) {
  hold(time);
  await settle();
}

export async function playAt(slot, definition, options, time) {
  play(slot, definition, options);
  hold(time);
  await settle();
}

export async function giveWay(slot, definition) {
  animator.update({ give_way: true, loops: definition.loop ? [{ slot, static_icon: true }] : [], starts: [] },
    { [slot]: definition });
  await settle();
}

export async function finish() {
  for (const animation of document.getAnimations()) {
    animation.finish();
  }
  await settle();
}
