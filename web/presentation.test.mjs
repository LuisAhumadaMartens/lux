import assert from "node:assert/strict";
import test from "node:test";
import { FullscreenMode, isPhone, orientationLockFor, PresentationController, resolveFullscreenMode } from "./presentation.mjs";

const capable = { element: true, pseudo: true, nativeVideo: true };

test("auto picks element fullscreen where the browser has it", () => {
  assert.equal(resolveFullscreenMode({ ...capable }), FullscreenMode.ELEMENT);
  assert.equal(resolveFullscreenMode({ preference: "auto", element: true, pseudo: false, nativeVideo: false }), FullscreenMode.ELEMENT);
});

test("auto prefers native video on phones and preserves the tablet fallback", () => {
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: true, phone: true }), FullscreenMode.NATIVE_VIDEO);
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: false, phone: true }), FullscreenMode.PSEUDO);
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: true }), FullscreenMode.PSEUDO);
  const canvas = setup({ phone: false, doc: { fullscreenEnabled: false }, visible: false });
  assert.equal(canvas.controller.fullscreenMode, "pseudo");
});

test("auto offers nothing when no fullscreen exists", () => {
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: false }), null);
  assert.equal(resolveFullscreenMode({ element: false, pseudo: false, nativeVideo: true }), null);
});

test("a preference wins where it is supported and falls back to auto where it is not", () => {
  assert.equal(resolveFullscreenMode({ ...capable, preference: "pseudo" }), FullscreenMode.PSEUDO);
  assert.equal(resolveFullscreenMode({ ...capable, preference: "native_video" }), FullscreenMode.NATIVE_VIDEO);
  assert.equal(resolveFullscreenMode({ ...capable, preference: "element" }), FullscreenMode.ELEMENT);
  assert.equal(resolveFullscreenMode({ element: true, pseudo: false, nativeVideo: false, preference: "pseudo" }), FullscreenMode.ELEMENT);
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: true, preference: "element" }), FullscreenMode.PSEUDO);
  assert.equal(resolveFullscreenMode({ ...capable, preference: "unknown" }), FullscreenMode.ELEMENT);
});

test("native video fullscreen is never chosen during an ad break", () => {
  assert.equal(resolveFullscreenMode({ ...capable, preference: "native_video", adActive: true }), FullscreenMode.ELEMENT);
  assert.equal(resolveFullscreenMode({ element: false, pseudo: true, nativeVideo: true, preference: "native_video", adActive: true }), FullscreenMode.PSEUDO);
});

class Style {
  declarations = new Map();

  getPropertyValue(property) {
    return this.declarations.get(property)?.value ?? "";
  }

  getPropertyPriority(property) {
    return this.declarations.get(property)?.priority ?? "";
  }

  setProperty(property, value, priority = "") {
    if (value === "") {
      this.declarations.delete(property);
    } else {
      this.declarations.set(property, { value, priority });
    }
  }
}

class Frame extends EventTarget {
  open = false;
  attributes = new Map();

  setAttribute(name, value) {
    this.attributes.set(name, value);
  }

  removeAttribute(name) {
    this.attributes.delete(name);
  }

  showModal() {
    if (this.open) {
      throw new DOMException("open", "InvalidStateError");
    }
    this.open = true;
  }

  close() {
    if (!this.open) {
      return;
    }
    this.open = false;
    queueMicrotask(() => this.dispatchEvent(new Event("close")));
  }
}

class Video extends EventTarget {
  disablePictureInPicture = true;
  videoWidth = 1920;
  videoHeight = 1080;
  autoPictureInPicture = false;
  entered = 0;

  requestPictureInPicture() {
    this.entered += 1;
    this.owner.pictureInPictureElement = this;
    this.dispatchEvent(new Event("enterpictureinpicture"));
    return Promise.resolve({});
  }

  webkitEnterFullscreen() {
    this.dispatchEvent(new Event("webkitbeginfullscreen"));
  }

  webkitExitFullscreen() {
    this.dispatchEvent(new Event("webkitendfullscreen"));
  }
}

class Box {
  parentNode = null;
  children = [];
  style = new Style();

  append(child) {
    this.insertBefore(child, null);
  }

  insertBefore(child, next) {
    child.parentNode?.children.splice(child.parentNode.children.indexOf(child), 1);
    const index = next === null ? this.children.length : this.children.indexOf(next);
    this.children.splice(index, 0, child);
    child.parentNode = this;
  }

  get nextSibling() {
    const siblings = this.parentNode?.children ?? [];
    return siblings[siblings.indexOf(this) + 1] ?? null;
  }
}

class DocumentWindow extends EventTarget {
  document = { body: new Box() };
  closed = false;

  close() {
    if (this.closed) {
      return;
    }
    this.closed = true;
    this.dispatchEvent(new Event("pagehide"));
  }
}

function canvasSurface() {
  const surface = new Box();
  const canvas = new Box();
  const spinner = new Box();
  surface.append(canvas);
  surface.append(spinner);
  canvas.getBoundingClientRect = () => ({ width: 640.4, height: 359.6 });
  canvas.style.setProperty("width", "50%", "important");
  return { surface, canvas, spinner };
}

function setup({ prefixed = false, settings = {}, doc = {}, orientation = {}, portrait = false, phone = true, session = true, ad = false, visible = true, canvas = null, documentPip = false } = {}) {
  const host = new EventTarget();
  host.isConnected = true;
  host.getBoundingClientRect = () => ({ width: 640, height: 360 });
  const frame = new Frame();
  frame.getBoundingClientRect = () => ({ width: 1024, height: 768 });
  const video = new Video();
  const style = new Style();
  const document = Object.assign(new EventTarget(), {
    documentElement: { style },
    onfullscreenchange: null,
    fullscreenEnabled: true,
    fullscreenElement: null,
    pictureInPictureEnabled: true,
    pictureInPictureElement: null,
    visibilityState: "visible",
    exitFullscreen() {
      this.fullscreenElement = null;
      this.dispatchEvent(new Event("fullscreenchange"));
      return Promise.resolve();
    },
    exitPictureInPicture() {
      this.pictureInPictureElement = null;
      video.dispatchEvent(new Event("leavepictureinpicture"));
      return Promise.resolve();
    },
  }, doc);
  if (prefixed) {
    delete document.onfullscreenchange;
  }
  video.owner = document;
  host.getRootNode = () => document;
  video.getRootNode = () => document;
  host.addEventListener("fullscreenchange", (event) => document.dispatchEvent(new Event(event.type)));
  const locks = [];
  const handlers = new Map();
  const queries = [];
  const frames = [];
  const timers = new Map();
  class Element {}
  Element.prototype.requestFullscreen = () => {};
  Element.prototype.webkitRequestFullscreen = () => {};
  const win = {
    Element,
    setTimeout(callback, delay) {
      timers.set(callback, delay);
      return callback;
    },
    clearTimeout(callback) { timers.delete(callback); },
    screen: {
      orientation: {
        lock: (type) => {
          locks.push(["lock", type]);
          return orientation.reject ? Promise.reject(new Error("denied")) : Promise.resolve();
        },
        unlock: () => locks.push(["unlock"]),
      },
    },
    navigator: session ? { mediaSession: { setActionHandler: (name, handler) => handlers.set(name, handler) } } : {},
    matchMedia: () => {
      const query = new EventTarget();
      query.matches = portrait;
      queries.push(query);
      return query;
    },
    requestAnimationFrame: (callback) => frames.push(callback),
  };
  const windows = [];
  if (documentPip) {
    win.documentPictureInPicture = {
      requestWindow: async (options) => {
        const pip = new DocumentWindow();
        pip.options = options;
        windows.push(pip);
        return pip;
      },
    };
  }
  if (orientation.absent) {
    delete win.screen.orientation.lock;
  }
  const reports = [];
  const events = [];
  const intents = [];
  const hints = [];
  const controller = new PresentationController({
    host,
    frame,
    frameLabelledBy: "root",
    video,
    canvas,
    setting: (key) => settings[key],
    adActive: () => ad,
    videoVisible: () => visible,
    requestElement: async () => {
      await win.Element.prototype.requestFullscreen?.();
      document.fullscreenElement = host;
      document.dispatchEvent(new Event("fullscreenchange"));
    },
    report: (presentation) => reports.push(presentation),
    emit: (type, detail) => events.push([type, detail]),
    intent: (kind) => intents.push(kind),
    hint: (visibleNow) => hints.push(visibleNow),
    phone: () => phone,
    document,
    window: win,
  });
  const flush = () => {
    while (frames.length > 0) {
      frames.shift()();
    }
  };
  const setAd = (active) => {
    ad = active;
    controller.updateAdBreak();
  };
  return { controller, host, frame, video, style, document, win, windows, locks, handlers, queries, reports, events, intents, hints, flush, timers, setAd };
}

test("element fullscreen is reported, resized once and left through the document", async () => {
  const t = setup({});
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.flush();
  assert.deepEqual(t.reports, ["fullscreen"]);
  assert.equal(t.controller.fullscreen, true);
  assert.equal(t.controller.fullscreenMode, "element");
  assert.deepEqual(t.events, [["presentationresize", { presentation: "fullscreen", fullscreenMode: "element", width: 640, height: 360 }]]);
  await t.controller.exitFullscreen();
  t.flush();
  assert.deepEqual(t.reports, ["fullscreen", "inline"]);
  assert.equal(t.events.length, 2);
  assert.deepEqual(t.events[1], ["presentationresize", { presentation: "inline", fullscreenMode: null, width: 640, height: 360 }]);
});

test("the prefixed API is used where the standard one is missing", async () => {
  const t = setup({ prefixed: true, doc: { fullscreenEnabled: undefined, webkitFullscreenEnabled: true } });
  t.controller.attach();
  assert.equal(t.controller.fullscreenMode, "element");
  await t.controller.enterFullscreen();
  t.document.webkitFullscreenElement = t.document.fullscreenElement;
  t.document.fullscreenElement = undefined;
  t.document.dispatchEvent(new Event("webkitfullscreenchange"));
  assert.equal(t.controller.fullscreen, true);
  assert.equal(t.reports.at(-1), "fullscreen");
});

test("pseudo-fullscreen locks scrolling, opens the frame as a dialog and restores everything on exit", async () => {
  const t = setup({ prefixed: true, settings: { "ui.fullscreen.mode": "pseudo" } });
  t.style.setProperty("overflow-y", "scroll", "important");
  t.style.setProperty("overscroll-behavior-x", "contain");
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.flush();
  assert.equal(t.frame.open, true);
  assert.equal(t.frame.attributes.get("data-fullscreen"), "pseudo");
  assert.equal(t.frame.attributes.get("role"), "dialog");
  assert.equal(t.frame.attributes.get("aria-modal"), "true");
  assert.equal(t.frame.attributes.get("aria-labelledby"), "root");
  assert.equal(t.style.getPropertyValue("overflow-y"), "hidden");
  assert.equal(t.style.getPropertyValue("overscroll-behavior-x"), "none");
  assert.equal(t.controller.fullscreenMode, "pseudo");
  assert.deepEqual(t.reports, ["fullscreen"]);
  assert.deepEqual(t.events, [["presentationresize", { presentation: "fullscreen", fullscreenMode: "pseudo", width: 1024, height: 768 }]]);
  await t.controller.exitFullscreen();
  await Promise.resolve();
  t.flush();
  assert.equal(t.frame.open, false);
  assert.equal(t.frame.attributes.has("data-fullscreen"), false);
  assert.equal(t.frame.attributes.get("role"), "presentation");
  assert.equal(t.frame.attributes.has("aria-labelledby"), false);
  assert.equal(t.style.getPropertyValue("overflow-y"), "scroll");
  assert.equal(t.style.getPropertyPriority("overflow-y"), "important");
  assert.equal(t.style.getPropertyValue("overscroll-behavior-x"), "contain");
  assert.equal(t.style.getPropertyPriority("overscroll-behavior-x"), "");
  assert.deepEqual(t.reports, ["fullscreen", "inline"]);
  assert.deepEqual(t.events[1], ["presentationresize", { presentation: "inline", fullscreenMode: null, width: 640, height: 360 }]);
  assert.equal(t.controller.fullscreen, false);
});

test("the browser closing the dialog with Escape reports the page as inline", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "pseudo" } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.frame.close();
  await Promise.resolve();
  t.flush();
  assert.equal(t.style.declarations.size, 0);
  assert.deepEqual(t.reports, ["fullscreen", "inline"]);
});

test("a dialog that cannot open restores the page and rejects", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "pseudo" } });
  t.frame.showModal = () => {
    throw new DOMException("detached", "InvalidStateError");
  };
  t.style.setProperty("overflow-x", "auto");
  t.controller.attach();
  await assert.rejects(t.controller.enterFullscreen(), { name: "InvalidStateError" });
  assert.equal(t.style.getPropertyValue("overflow-x"), "auto");
  assert.equal(t.controller.fullscreen, false);
});

test("a request with no available mode rejects", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.frame.showModal = undefined;
  t.video.webkitEnterFullscreen = undefined;
  t.controller.attach();
  assert.equal(t.controller.fullscreenMode, null);
  await assert.rejects(t.controller.enterFullscreen(), { name: "NotSupportedError" });
});

test("native video fullscreen follows the begin and end events of the video", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "native_video" } });
  t.controller.attach();
  assert.equal(t.controller.fullscreenMode, "native-video");
  await t.controller.enterFullscreen();
  t.flush();
  assert.equal(t.controller.fullscreen, true);
  assert.deepEqual(t.reports, ["fullscreen"]);
  await t.controller.exitFullscreen();
  t.flush();
  assert.deepEqual(t.reports, ["fullscreen", "inline"]);
  assert.deepEqual(t.events.map(([, detail]) => detail.presentation), ["fullscreen", "inline"]);
});

test("native video fullscreen is skipped during an ad break", () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "native_video" }, ad: true });
  assert.equal(t.controller.fullscreenMode, "element");
});

test("the landscape lock is requested on entry and released on exit", async () => {
  const t = setup({ settings: { "ui.fullscreen.lock_orientation": "landscape" } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  await Promise.resolve();
  assert.deepEqual(t.locks, [["lock", "landscape"]]);
  await t.controller.exitFullscreen();
  assert.deepEqual(t.locks, [["lock", "landscape"], ["unlock"]]);
});

test("the lock follows the video shape under the content setting", async () => {
  const wide = setup({ settings: { "ui.fullscreen.lock_orientation": "content" } });
  wide.controller.attach();
  await wide.controller.enterFullscreen();
  await Promise.resolve();
  assert.deepEqual(wide.locks, [["lock", "landscape"]]);
  const tall = setup({ settings: { "ui.fullscreen.lock_orientation": "content" } });
  tall.video.videoWidth = 720;
  tall.video.videoHeight = 1280;
  tall.controller.attach();
  await tall.controller.enterFullscreen();
  await Promise.resolve();
  assert.deepEqual(tall.locks, [["lock", "portrait"]]);
  const forced = setup({ settings: { "ui.fullscreen.lock_orientation": "landscape" } });
  forced.video.videoWidth = 720;
  forced.video.videoHeight = 1280;
  forced.controller.attach();
  await forced.controller.enterFullscreen();
  assert.deepEqual(forced.locks, [["lock", "landscape"]]);
});

test("a video that changes shape in fullscreen relocks under the content setting only", async () => {
  const t = setup({ settings: { "ui.fullscreen.lock_orientation": "content" } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  await Promise.resolve();
  t.video.dispatchEvent(new Event("resize"));
  assert.deepEqual(t.locks, [["lock", "landscape"]]);
  t.video.videoWidth = 720;
  t.video.videoHeight = 1280;
  t.video.dispatchEvent(new Event("resize"));
  await Promise.resolve();
  assert.deepEqual(t.locks, [["lock", "landscape"], ["lock", "portrait"]]);
  await t.controller.exitFullscreen();
  assert.deepEqual(t.locks.at(-1), ["unlock"]);
  const fixed = setup({ settings: { "ui.fullscreen.lock_orientation": "landscape" } });
  fixed.controller.attach();
  await fixed.controller.enterFullscreen();
  await Promise.resolve();
  fixed.video.videoWidth = 720;
  fixed.video.videoHeight = 1280;
  fixed.video.dispatchEvent(new Event("resize"));
  assert.deepEqual(fixed.locks, [["lock", "landscape"]]);
});

test("a resize outside fullscreen never locks", () => {
  const t = setup({ settings: { "ui.fullscreen.lock_orientation": "content" } });
  t.controller.attach();
  t.video.dispatchEvent(new Event("resize"));
  assert.deepEqual(t.locks, []);
});

test("only phones are locked, whatever the setting", async () => {
  for (const preference of ["landscape", "content"]) {
    const t = setup({ settings: { "ui.fullscreen.lock_orientation": preference }, phone: false });
    t.controller.attach();
    await t.controller.enterFullscreen();
    await Promise.resolve();
    assert.deepEqual(t.locks, []);
  }
});

test("orientationLockFor maps each preference and treats an unknown shape as landscape", () => {
  assert.equal(orientationLockFor("none", 1920, 1080), null);
  assert.equal(orientationLockFor("unknown", 1920, 1080), null);
  assert.equal(orientationLockFor("landscape", 720, 1280), "landscape");
  assert.equal(orientationLockFor("content", 1080, 1080), "landscape");
  assert.equal(orientationLockFor("content", 720, 1280), "portrait");
  assert.equal(orientationLockFor("content", 0, 0), "landscape");
});

test("a phone has a coarse primary pointer and a short side under 600 CSS pixels", () => {
  const win = (coarse, width, height) => ({ matchMedia: () => ({ matches: coarse }), screen: { width, height } });
  assert.equal(isPhone(win(true, 390, 844)), true);
  assert.equal(isPhone(win(true, 844, 390)), true);
  assert.equal(isPhone(win(true, 820, 1180)), false);
  assert.equal(isPhone(win(false, 390, 844)), false);
  assert.equal(isPhone({ matchMedia: () => ({ matches: true }) }), false);
  assert.equal(isPhone({ screen: { width: 390, height: 844 } }), false);
  assert.equal(isPhone({}), false);
});

test("no lock is requested unless the setting asks for one or the platform has none", async () => {
  const none = setup({ settings: { "ui.fullscreen.lock_orientation": "none" } });
  none.controller.attach();
  await none.controller.enterFullscreen();
  assert.deepEqual(none.locks, []);
  const absent = setup({ settings: { "ui.fullscreen.lock_orientation": "landscape" }, orientation: { absent: true } });
  absent.controller.attach();
  await absent.controller.enterFullscreen();
  assert.deepEqual(absent.locks, []);
});

test("a refused lock leaves the orientation alone and the rotate hint shows in portrait", async () => {
  const t = setup({
    settings: { "ui.fullscreen.mode": "pseudo", "ui.fullscreen.lock_orientation": "landscape" },
    orientation: { reject: true },
    portrait: true,
  });
  t.controller.attach();
  await t.controller.enterFullscreen();
  await Promise.resolve();
  await Promise.resolve();
  assert.equal(t.hints.at(-1), true);
  await t.controller.exitFullscreen();
  assert.equal(t.hints.at(-1), false);
  assert.deepEqual(t.locks, [["lock", "landscape"]]);
});

test("the rotate hint follows the orientation and stays away from a portrait video or a held lock", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "pseudo" }, portrait: true });
  t.controller.attach();
  await t.controller.enterFullscreen();
  assert.equal(t.hints.at(-1), true);
  t.queries[0].matches = false;
  t.queries[0].dispatchEvent(new Event("change"));
  assert.equal(t.hints.at(-1), false);
  t.queries[0].matches = true;
  t.video.videoWidth = 720;
  t.video.videoHeight = 1280;
  t.queries[0].dispatchEvent(new Event("change"));
  assert.equal(t.hints.at(-1), false);
  const locked = setup({ settings: { "ui.fullscreen.mode": "pseudo", "ui.fullscreen.lock_orientation": "landscape" }, portrait: true });
  locked.controller.attach();
  await locked.controller.enterFullscreen();
  await Promise.resolve();
  await Promise.resolve();
  assert.equal(locked.hints.at(-1), false);
});

test("only the latest transition raises a resize event", async () => {
  const t = setup({});
  t.controller.attach();
  await t.controller.enterFullscreen();
  await t.controller.exitFullscreen();
  t.flush();
  assert.deepEqual(t.events.map(([, detail]) => detail.presentation), ["inline"]);
});

test("release leaves pseudo-fullscreen and drops the scroll lock", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "pseudo", "ui.pip.auto_enter": true } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.controller.release();
  assert.equal(t.frame.open, false);
  assert.equal(t.style.declarations.size, 0);
  assert.equal(t.reports.at(-1), "inline");
  assert.equal(t.video.autoPictureInPicture, false);
  assert.equal(t.handlers.get("enterpictureinpicture"), null);
});

test("picture-in-picture is available only when the setting, the browser and the video allow it", () => {
  const allowed = setup({ settings: { "ui.pip.enabled": true } });
  assert.equal(allowed.controller.pictureInPictureAvailable, true);
  assert.equal(allowed.video.disablePictureInPicture, false);
  const off = setup({ settings: { "ui.pip.enabled": false } });
  assert.equal(off.controller.pictureInPictureAvailable, false);
  assert.equal(off.video.disablePictureInPicture, true);
  const unsupported = setup({ doc: { pictureInPictureEnabled: false } });
  assert.equal(unsupported.controller.pictureInPictureAvailable, false);
  const hidden = setup({ visible: false });
  assert.equal(hidden.controller.pictureInPictureAvailable, false);
});

test("entering and leaving picture-in-picture is reported from the video events", async () => {
  const t = setup({});
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  assert.equal(t.controller.pictureInPicture, true);
  assert.equal(t.controller.presentation, "picture_in_picture");
  assert.deepEqual(t.reports, ["picture_in_picture"]);
  await t.controller.enterPictureInPicture();
  assert.equal(t.video.entered, 1);
  await t.controller.exitPictureInPicture();
  assert.equal(t.controller.pictureInPicture, false);
  assert.deepEqual(t.reports, ["picture_in_picture", "inline"]);
  await t.controller.exitPictureInPicture();
  assert.equal(t.reports.length, 2);
});

test("the canvas path offers document picture-in-picture when the browser has it", () => {
  assert.equal(setup({ visible: false, canvas: canvasSurface().canvas, documentPip: true })
    .controller.pictureInPictureAvailable, true);
  assert.equal(setup({ visible: false, canvas: canvasSurface().canvas })
    .controller.pictureInPictureAvailable, false);
  assert.equal(setup({ visible: false, documentPip: true }).controller.pictureInPictureAvailable, false);
  assert.equal(setup({ visible: false, canvas: canvasSurface().canvas, documentPip: true,
    settings: { "ui.pip.enabled": false } }).controller.pictureInPictureAvailable, false);
  assert.equal(setup({ canvas: canvasSurface().canvas, documentPip: true, doc: { pictureInPictureEnabled: false } })
    .controller.pictureInPictureAvailable, false);
});

test("the canvas moves into a document picture-in-picture window and back", async () => {
  const { surface, canvas, spinner } = canvasSurface();
  const t = setup({ visible: false, canvas, documentPip: true });
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  const [pip] = t.windows;
  assert.deepEqual(pip.options, { width: 640, height: 360 });
  assert.equal(canvas.parentNode, pip.document.body);
  assert.equal(pip.document.body.style.getPropertyValue("margin"), "0");
  assert.equal(canvas.style.getPropertyValue("width"), "100vw");
  assert.equal(canvas.style.getPropertyValue("object-fit"), "contain");
  assert.equal(t.controller.pictureInPicture, true);
  assert.equal(t.video.entered, 0);
  assert.deepEqual(t.reports, ["picture_in_picture"]);
  await t.controller.enterPictureInPicture();
  assert.equal(t.windows.length, 1);
  await t.controller.exitPictureInPicture();
  assert.equal(pip.closed, true);
  assert.deepEqual(surface.children, [canvas, spinner]);
  assert.equal(canvas.style.getPropertyValue("width"), "50%");
  assert.equal(canvas.style.getPropertyPriority("width"), "important");
  assert.equal(canvas.style.getPropertyValue("object-fit"), "");
  assert.deepEqual(t.reports, ["picture_in_picture", "inline"]);
});

test("closing the document picture-in-picture window returns the canvas", async () => {
  const { surface, canvas, spinner } = canvasSurface();
  const t = setup({ visible: false, canvas, documentPip: true });
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  t.windows[0].close();
  assert.deepEqual(surface.children, [canvas, spinner]);
  assert.equal(t.controller.pictureInPicture, false);
  assert.deepEqual(t.reports, ["picture_in_picture", "inline"]);
});

test("fullscreen entry closes the document picture-in-picture window first", async () => {
  const { surface, canvas } = canvasSurface();
  const t = setup({ visible: false, canvas, documentPip: true });
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  await t.controller.enterFullscreen();
  assert.equal(t.windows[0].closed, true);
  assert.equal(canvas.parentNode, surface);
  assert.equal(t.controller.fullscreen, true);
  assert.equal(t.reports.at(-1), "fullscreen");
});

test("detaching closes the document picture-in-picture window without a report", async () => {
  const { surface, canvas } = canvasSurface();
  const t = setup({ visible: false, canvas, documentPip: true });
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  t.controller.detach();
  assert.equal(t.windows[0].closed, true);
  assert.equal(canvas.parentNode, surface);
  assert.deepEqual(t.reports, ["picture_in_picture"]);
});

test("a window that opens after detaching is closed again", async () => {
  const { surface, canvas } = canvasSurface();
  const t = setup({ visible: false, canvas, documentPip: true });
  t.controller.attach();
  const entering = t.controller.enterPictureInPicture();
  t.controller.detach();
  await entering;
  assert.equal(t.windows[0].closed, true);
  assert.equal(canvas.parentNode, surface);
  assert.deepEqual(t.reports, []);
});

test("a request while picture-in-picture is unavailable rejects", async () => {
  const t = setup({ settings: { "ui.pip.enabled": false } });
  t.controller.attach();
  await assert.rejects(t.controller.enterPictureInPicture(), { name: "NotSupportedError" });
});

test("fullscreen entry leaves picture-in-picture first and fullscreen changes during it are not reported", async () => {
  const t = setup({});
  t.controller.attach();
  await t.controller.enterPictureInPicture();
  t.document.fullscreenElement = t.host;
  t.document.dispatchEvent(new Event("fullscreenchange"));
  assert.deepEqual(t.reports, ["picture_in_picture"]);
  t.document.fullscreenElement = null;
  await t.controller.enterFullscreen();
  assert.equal(t.document.pictureInPictureElement, null);
  assert.equal(t.controller.fullscreen, true);
  assert.equal(t.reports.at(-1), "fullscreen");
});

test("automatic entry registers the media session action and sends background intents", () => {
  const t = setup({ settings: { "ui.pip.auto_enter": true } });
  t.controller.attach();
  assert.equal(t.video.autoPictureInPicture, true);
  const handler = t.handlers.get("enterpictureinpicture");
  handler({ enterPictureInPictureReason: "useraction" });
  assert.deepEqual(t.intents, ["ENTER_PIP"]);
  t.document.visibilityState = "hidden";
  t.document.dispatchEvent(new Event("visibilitychange"));
  handler({ enterPictureInPictureReason: "contentoccluded" });
  t.document.visibilityState = "visible";
  t.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual(t.intents, ["ENTER_PIP", "APP_BACKGROUNDED", "APP_BACKGROUNDED", "APP_FOREGROUNDED"]);
  t.controller.detach();
  assert.equal(t.video.autoPictureInPicture, false);
  assert.equal(t.handlers.get("enterpictureinpicture"), null);
  handler({ enterPictureInPictureReason: "useraction" });
  assert.equal(t.intents.length, 4);
});

test("a disconnected player stays opted out until it reconnects", () => {
  const t = setup({ settings: { "ui.pip.auto_enter": true } });
  t.controller.attach();
  t.host.isConnected = false;
  t.controller.release();
  t.controller.refresh();
  t.document.visibilityState = "hidden";
  t.document.dispatchEvent(new Event("visibilitychange"));
  assert.equal(t.video.autoPictureInPicture, false);
  assert.equal(t.handlers.get("enterpictureinpicture"), null);
  assert.deepEqual(t.intents, []);
  t.host.isConnected = true;
  t.controller.refresh();
  assert.equal(t.video.autoPictureInPicture, true);
  assert.equal(typeof t.handlers.get("enterpictureinpicture"), "function");
});

test("automatic entry reads the live setting when the browser sends an action", () => {
  const settings = { "ui.pip.auto_enter": false };
  const t = setup({ settings });
  t.controller.attach();
  settings["ui.pip.auto_enter"] = true;
  t.document.visibilityState = "hidden";
  t.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual(t.intents, ["APP_BACKGROUNDED"]);
  const handler = t.handlers.get("enterpictureinpicture");
  assert.equal(t.video.autoPictureInPicture, true);

  settings["ui.pip.auto_enter"] = false;
  handler({ enterPictureInPictureReason: "contentoccluded" });
  t.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual(t.intents, ["APP_BACKGROUNDED"]);
  assert.equal(t.video.autoPictureInPicture, false);
  assert.equal(t.handlers.get("enterpictureinpicture"), null);
});

test("detaching another controller preserves the current media session action", () => {
  const first = setup({ settings: { "ui.pip.auto_enter": true } });
  const second = setup({ settings: { "ui.pip.auto_enter": true } });
  const optedOut = setup({});
  second.win.navigator.mediaSession = first.win.navigator.mediaSession;
  optedOut.win.navigator.mediaSession = first.win.navigator.mediaSession;
  first.controller.attach();
  const supersededHandler = first.handlers.get("enterpictureinpicture");
  second.controller.attach();
  const currentHandler = first.handlers.get("enterpictureinpicture");
  optedOut.controller.attach();
  optedOut.controller.detach();
  assert.equal(first.handlers.get("enterpictureinpicture"), currentHandler);
  first.controller.detach();
  assert.equal(first.handlers.get("enterpictureinpicture"), currentHandler);
  supersededHandler();
  currentHandler();
  assert.deepEqual(first.intents, []);
  assert.deepEqual(second.intents, ["ENTER_PIP"]);
  second.controller.detach();
  assert.equal(first.handlers.get("enterpictureinpicture"), null);
});

test("without the setting no intent is sent when the tab goes to the background", () => {
  const t = setup({ settings: { "ui.pip.auto_enter": false } });
  t.controller.attach();
  assert.equal(t.video.autoPictureInPicture, false);
  assert.equal(t.handlers.get("enterpictureinpicture") ?? null, null);
  t.document.visibilityState = "hidden";
  t.document.dispatchEvent(new Event("visibilitychange"));
  assert.deepEqual(t.intents, []);
});

test("a browser without a media session or with an unknown action still attaches", () => {
  const none = setup({ settings: { "ui.pip.auto_enter": true }, session: false });
  none.controller.attach();
  none.controller.refresh();
  none.controller.detach();
  const throwing = setup({ settings: { "ui.pip.auto_enter": true } });
  throwing.win.navigator.mediaSession.setActionHandler = () => {
    throw new TypeError("unsupported action");
  };
  throwing.controller.attach();
  throwing.controller.detach();
});

test("detaching removes every listener", async () => {
  const t = setup({});
  t.controller.attach();
  t.controller.detach();
  t.document.fullscreenElement = t.host;
  t.document.dispatchEvent(new Event("fullscreenchange"));
  t.video.dispatchEvent(new Event("enterpictureinpicture"));
  assert.deepEqual(t.reports, []);
});

test("sync reports the current mode, forced or only when it changed", async () => {
  const t = setup({});
  t.controller.attach();
  t.controller.sync(false);
  assert.deepEqual(t.reports, []);
  t.controller.sync(true);
  assert.deepEqual(t.reports, ["inline"]);
});

test("an enabled flag needs its matching element method and canvas cannot enter native video", () => {
  const t = setup({ visible: false });
  t.win.Element.prototype.requestFullscreen = undefined;
  assert.equal(t.controller.fullscreenMode, "pseudo");
  t.document.webkitFullscreenEnabled = true;
  assert.equal(t.controller.fullscreenMode, "element");
});

test("a phone falls back to its dialog if native fullscreen refuses the request", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.video.webkitEnterFullscreen = () => { throw new DOMException("gesture", "NotAllowedError"); };
  t.controller.attach();
  await t.controller.enterFullscreen();
  assert.equal(t.controller.fullscreenMode, "pseudo");
});

test("an active native session hands off to the ad dialog, then restores on native confirmation", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  const modes = [];
  t.host.addEventListener("fullscreenchange", () => modes.push(t.controller.fullscreenMode));
  t.controller.attach();
  await t.controller.enterFullscreen();
  assert.equal(t.controller.fullscreenMode, "native-video");
  t.setAd(true);
  assert.equal(t.controller.fullscreenMode, "pseudo");
  assert.equal(t.frame.open, true);
  let attempts = 0;
  t.video.webkitEnterFullscreen = () => { attempts += 1; };
  t.setAd(false);
  t.setAd(false);
  assert.equal(attempts, 1);
  assert.equal(t.frame.open, true);
  t.video.dispatchEvent(new Event("webkitbeginfullscreen"));
  await Promise.resolve();
  assert.equal(t.controller.fullscreenMode, "native-video");
  assert.equal(t.frame.open, false);
  assert.deepEqual(t.reports, ["fullscreen"]);
  assert.deepEqual(modes, ["native-video", "pseudo", "native-video"]);
  t.flush();
  assert.equal(t.events.at(-1)[1].fullscreenMode, "native-video");
});

test("a break ending before native exit confirmation waits, then keeps the dialog on refusal", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.video.webkitExitFullscreen = () => {};
  t.setAd(true);
  let attempts = 0;
  t.video.webkitEnterFullscreen = () => { attempts += 1; throw new Error("gesture"); };
  t.setAd(false);
  assert.equal(attempts, 0);
  t.video.dispatchEvent(new Event("webkitendfullscreen"));
  assert.equal(attempts, 1);
  assert.equal(t.controller.fullscreenMode, "pseudo");
  assert.equal(t.frame.open, true);
});

test("a dialog opened by the viewer during a break stays open for content", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  t.setAd(true);
  await t.controller.enterFullscreen();
  t.setAd(false);
  assert.equal(t.controller.fullscreenMode, "pseudo");
  assert.equal(t.frame.open, true);
});

test("native exit retries once during the break and waits for confirmation before opening the dialog", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  let attempts = 0;
  t.video.webkitExitFullscreen = () => {
    attempts += 1;
    if (attempts === 1) {
      throw new DOMException("busy", "InvalidStateError");
    }
    t.video.webkitDisplayingFullscreen = false;
  };
  t.setAd(true);
  t.setAd(true);
  assert.equal(attempts, 1);
  assert.equal(t.controller.fullscreenMode, "native-video");
  assert.equal(t.frame.open, false);
  t.timers.keys().next().value();
  assert.equal(attempts, 2);
  t.timers.keys().next().value();
  assert.equal(t.controller.fullscreenMode, "pseudo");
  assert.equal(t.timers.size, 0);
  t.setAd(false);
  assert.equal(t.controller.fullscreenMode, "native-video");
});

test("an ignored native exit releases the handoff and lets a later break try again", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  const exit = t.video.webkitExitFullscreen;
  t.video.webkitExitFullscreen = () => {};
  t.setAd(true);
  t.timers.keys().next().value();
  t.timers.keys().next().value();
  assert.equal(t.timers.size, 0);
  assert.equal(t.frame.open, false);
  t.setAd(false);
  assert.equal(t.controller.fullscreenMode, "native-video");
  t.video.webkitExitFullscreen = exit;
  t.setAd(true);
  assert.equal(t.controller.fullscreenMode, "pseudo");
});

test("closing the ad dialog and reopening it cancels the original native session", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.setAd(true);
  t.frame.close();
  await Promise.resolve();
  await t.controller.enterFullscreen();
  t.setAd(false);
  assert.equal(t.controller.fullscreenMode, "pseudo");
});

test("switching to picture-in-picture during a native exit cancels the ad dialog", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.video.webkitExitFullscreen = () => {};
  t.setAd(true);
  await t.controller.enterPictureInPicture();
  t.video.dispatchEvent(new Event("webkitendfullscreen"));
  t.setAd(false);
  assert.equal(t.frame.open, false);
  assert.equal(t.controller.presentation, "picture_in_picture");
  assert.equal(t.timers.size, 0);
});

test("teardown during a delayed native exit cancels the retry and the ad dialog", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.video.webkitExitFullscreen = () => {};
  t.setAd(true);
  t.controller.release();
  assert.equal(t.timers.size, 0);
  t.video.dispatchEvent(new Event("webkitendfullscreen"));
  assert.equal(t.frame.open, false);
  assert.equal(t.controller.presentation, "inline");
});

test("leaving fullscreen during a break cancels the return to native", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  t.setAd(true);
  await t.controller.enterFullscreen();
  await t.controller.exitFullscreen();
  t.setAd(false);
  assert.equal(t.controller.fullscreen, false);
});

test("the rotate hint expires once per portrait visit and can be dismissed for an error", async () => {
  const t = setup({ settings: { "ui.fullscreen.mode": "pseudo" }, portrait: true });
  t.controller.attach();
  await t.controller.enterFullscreen();
  const [[expire, delay]] = t.timers;
  assert.equal(delay, 3500);
  expire();
  t.queries[0].dispatchEvent(new Event("change"));
  assert.equal(t.hints.at(-1), false);
  assert.equal(t.timers.size, 0);
  t.queries[0].matches = false;
  t.queries[0].dispatchEvent(new Event("change"));
  t.queries[0].matches = true;
  t.queries[0].dispatchEvent(new Event("change"));
  assert.equal(t.hints.at(-1), true);
  t.controller.dismissHint();
  assert.equal(t.timers.size, 0);
  assert.equal(t.hints.at(-1), false);
});

test("a phone whose browser refuses element fullscreen can still use its native video", async () => {
  const t = setup();
  t.win.Element.prototype.requestFullscreen = () => Promise.reject(new DOMException("denied", "NotAllowedError"));
  t.controller.attach();
  await t.controller.enterFullscreen();
  assert.equal(t.controller.fullscreenMode, "native-video");
  assert.equal(t.controller.fullscreen, true);
});

test("a late native confirmation respects a user who has already closed the ad dialog", async () => {
  const t = setup({ doc: { fullscreenEnabled: false } });
  t.controller.attach();
  await t.controller.enterFullscreen();
  t.setAd(true);
  t.video.webkitEnterFullscreen = () => {};
  t.setAd(false);
  await t.controller.exitFullscreen();
  t.video.dispatchEvent(new Event("webkitbeginfullscreen"));
  assert.equal(t.controller.fullscreen, false);
  assert.deepEqual(t.reports, ["fullscreen", "inline"]);
});
