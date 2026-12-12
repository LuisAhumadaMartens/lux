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
  DisplayWidth = 10,
  DisplayHeight = 11,
  OverloadHeight = 12,
  RenditionCapHeight = 13,
  RenditionCapReason = 14,
}

export enum LuxRenditionCapReason {
  Display = 0,
  Decode = 1,
  Setting = 2,
}

export enum LuxUiLayout {
  Desktop = 0,
  Mobile = 1,
  Tv = 2,
}

export enum LuxUiSection {
  Controls = 0,
  Menu = 1,
  SeekBar = 2,
  Focus = 3,
  Announcements = 4,
  Modes = 5,
}

export enum LuxUiPresentation {
  Inline = 0,
  Fullscreen = 1,
  PictureInPicture = 2,
}

export enum LuxUiDirection {
  Up = 0,
  Down = 1,
  Left = 2,
  Right = 3,
}

export enum LuxUiEffect {
  RequestPresentation = 0,
  BackToApp = 1,
  CustomAction = 2,
  MenuChoice = 3,
  SkipAd = 4,
  SetCaptionMirroring = 5,
}

export enum LuxUiIntent {
  TogglePlay = 0,
  Play = 1,
  Pause = 2,
  SeekSteps = 3,
  SeekToFraction = 4,
  ScrubBegin = 5,
  ScrubMove = 6,
  ScrubEnd = 7,
  ScrubCancel = 8,
  SetVolume = 9,
  VolumeSteps = 10,
  ToggleMute = 11,
  ToggleFullscreen = 12,
  ShowControls = 13,
  HideControls = 14,
  ToggleControls = 15,
  PointerActivity = 16,
  PointerEntered = 17,
  PointerLeft = 18,
  Navigate = 19,
  Back = 20,
  ActivateFocused = 21,
  Activate = 22,
  FocusControl = 23,
  FocusTraverse = 24,
  FocusChrome = 25,
  MoveFocus = 26,
  OpenMenu = 27,
  MenuNavigate = 28,
  MenuBack = 29,
  MenuActivate = 30,
  MenuPick = 31,
  SkipAd = 32,
  ActivateCustom = 33,
  PassBack = 34,
  EnterPip = 35,
  ExitPip = 36,
  TogglePip = 37,
  CancelPip = 38,
  AppBackgrounded = 39,
  AppForegrounded = 40,
  ToggleCaptions = 41,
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
