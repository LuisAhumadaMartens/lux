package cat.lux

enum class LuxStatus(val value: Int) {
  Ok(0),
  InvalidArgument(1),
  InvalidHandle(2),
  Unsupported(3),
  BufferTooSmall(4),
  WrongThread(5),
}

enum class LuxEventType(val value: UInt) {
  LoadStart(0u),
  Progress(1u),
  Suspend(2u),
  Abort(3u),
  Error(4u),
  Emptied(5u),
  Stalled(6u),
  LoadedMetadata(7u),
  LoadedData(8u),
  CanPlay(9u),
  CanPlayThrough(10u),
  Playing(11u),
  Waiting(12u),
  Seeking(13u),
  Seeked(14u),
  Ended(15u),
  DurationChange(16u),
  TimeUpdate(17u),
  Play(18u),
  Pause(19u),
  RateChange(20u),
  Resize(21u),
  VolumeChange(22u),
  Warning(23u),
}

enum class LuxTextTrackKind(val value: UInt) {
  Subtitles(0u),
  Captions(1u),
  Descriptions(2u),
  Chapters(3u),
  Metadata(4u),
}

enum class LuxTextTrackMode(val value: UInt) {
  Disabled(0u),
  Hidden(1u),
  Showing(2u),
}

enum class LuxPreload(val value: UInt) {
  None(0u),
  Metadata(1u),
  Auto(2u),
}

enum class LuxTimeRangeKind(val value: UInt) {
  Buffered(0u),
  Seekable(1u),
}

enum class LuxStatistic(val value: UInt) {
  AverageInitialStartupTime(0u),
  StartupFailures(1u),
  PlaybackFailurePercentage(2u),
  AveragePlaybackStalledCount(3u),
  AverageStalledTimePercentage(4u),
  AveragePlaybackBitrate(5u),
  AverageSegmentBitrate(6u),
  RenditionSwitchCount(7u),
  DroppedFrames(8u),
  LiveLatency(9u),
  DisplayWidth(10u),
  DisplayHeight(11u),
  OverloadHeight(12u),
  RenditionCapHeight(13u),
  RenditionCapReason(14u),
}

enum class LuxRenditionCapReason(val value: UInt) {
  Display(0u),
  Decode(1u),
  Setting(2u),
}

enum class LuxUiLayout(val value: UInt) {
  Desktop(0u),
  Mobile(1u),
  Tv(2u),
}

enum class LuxUiSection(val value: UInt) {
  Controls(0u),
  Menu(1u),
  SeekBar(2u),
  Focus(3u),
  Announcements(4u),
  Modes(5u),
}

enum class LuxUiPresentation(val value: UInt) {
  Inline(0u),
  Fullscreen(1u),
  PictureInPicture(2u),
}

enum class LuxUiDirection(val value: UInt) {
  Up(0u),
  Down(1u),
  Left(2u),
  Right(3u),
}

enum class LuxUiEffect(val value: UInt) {
  RequestPresentation(0u),
  BackToApp(1u),
  CustomAction(2u),
  MenuChoice(3u),
  SkipAd(4u),
  SetCaptionMirroring(5u),
}

enum class LuxUiIntent(val value: UInt) {
  TogglePlay(0u),
  Play(1u),
  Pause(2u),
  SeekSteps(3u),
  SeekToFraction(4u),
  ScrubBegin(5u),
  ScrubMove(6u),
  ScrubEnd(7u),
  ScrubCancel(8u),
  SetVolume(9u),
  VolumeSteps(10u),
  ToggleMute(11u),
  ToggleFullscreen(12u),
  ShowControls(13u),
  HideControls(14u),
  ToggleControls(15u),
  PointerActivity(16u),
  PointerEntered(17u),
  PointerLeft(18u),
  Navigate(19u),
  Back(20u),
  ActivateFocused(21u),
  Activate(22u),
  FocusControl(23u),
  FocusTraverse(24u),
  FocusChrome(25u),
  MoveFocus(26u),
  OpenMenu(27u),
  MenuNavigate(28u),
  MenuBack(29u),
  MenuActivate(30u),
  MenuPick(31u),
  SkipAd(32u),
  ActivateCustom(33u),
  PassBack(34u),
  EnterPip(35u),
  ExitPip(36u),
  TogglePip(37u),
  CancelPip(38u),
  AppBackgrounded(39u),
  AppForegrounded(40u),
  ToggleCaptions(41u),
}

sealed interface LuxEvent {
  val type: LuxEventType
  val sequence: ULong
  val currentTime: Double
  val duration: Double
  val errorCode: UInt?
    get() = null
}

data class LuxLoadStartEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.LoadStart
}

data class LuxProgressEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Progress
}

data class LuxSuspendEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Suspend
}

data class LuxAbortEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Abort
}

data class LuxErrorEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double,
  override val errorCode: UInt
) : LuxEvent {
  override val type = LuxEventType.Error
}

data class LuxEmptiedEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Emptied
}

data class LuxStalledEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Stalled
}

data class LuxLoadedMetadataEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.LoadedMetadata
}

data class LuxLoadedDataEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.LoadedData
}

data class LuxCanPlayEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.CanPlay
}

data class LuxCanPlayThroughEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.CanPlayThrough
}

data class LuxPlayingEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Playing
}

data class LuxWaitingEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Waiting
}

data class LuxSeekingEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Seeking
}

data class LuxSeekedEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Seeked
}

data class LuxEndedEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Ended
}

data class LuxDurationChangeEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.DurationChange
}

data class LuxTimeUpdateEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.TimeUpdate
}

data class LuxPlayEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Play
}

data class LuxPauseEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Pause
}

data class LuxRateChangeEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.RateChange
}

data class LuxResizeEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.Resize
}

data class LuxVolumeChangeEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double
) : LuxEvent {
  override val type = LuxEventType.VolumeChange
}

data class LuxWarningEvent(
  override val sequence: ULong,
  override val currentTime: Double,
  override val duration: Double,
  override val errorCode: UInt
) : LuxEvent {
  override val type = LuxEventType.Warning
}
