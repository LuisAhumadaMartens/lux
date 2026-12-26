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

const PHONE_SHORT_SIDE_CSS_PX = 600;

const mediaSessionHandlers = new WeakMap();

export function isPhone(win = globalThis.window) {
  if (win?.matchMedia?.("(pointer: coarse)")?.matches !== true) {
    return false;
  }
  const { width, height } = win.screen ?? {};
  return Number.isFinite(width) && Number.isFinite(height) && Math.min(width, height) < PHONE_SHORT_SIDE_CSS_PX;
}

export function orientationLockFor(preference, videoWidth, videoHeight) {
  if (preference === "landscape") {
    return "landscape";
  }
  if (preference === "content") {
    return videoHeight > videoWidth ? "portrait" : "landscape";
  }
  return null;
}

export function resolveFullscreenMode({
  preference = "auto", element, pseudo, nativeVideo, videoPresentable = true, phone = false, adActive = false,
}) {
  const wanted = PREFERENCES[preference] ?? "auto";
  const canPresentVideo = nativeVideo && videoPresentable && !adActive;
  if (wanted === FullscreenMode.NATIVE_VIDEO && canPresentVideo) {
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
  if (phone && canPresentVideo) {
    return FullscreenMode.NATIVE_VIDEO;
  }
  if (pseudo && (phone || nativeVideo)) {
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
  #frameLabelledBy;
  #video;
  #canvas;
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
  #phone;
  #presentation = "inline";
  #pseudo = false;
  #nativeVideo = false;
  #overlayBreak = false;
  #adHandoff = null;
  #adExitTimer = null;
  #hintTimer = null;
  #hintEligible = false;
  #pictureInPicture = false;
  #documentWindow = null;
  #canvasHome = null;
  #scrollRestore = null;
  #orientationLocked = false;
  #orientationRequested = null;
  #transition = 0;
  #attached = false;
  #autoEnter = false;
  #mediaSessionHandler = null;
  #portrait = null;
  #listeners = [];

  constructor({
    host, frame, frameLabelledBy = null, video, canvas = null, setting, adActive, videoVisible, requestElement, report, emit, intent,
    hint, phone = () => false,
    document: doc = globalThis.document, window: win = globalThis.window,
  }) {
    this.#host = host;
    this.#frame = frame;
    this.#frameLabelledBy = frameLabelledBy;
    this.#video = video;
    this.#canvas = canvas;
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
    this.#phone = phone;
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
    this.#listen(video, "resize", () => this.#onVideoResize());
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
    this.#setAutoEnter(false);
    this.#leavePseudo();
    this.#closeDocumentWindow();
    this.#nativeVideo = false;
    this.#overlayBreak = false;
    this.#cancelAdHandoff();
    this.#pictureInPicture = false;
  }

  refresh() {
    this.#syncVideo();
    if (this.#attached) {
      this.#setAutoEnter(this.#host.isConnected
        && this.#setting("ui.pip.auto_enter") === true && this.pictureInPictureAvailable);
    }
  }

  release() {
    this.#cancelAdHandoff();
    const pseudo = this.#pseudo;
    this.#setAutoEnter(false);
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
    if (this.#videoVisible()) {
      return this.#pictureInPictureAllowed();
    }
    return this.#documentPictureInPictureAllowed();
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
    let mode = this.#resolve();
    if (mode === null) {
      throw unsupported("Fullscreen is not available");
    }
    if (this.#pictureInPicture) {
      await this.exitPictureInPicture();
    }
    const token = this.#begin();
    if (mode === FullscreenMode.ELEMENT) {
      try {
        await this.#requestElement(options);
      } catch (error) {
        if (!this.#phone() || token !== this.#transition) {
          throw error;
        }
        mode = this.#resolve(false);
        if (mode === null) {
          throw error;
        }
      }
    }
    if (mode === FullscreenMode.ELEMENT) {
      this.#lockOrientation();
    } else if (mode === FullscreenMode.NATIVE_VIDEO) {
      this.#adHandoff = null;
      try {
        this.#video.webkitEnterFullscreen();
      } catch (error) {
        if (!this.#phone() || typeof this.#frame.showModal !== "function") {
          throw error;
        }
        mode = FullscreenMode.PSEUDO;
      }
    }
    if (mode === FullscreenMode.PSEUDO) {
      this.#enterPseudo();
      this.#notifyHostFullscreenChange();
    }
    this.#settle(token);
  }

  async exitFullscreen() {
    this.#cancelAdHandoff();
    if (!this.fullscreen) {
      return;
    }
    const token = this.#begin();
    const pseudo = this.#pseudo;
    if (pseudo) {
      this.#frame.close();
    }
    if (this.#nativeVideo) {
      this.#video.webkitExitFullscreen?.();
    } else if (!pseudo) {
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
    if (this.#videoVisible()) {
      await this.#video.requestPictureInPicture();
      return;
    }
    await this.#enterDocumentPictureInPicture();
  }

  async exitPictureInPicture() {
    if (this.#documentWindow !== null) {
      this.#closeDocumentWindow();
      return;
    }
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

  #resolve(allowElement = true) {
    const doc = this.#document;
    const video = this.#video;
    const prototype = this.#window.Element?.prototype;
    const element = (doc.fullscreenEnabled === true && typeof prototype?.requestFullscreen === "function")
      || (doc.webkitFullscreenEnabled === true && typeof prototype?.webkitRequestFullscreen === "function");
    return resolveFullscreenMode({
      preference: this.#setting("ui.fullscreen.mode"),
      element: allowElement && element,
      pseudo: typeof this.#frame.showModal === "function",
      phone: this.#phone(),
      nativeVideo: typeof video.webkitEnterFullscreen === "function",
      videoPresentable: this.#videoVisible() && video.webkitSupportsFullscreen !== false,
      adActive: this.#adActive(),
    });
  }

  #elementFullscreen() {
    const scope = this.#host.getRootNode?.() ?? this.#document;
    return (scope.fullscreenElement ?? scope.webkitFullscreenElement) === this.#host;
  }

  #inPictureInPicture() {
    if (this.#documentWindow !== null) {
      return true;
    }
    const scope = this.#video.getRootNode?.() ?? this.#document;
    return scope.pictureInPictureElement === this.#video;
  }

  #pictureInPictureAllowed() {
    return this.#setting("ui.pip.enabled") !== false
      && this.#document.pictureInPictureEnabled === true
      && typeof this.#video.requestPictureInPicture === "function";
  }

  #documentPictureInPictureAllowed() {
    return this.#setting("ui.pip.enabled") !== false
      && this.#canvas !== null
      && typeof this.#window.documentPictureInPicture?.requestWindow === "function";
  }

  async #enterDocumentPictureInPicture() {
    const canvas = this.#canvas;
    const box = canvas.getBoundingClientRect();
    const size = {};
    if (box.width > 0 && box.height > 0) {
      size.width = Math.round(box.width);
      size.height = Math.round(box.height);
    }
    const pip = await this.#window.documentPictureInPicture.requestWindow(size);
    if (this.#documentWindow !== null || !this.#attached) {
      pip.close();
      return;
    }
    const styles = [["display", "block"], ["width", "100vw"], ["height", "100vh"], ["object-fit", "contain"]];
    this.#canvasHome = {
      parent: canvas.parentNode,
      next: canvas.nextSibling,
      style: styles.map(([property]) => [
        property, canvas.style.getPropertyValue(property), canvas.style.getPropertyPriority(property),
      ]),
    };
    this.#documentWindow = pip;
    pip.addEventListener("pagehide", () => this.#onDocumentWindowClosed(pip), { once: true });
    pip.document.body.style.setProperty("margin", "0");
    pip.document.body.style.setProperty("background", "black");
    for (const [property, value] of styles) {
      canvas.style.setProperty(property, value);
    }
    pip.document.body.append(canvas);
    this.#onPictureInPicture(true);
  }

  #closeDocumentWindow() {
    const pip = this.#documentWindow;
    if (pip === null) {
      return;
    }
    this.#restoreCanvas();
    pip.close();
  }

  #onDocumentWindowClosed(pip) {
    if (this.#documentWindow !== pip) {
      return;
    }
    this.#restoreCanvas();
  }

  #restoreCanvas() {
    const home = this.#canvasHome;
    this.#documentWindow = null;
    this.#canvasHome = null;
    if (home === null) {
      return;
    }
    const canvas = this.#canvas;
    for (const [property, value, priority] of home.style) {
      canvas.style.setProperty(property, value, priority);
    }
    if (home.parent !== null) {
      home.parent.insertBefore(canvas, home.next !== null && home.next.parentNode === home.parent ? home.next : null);
    }
    if (this.#attached) {
      this.#onPictureInPicture(false);
    }
  }

  #syncVideo() {
    this.#video.disablePictureInPicture = !this.#pictureInPictureAllowed();
  }

  #setAutoEnter(wanted) {
    if (wanted === this.#autoEnter) {
      return;
    }
    this.#autoEnter = wanted;
    if ("autoPictureInPicture" in this.#video) {
      this.#video.autoPictureInPicture = wanted;
    }
    const previousHandler = this.#mediaSessionHandler;
    this.#mediaSessionHandler = null;
    const session = this.#window.navigator?.mediaSession;
    if (session === undefined || typeof session.setActionHandler !== "function") {
      return;
    }
    try {
      if (wanted) {
        const handler = (details) => {
          if (mediaSessionHandlers.get(session) !== handler) {
            return;
          }
          this.refresh();
          if (this.#autoEnter) {
            this.#intent(details?.enterPictureInPictureReason === "contentoccluded" ? "APP_BACKGROUNDED" : "ENTER_PIP");
          }
        };
        session.setActionHandler("enterpictureinpicture", handler);
        mediaSessionHandlers.set(session, handler);
        this.#mediaSessionHandler = handler;
      } else if (mediaSessionHandlers.get(session) === previousHandler) {
        mediaSessionHandlers.delete(session);
        session.setActionHandler("enterpictureinpicture", null);
      }
    } catch {
      return;
    }
  }

  #onVisibility() {
    this.refresh();
    if (!this.#autoEnter) {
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
    if (entered) {
      this.#cancelAdHandoff();
    }
    this.#publish(this.presentation, true);
  }

  updateAdBreak() {
    const active = this.#adActive();
    if (active === this.#overlayBreak) {
      return;
    }
    this.#overlayBreak = active;
    if (active && this.#nativeVideo) {
      this.#leaveNativeForAd();
    } else if (!active && this.#adHandoff === "ad-dialog") {
      this.#restoreContentFullscreen();
    }
  }

  #clearAdExitTimer() {
    if (this.#adExitTimer !== null) {
      this.#window.clearTimeout(this.#adExitTimer);
      this.#adExitTimer = null;
    }
  }

  #cancelAdHandoff() {
    this.#clearAdExitTimer();
    if (this.#adHandoff === "restoring-native" || this.#adHandoff === "cancelled-restore") {
      this.#adHandoff = "cancelled-restore";
    } else {
      this.#adHandoff = null;
    }
  }

  #leaveNativeForAd() {
    if (this.#adHandoff === "leaving-native") {
      return;
    }
    this.#adHandoff = "leaving-native";
    this.#requestAdExit(true);
  }

  #requestAdExit(canRetry) {
    this.#adExitTimer = this.#window.setTimeout(() => {
      this.#clearAdExitTimer();
      if (this.#video.webkitDisplayingFullscreen === false) {
        this.#onNativeVideo(false);
      } else if (canRetry && this.#adActive()) {
        this.#requestAdExit(false);
      } else {
        this.#adHandoff = null;
        this.#leavePseudo();
      }
    }, 1000);
    this.#tryExitNative();
  }

  #tryExitNative() {
    try {
      this.#video.webkitExitFullscreen();
    } catch {
      return;
    }
  }

  #restoreContentFullscreen() {
    this.#adHandoff = null;
    if (this.#pictureInPicture || !this.#frame.open || !this.#pseudo || this.#resolve() !== FullscreenMode.NATIVE_VIDEO) {
      return;
    }
    this.#adHandoff = "restoring-native";
    try {
      this.#video.webkitEnterFullscreen();
    } catch {
      this.#adHandoff = null;
    }
  }

  #onNativeVideo(entered) {
    if (this.#nativeVideo === entered) {
      return;
    }
    this.#nativeVideo = entered;
    if (entered) {
      if (this.#adHandoff === "cancelled-restore"
          || (this.#adHandoff === "restoring-native" && (!this.#frame.open || this.#pictureInPicture))) {
        this.#adHandoff = null;
        this.#tryExitNative();
      } else if (this.#adActive()) {
        this.#leaveNativeForAd();
      } else if (this.#adHandoff !== "leaving-native") {
        this.#adHandoff = null;
        this.#leavePseudo();
      }
      if (!this.#nativeVideo) {
        return;
      }
    } else if (this.#adHandoff === "leaving-native") {
      this.#clearAdExitTimer();
      this.#adHandoff = "ad-dialog";
      try {
        if (!this.#pseudo) {
          this.#enterPseudo();
        }
      } catch {
        this.#adHandoff = null;
      }
    }
    this.#settle(this.#begin());
    this.#notifyHostFullscreenChange();
    if (!entered && this.#adHandoff === "ad-dialog" && !this.#adActive()) {
      this.#restoreContentFullscreen();
    }
  }

  #onFrameClose() {
    if (!this.#pseudo || this.#frame.open) {
      return;
    }
    this.#cancelAdHandoff();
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
    if (this.#frameLabelledBy !== null) {
      frame.setAttribute("aria-labelledby", this.#frameLabelledBy);
    }
    try {
      frame.showModal();
    } catch (error) {
      this.#restoreFrame();
      throw error;
    }
    this.#pseudo = true;
    this.#lockOrientation();
    this.#watchOrientation();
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
    frame.removeAttribute("aria-labelledby");
    const saved = this.#scrollRestore;
    this.#scrollRestore = null;
    if (saved !== null) {
      const { style } = this.#document.documentElement;
      for (const [property, value, priority] of saved) {
        style.setProperty(property, value, priority);
      }
    }
    this.#updateHint();
  }

  #orientation() {
    return this.#window.screen?.orientation;
  }

  #lockOrientation() {
    const orientation = this.#orientation();
    const wanted = this.#phone()
      ? orientationLockFor(this.#setting("ui.fullscreen.lock_orientation"), this.#video.videoWidth, this.#video.videoHeight)
      : null;
    if (wanted === null || typeof orientation?.lock !== "function") {
      this.#updateHint();
      return;
    }
    if (this.#orientationLocked && this.#orientationRequested === wanted) {
      return;
    }
    this.#orientationRequested = wanted;
    orientation.lock(wanted).then(
      () => {
        this.#orientationLocked = true;
        this.#updateHint();
        if (!this.fullscreen) {
          this.#unlockOrientation();
        }
      },
      () => {
        this.#orientationRequested = null;
        this.#updateHint();
      },
    );
  }

  #unlockOrientation() {
    this.#orientationRequested = null;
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

  #onVideoResize() {
    if (this.fullscreen && this.#setting("ui.fullscreen.lock_orientation") === "content") {
      this.#lockOrientation();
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
    const eligible = this.#pseudo && this.#portrait?.query.matches === true
      && this.#video.videoWidth >= this.#video.videoHeight && !this.#orientationLocked;
    if (!eligible) {
      this.dismissHint();
    } else if (!this.#hintEligible) {
      this.#hint(true);
      this.#hintTimer = this.#window.setTimeout(() => this.dismissHint(), 3500);
    }
    this.#hintEligible = eligible;
  }

  dismissHint() {
    if (this.#hintTimer !== null) {
      this.#window.clearTimeout(this.#hintTimer);
      this.#hintTimer = null;
    }
    this.#hint(false);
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
