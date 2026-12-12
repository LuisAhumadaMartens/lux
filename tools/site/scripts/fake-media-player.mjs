export class FakeMediaPlayer extends EventTarget {
  constructor(settings = {}) {
    super();
    this.settings = { ...settings };
    this.sourceValue = "";
    this.paused = true;
    this.ended = false;
    this.currentTime = 0;
    this.duration = Number.NaN;
    this.buffered = [];
    this.seekable = [];
    this.volume = 1;
    this.muted = false;
    this.playbackRate = 1;
    this.readyState = 4;
    this.seeking = false;
    this.error = null;
    this.autoplay = false;
    this.tracks = [];
    this.statistics = { droppedFrames: 3, averagePlaybackBitrateKbps: 1200, renditionSwitchCount: 2, displayWidth: 1280, displayHeight: 720, renditionCapHeight: 720, renditionCapReason: "display" };
    this.calls = [];
  }

  get src() {
    return this.sourceValue;
  }

  set src(value) {
    this.calls.push(["src", value]);
    this.sourceValue = value;
  }

  getSetting(key) {
    if (!Object.hasOwn(this.settings, key)) {
      throw new RangeError(`Unknown setting ${key}`);
    }
    return this.settings[key];
  }

  getTextTracks() {
    return this.tracks;
  }

  addTextTrackFromUrl(url, kind, label, language) {
    this.calls.push(["addTextTrackFromUrl", url, kind, label, language]);
    const track = {
      kind,
      label,
      language,
      url,
      mode: 0,
      disposed: false,
      dispose() {
        this.disposed = true;
      },
    };
    this.tracks.push(track);
    return track;
  }

  getStatistics() {
    return this.statistics;
  }

  play() {
    this.calls.push(["play"]);
    this.paused = false;
    this.emit("play");
    this.emit("playing");
    return Promise.resolve();
  }

  pause() {
    this.calls.push(["pause"]);
    this.paused = true;
    this.emit("pause");
  }

  emit(type) {
    this.dispatchEvent(new CustomEvent(type, { detail: { type } }));
  }
}
