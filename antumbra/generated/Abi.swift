public enum LuxStatus: Int32 {
  case ok = 0
  case invalidArgument = 1
  case invalidHandle = 2
  case unsupported = 3
  case bufferTooSmall = 4
  case wrongThread = 5
}

public enum LuxEventType: UInt32 {
  case loadStart = 0
  case progress = 1
  case suspend = 2
  case abort = 3
  case error = 4
  case emptied = 5
  case stalled = 6
  case loadedMetadata = 7
  case loadedData = 8
  case canPlay = 9
  case canPlayThrough = 10
  case playing = 11
  case waiting = 12
  case seeking = 13
  case seeked = 14
  case ended = 15
  case durationChange = 16
  case timeUpdate = 17
  case play = 18
  case pause = 19
  case rateChange = 20
  case resize = 21
  case volumeChange = 22
  case warning = 23
}

public enum LuxTextTrackKind: UInt32 {
  case subtitles = 0
  case captions = 1
  case descriptions = 2
  case chapters = 3
  case metadata = 4
}

public enum LuxTextTrackMode: UInt32 {
  case disabled = 0
  case hidden = 1
  case showing = 2
}

public enum LuxPreload: UInt32 {
  case none = 0
  case metadata = 1
  case auto = 2
}

public enum LuxTimeRangeKind: UInt32 {
  case buffered = 0
  case seekable = 1
}

public enum LuxStatistic: UInt32 {
  case averageInitialStartupTime = 0
  case startupFailures = 1
  case playbackFailurePercentage = 2
  case averagePlaybackStalledCount = 3
  case averageStalledTimePercentage = 4
  case averagePlaybackBitrate = 5
  case averageSegmentBitrate = 6
  case renditionSwitchCount = 7
  case droppedFrames = 8
  case liveLatency = 9
  case displayWidth = 10
  case displayHeight = 11
  case overloadHeight = 12
  case renditionCapHeight = 13
  case renditionCapReason = 14
}

public enum LuxRenditionCapReason: UInt32 {
  case display = 0
  case decode = 1
  case setting = 2
}

public enum LuxUiLayout: UInt32 {
  case desktop = 0
  case mobile = 1
  case tv = 2
}

public enum LuxUiSection: UInt32 {
  case controls = 0
  case menu = 1
  case seekBar = 2
  case focus = 3
  case announcements = 4
  case modes = 5
}

public enum LuxUiPresentation: UInt32 {
  case inline = 0
  case fullscreen = 1
  case pictureInPicture = 2
}

public enum LuxUiDirection: UInt32 {
  case up = 0
  case down = 1
  case left = 2
  case right = 3
}

public enum LuxUiEffect: UInt32 {
  case requestPresentation = 0
  case backToApp = 1
  case customAction = 2
  case menuChoice = 3
  case skipAd = 4
  case setCaptionMirroring = 5
}

public enum LuxUiIntent: UInt32 {
  case togglePlay = 0
  case play = 1
  case pause = 2
  case seekSteps = 3
  case seekToFraction = 4
  case scrubBegin = 5
  case scrubMove = 6
  case scrubEnd = 7
  case scrubCancel = 8
  case setVolume = 9
  case volumeSteps = 10
  case toggleMute = 11
  case toggleFullscreen = 12
  case showControls = 13
  case hideControls = 14
  case toggleControls = 15
  case pointerActivity = 16
  case pointerEntered = 17
  case pointerLeft = 18
  case navigate = 19
  case back = 20
  case activateFocused = 21
  case activate = 22
  case focusControl = 23
  case focusTraverse = 24
  case focusChrome = 25
  case moveFocus = 26
  case openMenu = 27
  case menuNavigate = 28
  case menuBack = 29
  case menuActivate = 30
  case menuPick = 31
  case skipAd = 32
  case activateCustom = 33
  case passBack = 34
  case enterPip = 35
  case exitPip = 36
  case togglePip = 37
  case cancelPip = 38
  case appBackgrounded = 39
  case appForegrounded = 40
  case toggleCaptions = 41
}

public enum LuxEvent {
  case loadStart(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case progress(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case suspend(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case abort(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case error(
    sequence: UInt64,
    currentTime: Double,
    duration: Double,
    errorCode: UInt32
  )
  case emptied(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case stalled(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case loadedMetadata(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case loadedData(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case canPlay(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case canPlayThrough(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case playing(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case waiting(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case seeking(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case seeked(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case ended(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case durationChange(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case timeUpdate(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case play(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case pause(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case rateChange(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case resize(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case volumeChange(
    sequence: UInt64,
    currentTime: Double,
    duration: Double
  )
  case warning(
    sequence: UInt64,
    currentTime: Double,
    duration: Double,
    errorCode: UInt32
  )
}
