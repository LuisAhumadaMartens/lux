class LuxAudioOutputProcessor extends AudioWorkletProcessor {
  #channelCount;
  #epoch;
  #lowWatermark = Math.ceil(sampleRate / 10);
  #targetFrames = Math.ceil(sampleRate / 5);
  #queue;
  #readOffset = 0;
  #framesQueued = 0;
  #framesWanted = 0;
  #underrunFrames = 0;
  #paused = true;

  constructor({ processorOptions: { channelCount, epoch = 0 } }) {
    super();
    this.#channelCount = channelCount;
    this.#epoch = epoch;
    this.#queue = new Float32Array(this.#targetFrames * channelCount);
    this.port.onmessage = ({ data }) => this.#receive(data);
  }

  #receive({ type, epoch, samples }) {
    if (type === "pause" || type === "resume") {
      this.#paused = type === "pause";
      return;
    }
    if (type === "discard" && epoch > this.#epoch) {
      this.#epoch = epoch;
      this.#readOffset = 0;
      this.#framesQueued = 0;
      this.#framesWanted = 0;
      this.#underrunFrames = 0;
      return;
    }
    if (type !== "samples" || epoch !== this.#epoch || this.#framesWanted === 0 ||
        !(samples instanceof Float32Array) || samples.length % this.#channelCount !== 0) {
      return;
    }

    const frames = Math.min(samples.length / this.#channelCount, this.#framesWanted);
    const length = frames * this.#channelCount;
    const writeOffset =
      (this.#readOffset + this.#framesQueued * this.#channelCount) % this.#queue.length;
    const firstLength = Math.min(length, this.#queue.length - writeOffset);
    this.#queue.set(samples.subarray(0, firstLength), writeOffset);
    this.#queue.set(samples.subarray(firstLength, length));
    this.#framesQueued += frames;
    this.#framesWanted = 0;
  }

  process(_inputs, [output]) {
    if (!output?.length) {
      return true;
    }

    const quantum = output[0].length;
    const frames = this.#paused ? 0 : Math.min(quantum, this.#framesQueued);
    const channels = Math.min(output.length, this.#channelCount);
    let readOffset = this.#readOffset;
    for (let frame = 0; frame < frames; ++frame) {
      for (let channel = 0; channel < channels; ++channel) {
        output[channel][frame] = this.#queue[readOffset + channel];
      }
      readOffset += this.#channelCount;
      if (readOffset === this.#queue.length) {
        readOffset = 0;
      }
    }
    for (let channel = 0; channel < output.length; ++channel) {
      output[channel].fill(0, channel < channels ? frames : 0);
    }
    if (this.#paused) return true;
    this.#readOffset = readOffset;
    this.#framesQueued -= frames;
    this.#underrunFrames += quantum - frames;

    if (this.#framesWanted === 0 && this.#framesQueued < this.#lowWatermark) {
      this.#framesWanted = this.#targetFrames - this.#framesQueued;
      this.port.postMessage({
        type: "demand",
        epoch: this.#epoch,
        framesWanted: this.#framesWanted,
        framesQueued: this.#framesQueued,
        contextTime: currentTime + quantum / sampleRate,
        underrunFrames: this.#underrunFrames,
      });
    }
    return true;
  }
}

registerProcessor("lux-audio-output", LuxAudioOutputProcessor);
