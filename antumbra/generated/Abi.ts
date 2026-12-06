export enum LuxStatus {
  Ok = 0,
  InvalidArgument = 1,
  InvalidHandle = 2,
  Unsupported = 3,
  BufferTooSmall = 4,
  WrongThread = 5,
}

export enum LuxEventType {
  LoadStart = 0,
  Progress = 1,
  Suspend = 2,
  Abort = 3,
  Error = 4,
  Emptied = 5,
  Stalled = 6,
  LoadedMetadata = 7,
  LoadedData = 8,
  CanPlay = 9,
  CanPlayThrough = 10,
  Playing = 11,
  Waiting = 12,
  Seeking = 13,
  Seeked = 14,
  Ended = 15,
  DurationChange = 16,
  TimeUpdate = 17,
  Play = 18,
  Pause = 19,
  RateChange = 20,
  Resize = 21,
  VolumeChange = 22,
  Warning = 23,
}

export enum LuxTextTrackKind {
  Subtitles = 0,
  Captions = 1,
  Descriptions = 2,
  Chapters = 3,
  Metadata = 4,
}

export enum LuxTextTrackMode {
  Disabled = 0,
  Hidden = 1,
  Showing = 2,
}

export enum LuxPreload {
  None = 0,
  Metadata = 1,
  Auto = 2,
}

export enum LuxTimeRangeKind {
  Buffered = 0,
  Seekable = 1,
}

export enum LuxStatistic {
  AverageInitialStartupTime = 0,
  StartupFailures = 1,
  PlaybackFailurePercentage = 2,
  AveragePlaybackStalledCount = 3,
  AverageStalledTimePercentage = 4,
  AveragePlaybackBitrate = 5,
  AverageSegmentBitrate = 6,
  RenditionSwitchCount = 7,
  DroppedFrames = 8,
  LiveLatency = 9,
}

export interface LuxLoadStartEvent {
  readonly type: LuxEventType.LoadStart;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxProgressEvent {
  readonly type: LuxEventType.Progress;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxSuspendEvent {
  readonly type: LuxEventType.Suspend;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxAbortEvent {
  readonly type: LuxEventType.Abort;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxErrorEvent {
  readonly type: LuxEventType.Error;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
  readonly errorCode: number;
}

export interface LuxEmptiedEvent {
  readonly type: LuxEventType.Emptied;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxStalledEvent {
  readonly type: LuxEventType.Stalled;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxLoadedMetadataEvent {
  readonly type: LuxEventType.LoadedMetadata;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxLoadedDataEvent {
  readonly type: LuxEventType.LoadedData;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxCanPlayEvent {
  readonly type: LuxEventType.CanPlay;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxCanPlayThroughEvent {
  readonly type: LuxEventType.CanPlayThrough;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxPlayingEvent {
  readonly type: LuxEventType.Playing;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxWaitingEvent {
  readonly type: LuxEventType.Waiting;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxSeekingEvent {
  readonly type: LuxEventType.Seeking;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxSeekedEvent {
  readonly type: LuxEventType.Seeked;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxEndedEvent {
  readonly type: LuxEventType.Ended;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxDurationChangeEvent {
  readonly type: LuxEventType.DurationChange;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxTimeUpdateEvent {
  readonly type: LuxEventType.TimeUpdate;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxPlayEvent {
  readonly type: LuxEventType.Play;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxPauseEvent {
  readonly type: LuxEventType.Pause;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxRateChangeEvent {
  readonly type: LuxEventType.RateChange;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxResizeEvent {
  readonly type: LuxEventType.Resize;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxVolumeChangeEvent {
  readonly type: LuxEventType.VolumeChange;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
}

export interface LuxWarningEvent {
  readonly type: LuxEventType.Warning;
  readonly sequence: bigint;
  readonly currentTime: number;
  readonly duration: number;
  readonly errorCode: number;
}

export type LuxEvent =
  | LuxLoadStartEvent
  | LuxProgressEvent
  | LuxSuspendEvent
  | LuxAbortEvent
  | LuxErrorEvent
  | LuxEmptiedEvent
  | LuxStalledEvent
  | LuxLoadedMetadataEvent
  | LuxLoadedDataEvent
  | LuxCanPlayEvent
  | LuxCanPlayThroughEvent
  | LuxPlayingEvent
  | LuxWaitingEvent
  | LuxSeekingEvent
  | LuxSeekedEvent
  | LuxEndedEvent
  | LuxDurationChangeEvent
  | LuxTimeUpdateEvent
  | LuxPlayEvent
  | LuxPauseEvent
  | LuxRateChangeEvent
  | LuxResizeEvent
  | LuxVolumeChangeEvent
  | LuxWarningEvent
;
