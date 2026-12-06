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
