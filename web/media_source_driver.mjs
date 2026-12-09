import { SourceBufferQueue } from "./source_buffer_queue.mjs";

export const OperationOutcome = Object.freeze({
  done: 0,
  quotaExceeded: 1,
  failed: 2,
  aborted: 3,
});

export const ElementErrorKind = Object.freeze({
  decode: 0,
  notSupported: 1,
  playbackNotAllowed: 2,
  sourceClosed: 3,
});

const readyStates = [
  "HAVE_NOTHING",
  "HAVE_METADATA",
  "HAVE_CURRENT_DATA",
  "HAVE_FUTURE_DATA",
  "HAVE_ENOUGH_DATA",
];

const elementEvents = [
  "loadedmetadata",
  "loadeddata",
  "canplay",
  "playing",
  "pause",
  "waiting",
  "seeking",
  "seeked",
  "ratechange",
  "timeupdate",
  "progress",
  "ended",
  "error",
];

const maximumDisplayExtent = 0x7fffffff;
const minimumRate = 0.0625;
const maximumRate = 16;
const infinitePosition = Number.POSITIVE_INFINITY;
const mediaSourcePreferences = new Set(["auto", "always", "never"]);

export function selectMediaSourceClass(api, preference) {
  if (!mediaSourcePreferences.has(preference)) {
    throw new TypeError("Unknown Media Source preference");
  }
  const standard = typeof api.MediaSource === "function"
    ? { constructor: api.MediaSource, managed: false }
    : null;
  const managed = typeof api.ManagedMediaSource === "function"
    ? { constructor: api.ManagedMediaSource, managed: true }
    : null;
  const order = preference === "always" ? [managed, standard] : [standard, managed];
  return order.find((candidate) => candidate !== null) ?? null;
}

export function mediaSourceSupports(api, preference, mimeType) {
  const selected = selectMediaSourceClass(api, preference);
  if (selected === null) {
    return false;
  }
  try {
    return selected.constructor.isTypeSupported(mimeType) === true;
  } catch {
    return false;
  }
}

export function sourceBufferSupportsChangeType(api) {
  return typeof api.SourceBuffer?.prototype?.changeType === "function";
}

function rangesOf(buffer) {
  const ranges = [];
  let timeRanges;
  try {
    timeRanges = buffer.buffered;
  } catch {
    return ranges;
  }
  for (let index = 0; index < timeRanges.length; index++) {
    ranges.push([timeRanges.start(index), timeRanges.end(index)]);
  }
  return ranges;
}

function deviceExtent(value, ratio) {
  const scaled = Math.round(value * ratio);
  return Number.isFinite(scaled) ? Math.min(maximumDisplayExtent, Math.max(0, scaled)) : 0;
}

function clampRate(rate) {
  return Math.min(maximumRate, Math.max(minimumRate, rate));
}

export class MediaSourceController {
  #api;
  #element;
  #sink;
  #options;
  #now;
  #mediaSource = null;
  #managed = false;
  #objectUrl = null;
  #alternateSources = [];
  #tracks = new Map();
  #epoch = 0;
  #timestampOffset = 0;
  #timer = null;
  #closed = false;
  #opened = false;
  #pending = [];
  #listeners = [];
  #rate = 0;
  #endRequested = false;
  #resizeObserver = null;
  #contentBox = null;
  #pipWindow = null;
  #ratioQuery = null;
  #ratioListener = null;
  #display = { width: 0, height: 0 };

  constructor({ element, sink, api = globalThis, options = {}, now }) {
    if (!element || typeof element.addEventListener !== "function") {
      throw new TypeError("A media element is required");
    }
    this.#element = element;
    this.#sink = sink;
    this.#api = api;
    this.#options = {
      mediaSource: "auto",
      airplayAlternateSource: true,
      alternateSourceUrl: "",
      snapshotIntervalMs: 100,
      ...options,
    };
    this.#now = now ?? (() => api.performance.now());
  }

  get managed() {
    return this.#managed;
  }

  configure(options) {
    this.#options = { ...this.#options, ...options };
  }

  isTypeSupported(mimeType) {
    return mediaSourceSupports(this.#api, this.#options.mediaSource, mimeType);
  }

  supportsChangeType() {
    return sourceBufferSupportsChangeType(this.#api);
  }

  open({ epoch, buffers, timestampOffset }) {
    if (this.#opened || this.#closed) {
      throw new Error("The media source is already open");
    }
    this.#opened = true;
    this.#epoch = epoch;
    this.#timestampOffset = timestampOffset;
    const selected = selectMediaSourceClass(this.#api, this.#options.mediaSource);
    if (selected === null) {
      this.#fail(ElementErrorKind.notSupported, "No Media Source implementation");
      return;
    }
    this.#managed = selected.managed;
    const mediaSource = new selected.constructor();
    this.#mediaSource = mediaSource;
    this.#listen(mediaSource, "sourceopen", () => this.#onSourceOpen(buffers));
    this.#listen(mediaSource, "sourceclose", () => {
      if (!this.#closed && this.#tracks.size > 0) {
        this.#fail(ElementErrorKind.sourceClosed, "The media source closed");
      }
    });
    if (this.#managed) {
      this.#listen(mediaSource, "startstreaming", () => this.#sink.streaming(true));
      this.#listen(mediaSource, "endstreaming", () => this.#sink.streaming(false));
    }
    for (const name of elementEvents) {
      this.#listen(this.#element, name, (event) => this.#onElementEvent(event));
    }
    this.#observeDisplay();
    this.#attach(mediaSource);
  }

  append(operation, trackId, bytes) {
    this.#run(trackId, operation, (queue) => queue.append(bytes));
  }

  remove(operation, trackId, start, end) {
    this.#run(trackId, operation, (queue) => queue.remove(start, end));
  }

  changeType(trackId, mimeType) {
    const track = this.#tracks.get(trackId);
    if (!track) {
      return;
    }
    track.queue.changeType(mimeType).catch((error) => {
      this.#fail(ElementErrorKind.notSupported, `changeType failed: ${error?.message}`);
    });
  }

  reset(epoch, position) {
    this.#epoch = epoch;
    this.#endRequested = false;
    this.#pending = [];
    const removals = [];
    for (const [trackId, track] of this.#tracks) {
      const buffer = track.queue.sourceBuffer;
      if (buffer.updating) {
        this.#abortBuffer(buffer);
      }
      track.queue.dispose();
      const queue = this.#createQueue(buffer);
      track.queue = queue;
      removals.push(
        queue.remove(0, infinitePosition).then(
          () => {
            if (queue === track.queue && !this.#closed) {
              this.#sink.buffered(trackId, rangesOf(buffer));
            }
          },
          () => {},
        ),
      );
    }
    if (position !== null && position !== undefined) {
      Promise.all(removals).then(() => {
        if (!this.#closed && this.#epoch === epoch) {
          this.#element.currentTime = position;
          this.#scheduleSnapshot();
        }
      });
    }
    this.#scheduleSnapshot();
  }

  setCurrentTime(position) {
    this.#element.currentTime = position;
    this.#scheduleSnapshot();
  }

  setPlaybackRate(rate) {
    this.#rate = rate;
    if (rate <= 0) {
      this.#element.pause();
      this.#scheduleSnapshot();
      return;
    }
    this.#element.playbackRate = clampRate(rate);
    const started = this.#element.play();
    if (started && typeof started.catch === "function") {
      started.catch((error) => {
        if (this.#closed || this.#rate <= 0) {
          return;
        }
        if (error?.name === "NotAllowedError") {
          this.#fail(ElementErrorKind.playbackNotAllowed, error.message ?? "Playback blocked");
        } else if (error?.name !== "AbortError") {
          this.#fail(ElementErrorKind.notSupported, error?.message ?? "Playback failed");
        }
      });
    }
  }

  setPreservesPitch(preservesPitch) {
    this.#element.preservesPitch = preservesPitch;
  }

  setVolume(volume) {
    this.#element.volume = volume;
  }

  endOfStream() {
    this.#endRequested = true;
    this.#settleThenEnd();
  }

  close() {
    if (this.#closed) {
      return;
    }
    this.#closed = true;
    this.#stopTimer();
    this.#resizeObserver?.disconnect();
    this.#resizeObserver = null;
    this.#watchRatio(false);
    this.#pipWindow = null;
    for (const track of this.#tracks.values()) {
      track.queue.dispose();
    }
    this.#tracks.clear();
    this.#pending = [];
    for (const [target, name, listener] of this.#listeners) {
      target.removeEventListener(name, listener);
    }
    this.#listeners = [];
    for (const source of this.#alternateSources) {
      source.remove();
    }
    this.#alternateSources = [];
    if (this.#opened) {
      const element = this.#element;
      try {
        element.pause();
        element.removeAttribute("src");
        element.load();
      } finally {
        if (this.#objectUrl !== null) {
          this.#api.URL.revokeObjectURL(this.#objectUrl);
          this.#objectUrl = null;
        }
      }
    }
  }

  #document() {
    const owner = this.#element.ownerDocument;
    return typeof owner?.addEventListener === "function" ? owner : this.#api.document;
  }

  #observeDisplay() {
    const element = this.#element;
    const document = this.#document();
    const initial = this.#elementBoxFromLayout();
    if (initial !== null) {
      this.#contentBox = initial;
    }
    if (typeof this.#api.ResizeObserver === "function") {
      this.#resizeObserver = new this.#api.ResizeObserver((entries) => this.#onResize(entries));
      try {
        this.#resizeObserver.observe(element, { box: "device-pixel-content-box" });
      } catch {
        this.#resizeObserver.observe(element);
      }
    }
    this.#watchRatio(true);
    if (typeof document?.addEventListener === "function") {
      this.#listen(document, "visibilitychange", () => this.#updateDisplay());
    }
    this.#listen(element, "enterpictureinpicture", (event) => this.#onPictureInPicture(event));
    this.#listen(element, "leavepictureinpicture", () => this.#onPictureInPicture(null));
    this.#display = this.#computeDisplay();
  }

  #elementBoxFromLayout() {
    const { clientWidth, clientHeight } = this.#element;
    if (typeof clientWidth !== "number" || typeof clientHeight !== "number") {
      return null;
    }
    return { width: clientWidth, height: clientHeight, device: false };
  }

  #onResize(entries) {
    if (this.#closed) {
      return;
    }
    const entry = entries[entries.length - 1];
    if (!entry) {
      return;
    }
    const device = entry.devicePixelContentBoxSize?.[0];
    if (device) {
      const mode = this.#api.getComputedStyle?.(this.#element)?.writingMode ?? "";
      const vertical = mode.startsWith("vertical-") || mode.startsWith("sideways-");
      this.#contentBox = {
        width: vertical ? device.blockSize : device.inlineSize,
        height: vertical ? device.inlineSize : device.blockSize,
        device: true,
      };
    } else if (entry.contentRect) {
      this.#contentBox = {
        width: entry.contentRect.width,
        height: entry.contentRect.height,
        device: false,
      };
    }
    this.#updateDisplay();
  }

  #watchRatio(enabled) {
    if (this.#ratioQuery !== null && this.#ratioListener !== null) {
      this.#ratioQuery.removeEventListener("change", this.#ratioListener);
    }
    this.#ratioQuery = null;
    this.#ratioListener = null;
    if (!enabled || this.#closed || typeof this.#api.matchMedia !== "function") {
      return;
    }
    const ratio = this.#api.devicePixelRatio ?? 1;
    const query = this.#api.matchMedia(`(resolution: ${ratio}dppx)`);
    if (typeof query?.addEventListener !== "function") {
      return;
    }
    const listener = () => {
      if (this.#closed) {
        return;
      }
      this.#watchRatio(true);
      this.#updateDisplay();
    };
    query.addEventListener("change", listener);
    this.#ratioQuery = query;
    this.#ratioListener = listener;
  }

  #onPictureInPicture(event) {
    if (this.#closed) {
      return;
    }
    if (this.#pipWindow !== null) {
      this.#pipWindow.removeEventListener("resize", this.#onPipResize);
      this.#listeners = this.#listeners.filter(([target]) => target !== this.#pipWindow);
      this.#pipWindow = null;
    }
    const pipWindow = event?.pictureInPictureWindow;
    if (pipWindow && typeof pipWindow.addEventListener === "function") {
      this.#pipWindow = pipWindow;
      this.#listen(pipWindow, "resize", this.#onPipResize);
    }
    this.#updateDisplay();
  }

  #onPipResize = () => this.#updateDisplay();

  #computeDisplay() {
    const display = this.#rawDisplay();
    return display.width === 0 || display.height === 0 ? { width: 0, height: 0 } : display;
  }

  #rawDisplay() {
    if (this.#document()?.visibilityState === "hidden") {
      return { width: 0, height: 0 };
    }
    const ratio = this.#api.devicePixelRatio ?? 1;
    if (this.#pipWindow !== null) {
      return {
        width: deviceExtent(this.#pipWindow.width, ratio),
        height: deviceExtent(this.#pipWindow.height, ratio),
      };
    }
    if (this.#contentBox === null) {
      return { width: 0, height: 0 };
    }
    const scale = this.#contentBox.device ? 1 : ratio;
    return {
      width: deviceExtent(this.#contentBox.width, scale),
      height: deviceExtent(this.#contentBox.height, scale),
    };
  }

  #updateDisplay() {
    const display = this.#computeDisplay();
    if (display.width === this.#display.width && display.height === this.#display.height) {
      return;
    }
    this.#display = display;
    if (this.#tracks.size > 0) {
      this.#emitSnapshot();
    }
  }

  #attach(mediaSource) {
    const element = this.#element;
    this.#objectUrl = this.#api.URL.createObjectURL(mediaSource);
    if (this.#managed) {
      const alternate = this.#options.alternateSourceUrl;
      if (this.#options.airplayAlternateSource && alternate && element.ownerDocument) {
        const source = element.ownerDocument.createElement("source");
        source.type = "application/x-mpegURL";
        source.src = alternate;
        const primary = element.ownerDocument.createElement("source");
        primary.type = "video/mp4";
        primary.src = this.#objectUrl;
        element.append(primary, source);
        this.#alternateSources = [primary, source];
      } else {
        element.disableRemotePlayback = true;
        element.src = this.#objectUrl;
      }
    } else {
      element.src = this.#objectUrl;
    }
  }

  #onSourceOpen(buffers) {
    if (this.#closed || this.#tracks.size > 0) {
      return;
    }
    try {
      for (const { trackId, mimeType } of buffers) {
        const buffer = this.#mediaSource.addSourceBuffer(mimeType);
        buffer.mode = "segments";
        buffer.timestampOffset = this.#timestampOffset;
        const track = { queue: this.#createQueue(buffer) };
        this.#tracks.set(trackId, track);
        if (this.#managed) {
          this.#listen(buffer, "bufferedchange", () => {
            this.#sink.buffered(trackId, rangesOf(buffer));
          });
        }
      }
    } catch (error) {
      this.#fail(ElementErrorKind.notSupported, `addSourceBuffer failed: ${error?.message}`);
      return;
    }
    if (this.#managed) {
      this.#sink.streaming(this.#mediaSource.streaming !== false);
    }
    const pending = this.#pending;
    this.#pending = [];
    for (const { trackId, operation, start } of pending) {
      this.#run(trackId, operation, start);
    }
    this.#startTimer();
    this.#emitSnapshot();
  }

  #createQueue(buffer) {
    return new SourceBufferQueue(buffer, {
      currentTime: () => this.#element.currentTime,
      backBufferSeconds: 0,
      evictOnQuota: false,
    });
  }

  #run(trackId, operation, start) {
    const track = this.#tracks.get(trackId);
    if (!track) {
      this.#pending.push({ trackId, operation, start });
      return;
    }
    this.#execute(trackId, track, operation, start);
  }

  #execute(trackId, track, operation, start) {
    const epoch = this.#epoch;
    const queue = track.queue;
    start(queue).then(
      () => this.#complete(epoch, queue, trackId, operation, OperationOutcome.done),
      (error) => {
        const outcome = error?.name === "QuotaExceededError"
          ? OperationOutcome.quotaExceeded
          : OperationOutcome.failed;
        this.#complete(epoch, queue, trackId, operation, outcome);
      },
    );
  }

  #complete(epoch, queue, trackId, operation, outcome) {
    if (this.#closed) {
      return;
    }
    if (epoch !== this.#epoch) {
      return;
    }
    this.#sink.operation(operation, trackId, outcome, rangesOf(queue.sourceBuffer));
    this.#settleThenEnd();
  }

  #settleThenEnd() {
    if (!this.#endRequested || this.#closed || this.#mediaSource === null) {
      return;
    }
    const buffers = [...this.#tracks.values()].map((track) => track.queue.sourceBuffer);
    if (buffers.some((buffer) => buffer.updating)) {
      return;
    }
    if (this.#mediaSource.readyState === "ended") {
      this.#endRequested = false;
      return;
    }
    if (this.#mediaSource.readyState !== "open") {
      return;
    }
    this.#endRequested = false;
    try {
      this.#mediaSource.endOfStream();
    } catch (error) {
      this.#fail(ElementErrorKind.decode, `endOfStream failed: ${error?.message}`);
    }
  }

  #abortBuffer(buffer) {
    try {
      if (this.#mediaSource?.readyState === "open") {
        buffer.abort();
      }
    } catch {
      return;
    }
  }

  #onElementEvent(event) {
    if (this.#closed) {
      return;
    }
    if (event.type === "error") {
      const code = this.#element.error?.code;
      const message = this.#element.error?.message || "Media element error";
      const kind = code === 3
        ? ElementErrorKind.decode
        : code === 4
          ? ElementErrorKind.notSupported
          : ElementErrorKind.sourceClosed;
      this.#fail(kind, message);
      return;
    }
    this.#emitSnapshot();
  }

  #emitSnapshot() {
    if (this.#closed) {
      return;
    }
    const element = this.#element;
    const quality = typeof element.getVideoPlaybackQuality === "function"
      ? element.getVideoPlaybackQuality()
      : null;
    const readyState = Math.min(4, Math.max(0, element.readyState | 0));
    const seeking = element.seeking === true;
    const ended = element.ended === true;
    const advancing = !element.paused && !seeking && !ended
      && element.playbackRate > 0 && readyState >= 3;
    this.#sink.element({
      epoch: this.#epoch,
      observedAt: this.#now() / 1000,
      currentTime: element.currentTime,
      readyState,
      advancing,
      seeking,
      ended,
      totalVideoFrames: quality?.totalVideoFrames ?? 0,
      droppedVideoFrames: quality?.droppedVideoFrames ?? 0,
      corruptedVideoFrames: quality?.corruptedVideoFrames ?? 0,
      displayWidth: this.#display.width,
      displayHeight: this.#display.height,
      videoHeight: Math.max(0, element.videoHeight | 0),
    });
  }

  #startTimer() {
    if (this.#timer !== null || this.#options.snapshotIntervalMs <= 0) {
      return;
    }
    this.#timer = this.#api.setInterval(() => {
      if (!this.#element.paused && !this.#element.seeking) {
        this.#emitSnapshot();
      }
    }, this.#options.snapshotIntervalMs);
  }

  #stopTimer() {
    if (this.#timer !== null) {
      this.#api.clearInterval(this.#timer);
      this.#timer = null;
    }
  }

  #listen(target, name, listener) {
    target.addEventListener(name, listener);
    this.#listeners.push([target, name, listener]);
  }

  #scheduleSnapshot() {
    queueMicrotask(() => this.#emitSnapshot());
  }

  #fail(kind, message) {
    queueMicrotask(() => {
      if (!this.#closed) {
        this.#sink.error(kind, message);
      }
    });
  }

  static readyStateName(value) {
    return readyStates[value];
  }
}
