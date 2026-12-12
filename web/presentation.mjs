export const FullscreenMode = Object.freeze({
  ELEMENT: "element",
  PSEUDO: "pseudo",
  NATIVE_VIDEO: "native-video",
});

const PREFERENCES = Object.freeze({
  auto: "auto",
  element: FullscreenMode.ELEMENT,
  pseudo: FullscreenMode.PSEUDO,
  native_video: FullscreenMode.NATIVE_VIDEO,
});

export function resolveFullscreenMode({ preference = "auto", element, pseudo, nativeVideo, adActive = false }) {
  const wanted = PREFERENCES[preference] ?? "auto";
  if (wanted === FullscreenMode.NATIVE_VIDEO && nativeVideo && !adActive) {
    return FullscreenMode.NATIVE_VIDEO;
  }
  if (wanted === FullscreenMode.PSEUDO && pseudo) {
    return FullscreenMode.PSEUDO;
  }
  if (wanted === FullscreenMode.ELEMENT && element) {
    return FullscreenMode.ELEMENT;
  }
  if (element) {
    return FullscreenMode.ELEMENT;
  }
  if (pseudo && nativeVideo) {
    return FullscreenMode.PSEUDO;
  }
  return null;
}

function unsupported(message) {
  return new DOMException(message, "NotSupportedError");
}

export class PresentationController {
  #host;
  #frame;
  #video;
  #document;
  #window;
  #setting;
  #adActive;
  #videoVisible;
  #requestElement;
  #report;
  #emit;
  #intent;
  #hint;
  #presentation = "inline";
  #pseudo = false;
  #nativeVideo = false;
  #pictureInPicture = false;
  #scrollRestore = null;
  #orientationLocked = false;
  #transition = 0;
  #attached = false;
  #autoEnter = false;
  #portrait = null;
  #listeners = [];

  constructor({
    host, frame, video, setting, adActive, videoVisible, requestElement, report, emit, intent, hint,
    document: doc = globalThis.document, window: win = globalThis.window,
  }) {
    this.#host = host;
    this.#frame = frame;
    this.#video = video;
    this.#document = doc;
    this.#window = win;
    this.#setting = setting;
    this.#adActive = adActive;
    this.#videoVisible = videoVisible;
    this.#requestElement = requestElement;
    this.#report = report;
    this.#emit = emit;
    this.#intent = intent;
    this.#hint = hint;
    this.#syncVideo();
  }

  attach() {
    if (this.#attached) {
      return;
    }
    this.#attached = true;
    this.#presentation = "inline";
    const doc = this.#document;
    const video = this.#video;
    this.#listen(doc, "onfullscreenchange" in doc ? "fullscreenchange" : "webkitfullscreenchange", () => this.#onChange());
    this.#listen(doc, "visibilitychange", () => this.#onVisibility());
    this.#listen(this.#frame, "close", () => this.#onFrameClose());
    this.#listen(video, "enterpictureinpicture", () => this.#onPictureInPicture(true));
    this.#listen(video, "leavepictureinpicture", () => this.#onPictureInPicture(false));
    this.#listen(video, "webkitbeginfullscreen", () => this.#onNativeVideo(true));
    this.#listen(video, "webkitendfullscreen", () => this.#onNativeVideo(false));
    this.refresh();
  }

  detach() {
    if (!this.#attached) {
      return;
    }
    this.#attached = false;
    for (const [target, type, listener] of this.#listeners) {
      target.removeEventListener(type, listener);
    }
    this.#listeners = [];
    this.#clearMediaSession();
    this.#leavePseudo();
    this.#nativeVideo = false;
    this.#pictureInPicture = false;
  }

  refresh() {
    this.#syncVideo();
    if (this.#attached) {
      this.#syncAutoEnter();
    }
  }

  release() {
    const pseudo = this.#pseudo;
    this.#clearMediaSession();
    this.#leavePseudo();
    if (pseudo) {
      this.#publish(this.presentation, true);
    }
  }

  get fullscreenMode() {
    if (this.#nativeVideo) {
      return FullscreenMode.NATIVE_VIDEO;
    }
    if (this.#pseudo) {
      return FullscreenMode.PSEUDO;
    }
    if (this.#elementFullscreen()) {
      return FullscreenMode.ELEMENT;
    }
    return this.#resolve();
  }

  get fullscreen() {
    return this.#nativeVideo || this.#pseudo || this.#elementFullscreen();
  }

  get pictureInPicture() {
    return this.#pictureInPicture;
  }

  get pictureInPictureAvailable() {
    return this.#pictureInPictureAllowed() && this.#videoVisible();
  }

  get presentation() {
    if (this.#pictureInPicture) {
      return "picture_in_picture";
    }
    return this.fullscreen ? "fullscreen" : "inline";
  }

  async enterFullscreen(options) {
    if (this.fullscreen) {
      return;
    }
    const mode = this.#resolve();
    if (mode === null) {
      throw unsupported("Fullscreen is not available");
    }
    if (this.#pictureInPicture) {
      await this.exitPictureInPicture();
    }
    const token = this.#begin();
    if (mode === FullscreenMode.ELEMENT) {
      await this.#requestElement(options);
      this.#lockOrientation();
    } else if (mode === FullscreenMode.PSEUDO) {
      this.#enterPseudo();
    } else {
      this.#video.webkitEnterFullscreen();
    }
    this.#settle(token);
  }

  async exitFullscreen() {
    if (!this.fullscreen) {
      return;
    }
    const token = this.#begin();
    if (this.#pseudo) {
      this.#frame.close();
    } else if (this.#nativeVideo) {
      this.#video.webkitExitFullscreen?.();
    } else {
      const exit = this.#document.exitFullscreen ?? this.#document.webkitExitFullscreen;
      await exit.call(this.#document);
    }
    this.#settle(token);
  }

  async enterPictureInPicture() {
    if (!this.pictureInPictureAvailable) {
      throw unsupported("Picture-in-Picture is not available");
    }
    if (this.#inPictureInPicture()) {
      return;
    }
    await this.#video.requestPictureInPicture();
  }

  async exitPictureInPicture() {
    if (this.#inPictureInPicture()) {
      await this.#document.exitPictureInPicture();
    }
  }

  sync(force) {
    this.#publish(this.presentation, force);
  }

  #listen(target, type, listener) {
    target.addEventListener(type, listener);
    this.#listeners.push([target, type, listener]);
  }

  #resolve() {
    const doc = this.#document;
    const video = this.#video;
    return resolveFullscreenMode({
      preference: this.#setting("ui.fullscreen.mode"),
      element: (doc.fullscreenEnabled ?? doc.webkitFullscreenEnabled) === true,
      pseudo: typeof this.#frame.showModal === "function",
      nativeVideo: typeof video.webkitEnterFullscreen === "function",
      adActive: this.#adActive(),
    });
  }

  #elementFullscreen() {
    const scope = this.#host.getRootNode?.() ?? this.#document;
    return (scope.fullscreenElement ?? scope.webkitFullscreenElement) === this.#host;
  }

  #inPictureInPicture() {
    const scope = this.#video.getRootNode?.() ?? this.#document;
    return scope.pictureInPictureElement === this.#video;
  }

  #pictureInPictureAllowed() {
    return this.#setting("ui.pip.enabled") !== false
      && this.#document.pictureInPictureEnabled === true
      && typeof this.#video.requestPictureInPicture === "function";
  }

  #syncVideo() {
    this.#video.disablePictureInPicture = !this.#pictureInPictureAllowed();
  }

  #syncAutoEnter() {
    const wanted = this.#setting("ui.pip.auto_enter") === true && this.pictureInPictureAvailable;
    if (wanted === this.#autoEnter) {
      return;
    }
    this.#autoEnter = wanted;
    if ("autoPictureInPicture" in this.#video) {
      this.#video.autoPictureInPicture = wanted;
    }
    const session = this.#window.navigator?.mediaSession;
    if (session === undefined || typeof session.setActionHandler !== "function") {
      return;
    }
    try {
      session.setActionHandler("enterpictureinpicture", wanted ? () => this.#intent("ENTER_PIP") : null);
    } catch {
      return;
    }
  }

  #clearMediaSession() {
    this.#autoEnter = false;
    const session = this.#window.navigator?.mediaSession;
    if (session === undefined || typeof session.setActionHandler !== "function") {
      return;
    }
    try {
      session.setActionHandler("enterpictureinpicture", null);
    } catch {
      return;
    }
  }

  #onVisibility() {
    if (this.#setting("ui.pip.auto_enter") !== true || !this.pictureInPictureAvailable) {
      return;
    }
    this.#intent(this.#document.visibilityState === "hidden" ? "APP_BACKGROUNDED" : "APP_FOREGROUNDED");
  }

  #onChange() {
    if (this.#pictureInPicture) {
      return;
    }
    const current = this.presentation;
    const changed = current !== this.#presentation;
    this.#publish(current, false);
    if (!this.fullscreen) {
      this.#unlockOrientation();
    }
    if (changed) {
      this.#settle(this.#begin());
    }
  }

  #onPictureInPicture(entered) {
    this.#pictureInPicture = entered;
    this.#publish(this.presentation, true);
  }

  #onNativeVideo(entered) {
    this.#nativeVideo = entered;
    this.#notifyHostFullscreenChange();
  }

  #onFrameClose() {
    if (!this.#pseudo) {
      return;
    }
    this.#leavePseudo();
    this.#notifyHostFullscreenChange();
  }

  #notifyHostFullscreenChange() {
    this.#onChange();
    this.#host.dispatchEvent(new Event("fullscreenchange", { bubbles: true, composed: true }));
  }

  #publish(presentation, force) {
    if (!force && presentation === this.#presentation) {
      return;
    }
    this.#presentation = presentation;
    this.#report(presentation);
  }

  #enterPseudo() {
    const frame = this.#frame;
    const { style } = this.#document.documentElement;
    const lock = [
      ["overflow-x", "hidden"],
      ["overflow-y", "hidden"],
      ["overscroll-behavior-x", "none"],
      ["overscroll-behavior-y", "none"],
    ];
    this.#scrollRestore = lock.map(([property]) => [
      property, style.getPropertyValue(property), style.getPropertyPriority(property),
    ]);
    for (const [property, value] of lock) {
      style.setProperty(property, value, "important");
    }
    frame.setAttribute("data-fullscreen", FullscreenMode.PSEUDO);
    frame.setAttribute("role", "dialog");
    frame.setAttribute("aria-modal", "true");
    try {
      frame.showModal();
    } catch (error) {
      this.#restoreFrame();
      throw error;
    }
    this.#pseudo = true;
    this.#lockOrientation();
    this.#watchOrientation();
    this.#notifyHostFullscreenChange();
  }

  #leavePseudo() {
    if (!this.#pseudo && this.#scrollRestore === null) {
      return;
    }
    this.#pseudo = false;
    if (this.#frame.open) {
      this.#frame.close();
    }
    this.#restoreFrame();
    this.#unlockOrientation();
    this.#unwatchOrientation();
  }

  #restoreFrame() {
    const frame = this.#frame;
    frame.removeAttribute("data-fullscreen");
    frame.setAttribute("role", "presentation");
    frame.removeAttribute("aria-modal");
    const saved = this.#scrollRestore;
    this.#scrollRestore = null;
    if (saved !== null) {
      const { style } = this.#document.documentElement;
      for (const [property, value, priority] of saved) {
        style.setProperty(property, value, priority);
      }
    }
    this.#hint(false);
  }

  #orientation() {
    return this.#window.screen?.orientation;
  }

  #lockOrientation() {
    const orientation = this.#orientation();
    if (this.#setting("ui.fullscreen.lock_orientation") !== "landscape" || typeof orientation?.lock !== "function") {
      this.#updateHint();
      return;
    }
    orientation.lock("landscape").then(
      () => {
        this.#orientationLocked = true;
        this.#updateHint();
        if (!this.fullscreen) {
          this.#unlockOrientation();
        }
      },
      () => this.#updateHint(),
    );
  }

  #unlockOrientation() {
    if (!this.#orientationLocked) {
      return;
    }
    this.#orientationLocked = false;
    try {
      this.#orientation()?.unlock();
    } catch {
      return;
    }
  }

  #watchOrientation() {
    const query = this.#window.matchMedia?.("(orientation: portrait)");
    if (query === undefined || query === null || this.#portrait !== null) {
      return;
    }
    const listener = () => this.#updateHint();
    query.addEventListener("change", listener);
    this.#portrait = { query, listener };
    this.#updateHint();
  }

  #unwatchOrientation() {
    if (this.#portrait !== null) {
      this.#portrait.query.removeEventListener("change", this.#portrait.listener);
      this.#portrait = null;
    }
  }

  #updateHint() {
    if (!this.#pseudo) {
      this.#hint(false);
      return;
    }
    const portrait = this.#portrait?.query.matches === true;
    const landscapeVideo = this.#video.videoWidth >= this.#video.videoHeight;
    this.#hint(portrait && landscapeVideo && !this.#orientationLocked);
  }

  #begin() {
    this.#transition += 1;
    return this.#transition;
  }

  #settle(token) {
    const win = this.#window;
    const frames = (count, done) => {
      if (count === 0) {
        done();
        return;
      }
      win.requestAnimationFrame(() => frames(count - 1, done));
    };
    frames(2, () => {
      if (token !== this.#transition) {
        return;
      }
      const box = (this.#pseudo ? this.#frame : this.#host).getBoundingClientRect();
      this.#emit("presentationresize", {
        presentation: this.presentation,
        fullscreenMode: this.fullscreen ? this.fullscreenMode : null,
        width: box.width,
        height: box.height,
      });
    });
  }
}
