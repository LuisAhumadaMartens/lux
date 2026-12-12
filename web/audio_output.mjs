export const AudioOutputState = Object.freeze({
  closed: 0,
  suspended: 1,
  running: 2,
  notAllowed: 3,
  failed: 4,
});

const workletUrl = new URL("./audio_output.worklet.mjs", import.meta.url);

function latency(value) {
  return Number.isFinite(value) && value >= 0 ? value : 0;
}

export class AudioOutput {
  #api;
  #onDemand;
  #onState;
  #session = null;

  constructor({ api, onDemand, onState }) {
    this.#api = api;
    this.#onDemand = onDemand;
    this.#onState = onState;
  }

  get contextTime() {
    return this.#session?.context.currentTime ?? 0;
  }

  get hasPendingFrames() {
    return this.#session?.hasPendingFrames ?? false;
  }

  open(sampleRate, channelCount, epoch) {
    if (this.#session) return false;
    let context;
    try {
      context = new this.#api.AudioContext({ sampleRate });
    } catch {
      return false;
    }
    const session = {
      context,
      channelCount,
      epoch,
      node: null,
      demand: null,
      hasPendingFrames: false,
      paused: true,
      resuming: false,
      state: AudioOutputState.suspended,
      ready: null,
    };
    this.#session = session;
    session.ready = this.#prepare(session);
    return true;
  }

  async #prepare(session) {
    try {
      await session.context.audioWorklet.addModule(workletUrl);
      if (this.#session !== session) return false;
      const node = new this.#api.AudioWorkletNode(session.context, "lux-audio-output", {
        numberOfInputs: 0,
        numberOfOutputs: 1,
        outputChannelCount: [session.channelCount],
        processorOptions: { channelCount: session.channelCount, epoch: session.epoch },
      });
      session.node = node;
      node.port.onmessage = ({ data }) => this.#receiveDemand(session, data);
      node.connect(session.context.destination);
      return true;
    } catch (error) {
      await Promise.resolve();
      this.#setState(session, AudioOutputState.failed, String(error));
      return false;
    }
  }

  #setState(session, state, message = "") {
    if (this.#session !== session || session.state === state) return;
    session.state = state;
    this.#onState(state, message);
  }

  resume() {
    const session = this.#session;
    if (!session || session.state === AudioOutputState.failed) return false;
    if (session.state === AudioOutputState.running) {
      if (session.paused) session.node.port.postMessage({ type: "resume" });
      session.paused = false;
      return false;
    }
    session.paused = false;
    if (session.resuming) return false;
    if (this.#api.navigator?.userActivation?.hasBeenActive === false) {
      session.state = AudioOutputState.notAllowed;
      return true;
    }
    session.state = AudioOutputState.suspended;
    session.resuming = true;
    void this.#resume(session);
    return false;
  }

  pause() {
    const session = this.#session;
    if (!session || session.paused) return;
    session.paused = true;
    session.node?.port.postMessage({ type: "pause" });
  }

  async #resume(session) {
    try {
      const resumed = session.context.resume();
      const ready = session.ready.then((prepared) => {
        if (!prepared) throw new Error("Audio worklet setup did not complete");
      });
      await Promise.all([ready, resumed]);
    } catch (error) {
      await Promise.resolve();
      session.resuming = false;
      if (!session.paused && session.state !== AudioOutputState.failed) {
        this.#setState(session, AudioOutputState.notAllowed, String(error));
      }
      return;
    }
    session.resuming = false;
    if (this.#session !== session) return;
    if (!session.paused) session.node.port.postMessage({ type: "resume" });
    this.#setState(session, AudioOutputState.running);
  }

  #receiveDemand(session, demand) {
    if (this.#session !== session || demand?.type !== "demand" || demand.epoch !== session.epoch) return;
    session.hasPendingFrames = demand.framesQueued > 0;
    session.demand = demand;
    try {
      if (!session.paused && session.state === AudioOutputState.running) {
        this.#onDemand({
          ...demand,
          baseLatency: latency(session.context.baseLatency),
          outputLatency: latency(session.context.outputLatency),
        });
      }
    } finally {
      if (this.#session === session && session.demand === demand) {
        this.write(demand.epoch, new Float32Array());
      }
    }
  }

  write(epoch, samples) {
    const session = this.#session;
    if (!session) return false;
    if (epoch !== session.epoch) return true;
    const demand = session.demand;
    if (!demand || samples.length % session.channelCount !== 0
        || samples.length / session.channelCount > demand.framesWanted) return false;
    const owned = samples.slice();
    session.node.port.postMessage({ type: "samples", epoch, samples: owned }, [owned.buffer]);
    session.hasPendingFrames ||= samples.length > 0;
    session.demand = null;
    return true;
  }

  discard(epoch) {
    const session = this.#session;
    if (!session) return;
    session.epoch = epoch;
    session.demand = null;
    session.hasPendingFrames = false;
    session.node?.port.postMessage({ type: "discard", epoch });
  }

  close() {
    const session = this.#session;
    if (!session) return;
    this.#session = null;
    if (session.node) {
      session.node.port.onmessage = null;
      session.node.port.close();
      session.node.disconnect();
    }
    void session.context.close().catch(() => {});
  }
}
