import {
  frameStampMinimumSize,
  readQuarterStamp,
  unpackFrameStamp,
} from "./frame_stamp.mjs";

export const evidenceSchema = 1;
export const evidenceProducer = "web";
export const evidenceBound = 4096;
export const evidenceMediaEvents = Object.freeze([
  "loadstart",
  "durationchange",
  "loadedmetadata",
  "loadeddata",
  "canplay",
  "canplaythrough",
  "play",
  "playing",
  "pause",
  "waiting",
  "seeked",
  "ended",
  "emptied",
  "stalled",
  "suspend",
  "ratechange",
  "timeupdate",
  "error",
]);

const recordFields = Object.freeze({
  video_presented: [
    "track",
    "pts_us",
    "clock_us",
    "duration_us",
    "stream",
    "frame",
    "presented_frames",
  ],
  media_event: ["event", "current_time_us"],
  seek: ["mode", "target_us", "resolved_us"],
  lost: ["count"],
});

const quarterSize = 128;
const staleFrameToleranceUs = 1000;
const maximumTicketStarts = 8;
const nanosecondsPerMillisecond = 1e6;
const microsecondsPerSecond = 1e6;

export function formatEvidenceHeader(producer = evidenceProducer) {
  return JSON.stringify({ schema: evidenceSchema, kind: "header", producer });
}

export function formatEvidenceRecord(record) {
  const fields = recordFields[record.kind];
  if (fields === undefined) {
    throw new RangeError(`The web producer does not write ${record.kind} records`);
  }
  const line = { t: record.t, kind: record.kind };
  if (record.ticket !== undefined && record.ticket !== 0) {
    line.ticket = record.ticket;
  }
  for (const name of fields) {
    const value = record[name];
    if (value !== undefined && value !== null) {
      line[name] = value;
    }
  }
  return JSON.stringify(line);
}

function microseconds(seconds) {
  return Math.round(seconds * microsecondsPerSecond);
}

function nanoseconds(milliseconds) {
  return Math.max(0, Math.round(milliseconds * nanosecondsPerMillisecond));
}

function isDocumentTime(milliseconds) {
  return Number.isFinite(milliseconds) && milliseconds >= 0;
}

export const staleFrame = Object.freeze({ stale: true });

function captureVideoFrame(video) {
  return typeof VideoFrame === "function" ? new VideoFrame(video) : null;
}

export function createCanvasStampReader(options = {}) {
  const size = options.size ?? quarterSize;
  const captureFrame = options.captureFrame ?? captureVideoFrame;
  const createCanvas =
    options.createCanvas ??
    (() =>
      typeof OffscreenCanvas === "function"
        ? new OffscreenCanvas(size, size)
        : Object.assign(document.createElement("canvas"), { width: size, height: size }));
  let context = null;
  let luma = null;
  return function readStamp(video, metadata) {
    const width = video.videoWidth;
    const height = video.videoHeight;
    if (width < frameStampMinimumSize || height < frameStampMinimumSize) {
      return null;
    }
    if (context === null) {
      context = createCanvas().getContext("2d", { willReadFrequently: true });
      luma = new Uint8Array(size * size);
    }
    const captured = metadata === undefined ? null : captureFrame(video);
    try {
      if (
        captured !== null &&
        Math.abs(captured.timestamp - microseconds(metadata.mediaTime)) > staleFrameToleranceUs
      ) {
        return staleFrame;
      }
      const image = options.drawVideoElement ? video : captured ?? video;
      context.drawImage(image, 0, 0, width >> 1, height >> 1, 0, 0, size, size);
    } finally {
      captured?.close();
    }
    const { data } = context.getImageData(0, 0, size, size);
    for (let index = 0; index < luma.length; index += 1) {
      const offset = index * 4;
      luma[index] = (data[offset] * 299 + data[offset + 1] * 587 + data[offset + 2] * 114) / 1000;
    }
    return readQuarterStamp({ bytes: luma, size });
  };
}

export function createEvidenceRecorder(video, options = {}) {
  const now = options.now ?? (() => performance.now());
  const bound = options.bound ?? evidenceBound;
  const readStamp = options.readStamp ?? createCanvasStampReader();
  const events = options.events ?? evidenceMediaEvents;
  let pending = [];
  let refused = 0;
  let headerWritten = false;
  let ticket = 1;
  const ticketStarts = [];
  let stopped = false;
  let callback = null;

  function write(record) {
    if (pending.length >= bound) {
      refused += 1;
      return;
    }
    pending.push(formatEvidenceRecord(record));
  }

  function currentTimeUs() {
    return microseconds(video.currentTime);
  }

  function ticketOf(presentedAt) {
    if (!isDocumentTime(presentedAt)) {
      return ticket;
    }
    for (let index = ticketStarts.length - 1; index >= 0; index -= 1) {
      if (ticketStarts[index].at <= presentedAt) {
        return ticketStarts[index].ticket;
      }
    }
    return ticketStarts.length === 0 ? ticket : ticketStarts[0].ticket - 1;
  }

  function onEvent(event) {
    if (stopped) {
      return;
    }
    const at = now();
    const t = nanoseconds(at);
    if (event.type === "seeking") {
      ticket += 1;
      ticketStarts.push({ ticket, at });
      if (ticketStarts.length > maximumTicketStarts) {
        ticketStarts.shift();
      }
      write({
        t,
        kind: "seek",
        ticket,
        mode: "accurate",
        target_us: currentTimeUs(),
      });
    }
    write({ t, kind: "media_event", event: event.type, current_time_us: currentTimeUs() });
  }

  function onFrame(frameNow, metadata) {
    if (stopped) {
      return;
    }
    callback = video.requestVideoFrameCallback(onFrame);
    const word = readStamp(video, metadata);
    if (word === staleFrame) {
      return;
    }
    const stamp = word === null || word === undefined ? null : unpackFrameStamp(word);
    write({
      t: nanoseconds(isDocumentTime(metadata.expectedDisplayTime) ? metadata.expectedDisplayTime : frameNow),
      kind: "video_presented",
      ticket: ticketOf(metadata.presentationTime),
      pts_us: microseconds(metadata.mediaTime),
      stream: stamp?.stream,
      frame: stamp?.frame,
      presented_frames: metadata.presentedFrames,
    });
  }

  const listened = [...events, "seeking"];
  for (const name of listened) {
    video.addEventListener(name, onEvent);
  }
  if (typeof video.requestVideoFrameCallback === "function") {
    callback = video.requestVideoFrameCallback(onFrame);
  }

  return {
    lines() {
      const lines = [];
      if (!headerWritten) {
        headerWritten = true;
        lines.push(formatEvidenceHeader());
      }
      lines.push(...pending);
      if (refused > 0) {
        lines.push(formatEvidenceRecord({ t: nanoseconds(now()), kind: "lost", count: refused }));
        refused = 0;
      }
      pending = [];
      return lines;
    },
    stop() {
      if (stopped) {
        return;
      }
      stopped = true;
      for (const name of listened) {
        video.removeEventListener(name, onEvent);
      }
      if (callback !== null) {
        video.cancelVideoFrameCallback(callback);
        callback = null;
      }
    },
  };
}
