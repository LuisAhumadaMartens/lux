export class SourceBufferQueue {
  #pending = 0;

  constructor(sourceBuffer, { currentTime, backBufferSeconds, evictOnQuota = true }) {
    if (typeof currentTime !== "function" ||
        !Number.isFinite(backBufferSeconds) || backBufferSeconds < 0) {
      throw new TypeError("A playhead callback and non-negative back buffer are required");
    }
    this.sourceBuffer = sourceBuffer;
    this.currentTime = currentTime;
    this.backBufferSeconds = backBufferSeconds;
    this.evictOnQuota = evictOnQuota;
    this.tail = Promise.resolve();
    this.disposed = false;
    this.cancelUpdate = null;
  }

  append(bytes) {
    return this.enqueue(async () => {
      try {
        await this.update(() => this.sourceBuffer.appendBuffer(bytes));
      } catch (error) {
        if (error?.name !== "QuotaExceededError" || this.disposed || !this.evictOnQuota) {
          throw error;
        }
        const time = this.currentTime();
        if (!Number.isFinite(time)) {
          throw new TypeError("The playhead must be finite");
        }
        const ranges = this.sourceBuffer.buffered;
        const cutoff = time - this.backBufferSeconds;
        if (ranges.length === 0 || cutoff <= ranges.start(0)) {
          throw error;
        }
        const end = Math.min(cutoff, ranges.end(ranges.length - 1));
        await this.update(() => this.sourceBuffer.remove(ranges.start(0), end));
        await this.update(() => this.sourceBuffer.appendBuffer(bytes));
      }
    });
  }

  remove(start, end) {
    return this.enqueue(() => this.update(() => this.sourceBuffer.remove(start, end)));
  }

  changeType(type) {
    return this.enqueue(() => this.sourceBuffer.changeType(type));
  }

  setTimestampOffset(offset) {
    return this.enqueue(() => {
      this.sourceBuffer.timestampOffset = offset;
    });
  }

  get idle() {
    return this.#pending === 0 && !this.sourceBuffer.updating;
  }

  dispose({ drainUpdate = false } = {}) {
    this.disposed = true;
    if (!drainUpdate) this.cancelUpdate?.();
    return this.tail;
  }

  enqueue(operation) {
    this.#pending++;
    const result = this.tail.then(() => {
      if (this.disposed) throw new Error("SourceBuffer queue is disposed");
      if (this.sourceBuffer.updating) {
        throw new Error("SourceBuffer is updating outside the queue");
      }
      return operation();
    }).finally(() => this.#pending--);
    this.tail = result.catch(() => {});
    return result;
  }

  update(operation) {
    if (this.disposed) {
      return Promise.reject(new Error("SourceBuffer queue is disposed"));
    }
    return new Promise((resolve, reject) => {
      const buffer = this.sourceBuffer;
      let failure;
      const cleanup = () => {
        buffer.removeEventListener("error", onError);
        buffer.removeEventListener("abort", onAbort);
        buffer.removeEventListener("updateend", onEnd);
        this.cancelUpdate = null;
      };
      const onError = () => {
        failure = new Error("SourceBuffer update failed");
      };
      const onAbort = () => {
        failure = new Error("SourceBuffer update aborted");
      };
      const onEnd = () => {
        cleanup();
        if (failure) reject(failure);
        else resolve();
      };
      this.cancelUpdate = () => {
        cleanup();
        reject(new Error("SourceBuffer queue is disposed"));
      };
      buffer.addEventListener("error", onError);
      buffer.addEventListener("abort", onAbort);
      buffer.addEventListener("updateend", onEnd);
      try {
        operation();
      } catch (error) {
        cleanup();
        reject(error);
      }
    });
  }
}
