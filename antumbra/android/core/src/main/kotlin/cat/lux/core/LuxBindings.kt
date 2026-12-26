package cat.lux.core

internal interface LuxBindings : LuxMediaBindings, LuxThemeBindings {
    fun create(listener: Runnable, headless: Boolean): Long
    fun destroy(handle: Long)
    fun getSource(handle: Long): ByteArray
    fun setSource(handle: Long, source: ByteArray)
    fun load(handle: Long)
    fun play(handle: Long)
    fun playWithId(handle: Long, requestId: Long)
    fun pause(handle: Long)
    fun fastSeek(handle: Long, seconds: Double)
    fun canPlayType(handle: Long, type: ByteArray): Int
    fun getPaused(handle: Long): Boolean
    fun getEnded(handle: Long): Boolean
    fun getSeeking(handle: Long): Boolean
    fun getAutoplay(handle: Long): Boolean
    fun setAutoplay(handle: Long, value: Boolean)
    fun getLoop(handle: Long): Boolean
    fun setLoop(handle: Long, value: Boolean)
    fun getMuted(handle: Long): Boolean
    fun setMuted(handle: Long, value: Boolean)
    fun getPreservesPitch(handle: Long): Boolean
    fun setPreservesPitch(handle: Long, value: Boolean)
    fun getDuration(handle: Long): Double
    fun getCurrentTime(handle: Long): Double
    fun setCurrentTime(handle: Long, seconds: Double)
    fun getVolume(handle: Long): Double
    fun setVolume(handle: Long, volume: Double)
    fun getPlaybackRate(handle: Long): Double
    fun setPlaybackRate(handle: Long, rate: Double)
    fun getDefaultPlaybackRate(handle: Long): Double
    fun setDefaultPlaybackRate(handle: Long, rate: Double)
    fun getContentTime(handle: Long): Double
    fun getPreload(handle: Long): Int
    fun setPreload(handle: Long, preload: Int)
    fun getReadyState(handle: Long): Int
    fun getNetworkState(handle: Long): Int
    fun timeRangeCount(handle: Long, kind: Int): Int
    fun timeRange(handle: Long, kind: Int, index: Int): DoubleArray
    fun getStartDate(handle: Long): LongArray
    fun dateAt(handle: Long, seconds: Double): LongArray
    fun seekToLive(handle: Long): Boolean
    fun isAtLiveEdge(handle: Long): Boolean
    fun getLiveLatency(handle: Long): Double
    fun getTargetLatency(handle: Long): Double
    fun seekToContentTime(handle: Long, seconds: Double): Boolean
    fun getStatistics(handle: Long, longs: LongArray, doubles: DoubleArray)
    fun getError(handle: Long, code: IntArray): ByteArray
    fun pollEntry(handle: Long, longs: LongArray, doubles: DoubleArray): ByteArray?
    fun settingsGet(handle: Long, key: ByteArray): ByteArray
    fun settingsSet(handle: Long, key: ByteArray, value: ByteArray)
    fun settingsSetApp(handle: Long, key: ByteArray, value: ByteArray)
    fun settingsResetUser(handle: Long, key: ByteArray)
}

internal object NativeBindings :
    LuxBindings,
    LuxMediaBindings by NativeMediaBindings,
    LuxThemeBindings by NativeThemeBindings {
    override fun create(listener: Runnable, headless: Boolean): Long = LuxNative.create(listener, headless)

    override fun destroy(handle: Long) = LuxNative.destroy(handle)

    override fun getSource(handle: Long): ByteArray = LuxNative.getSource(handle)

    override fun setSource(handle: Long, source: ByteArray) = LuxNative.setSource(handle, source)

    override fun load(handle: Long) = LuxNative.load(handle)

    override fun play(handle: Long) = LuxNative.play(handle)

    override fun playWithId(handle: Long, requestId: Long) = LuxNative.playWithId(handle, requestId)

    override fun pause(handle: Long) = LuxNative.pause(handle)

    override fun fastSeek(handle: Long, seconds: Double) = LuxNative.fastSeek(handle, seconds)

    override fun canPlayType(handle: Long, type: ByteArray): Int = LuxNative.canPlayType(handle, type)

    override fun getPaused(handle: Long): Boolean = LuxNative.getPaused(handle)

    override fun getEnded(handle: Long): Boolean = LuxNative.getEnded(handle)

    override fun getSeeking(handle: Long): Boolean = LuxNative.getSeeking(handle)

    override fun getAutoplay(handle: Long): Boolean = LuxNative.getAutoplay(handle)

    override fun setAutoplay(handle: Long, value: Boolean) = LuxNative.setAutoplay(handle, value)

    override fun getLoop(handle: Long): Boolean = LuxNative.getLoop(handle)

    override fun setLoop(handle: Long, value: Boolean) = LuxNative.setLoop(handle, value)

    override fun getMuted(handle: Long): Boolean = LuxNative.getMuted(handle)

    override fun setMuted(handle: Long, value: Boolean) = LuxNative.setMuted(handle, value)

    override fun getPreservesPitch(handle: Long): Boolean = LuxNative.getPreservesPitch(handle)

    override fun setPreservesPitch(handle: Long, value: Boolean) = LuxNative.setPreservesPitch(handle, value)

    override fun getDuration(handle: Long): Double = LuxNative.getDuration(handle)

    override fun getCurrentTime(handle: Long): Double = LuxNative.getCurrentTime(handle)

    override fun setCurrentTime(handle: Long, seconds: Double) = LuxNative.setCurrentTime(handle, seconds)

    override fun getVolume(handle: Long): Double = LuxNative.getVolume(handle)

    override fun setVolume(handle: Long, volume: Double) = LuxNative.setVolume(handle, volume)

    override fun getPlaybackRate(handle: Long): Double = LuxNative.getPlaybackRate(handle)

    override fun setPlaybackRate(handle: Long, rate: Double) = LuxNative.setPlaybackRate(handle, rate)

    override fun getDefaultPlaybackRate(handle: Long): Double = LuxNative.getDefaultPlaybackRate(handle)

    override fun setDefaultPlaybackRate(handle: Long, rate: Double) =
        LuxNative.setDefaultPlaybackRate(handle, rate)

    override fun getContentTime(handle: Long): Double = LuxNative.getContentTime(handle)

    override fun getPreload(handle: Long): Int = LuxNative.getPreload(handle)

    override fun setPreload(handle: Long, preload: Int) = LuxNative.setPreload(handle, preload)

    override fun getReadyState(handle: Long): Int = LuxNative.getReadyState(handle)

    override fun getNetworkState(handle: Long): Int = LuxNative.getNetworkState(handle)

    override fun timeRangeCount(handle: Long, kind: Int): Int = LuxNative.timeRangeCount(handle, kind)

    override fun timeRange(handle: Long, kind: Int, index: Int): DoubleArray =
        LuxNative.timeRange(handle, kind, index)

    override fun getStartDate(handle: Long): LongArray = LuxNative.getStartDate(handle)

    override fun dateAt(handle: Long, seconds: Double): LongArray = LuxNative.dateAt(handle, seconds)

    override fun seekToLive(handle: Long): Boolean = LuxNative.seekToLive(handle)

    override fun isAtLiveEdge(handle: Long): Boolean = LuxNative.isAtLiveEdge(handle)

    override fun getLiveLatency(handle: Long): Double = LuxNative.getLiveLatency(handle)

    override fun getTargetLatency(handle: Long): Double = LuxNative.getTargetLatency(handle)

    override fun seekToContentTime(handle: Long, seconds: Double): Boolean =
        LuxNative.seekToContentTime(handle, seconds)

    override fun getStatistics(handle: Long, longs: LongArray, doubles: DoubleArray) =
        LuxNative.getStatistics(handle, longs, doubles)

    override fun getError(handle: Long, code: IntArray): ByteArray = LuxNative.getError(handle, code)

    override fun pollEntry(handle: Long, longs: LongArray, doubles: DoubleArray): ByteArray? =
        LuxNative.pollEntry(handle, longs, doubles)

    override fun settingsGet(handle: Long, key: ByteArray): ByteArray = LuxNative.settingsGet(handle, key)

    override fun settingsSet(handle: Long, key: ByteArray, value: ByteArray) =
        LuxNative.settingsSet(handle, key, value)

    override fun settingsSetApp(handle: Long, key: ByteArray, value: ByteArray) =
        LuxNative.settingsSetApp(handle, key, value)

    override fun settingsResetUser(handle: Long, key: ByteArray) = LuxNative.settingsResetUser(handle, key)
}
