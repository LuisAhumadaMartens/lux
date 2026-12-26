package cat.lux.core

import cat.lux.LuxEventType
import kotlin.coroutines.CoroutineContext
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.test.TestScope
import kotlinx.coroutines.test.UnconfinedTestDispatcher

internal class FakeEntry(val longs: LongArray, val doubles: DoubleArray, val detail: String)

internal class FakeThemeBindings : LuxThemeBindings {
    val registrations = mutableListOf<Triple<ByteArray, String?, Int>>()
    var report: String? = ""
    var reportAfterRegistration: String? = ""

    override fun registerTheme(handle: Long, bundle: ByteArray, digest: ByteArray?, flags: Int) {
        registrations.add(Triple(bundle.copyOf(), digest?.text(), flags))
        report = reportAfterRegistration
    }

    override fun themeReport(handle: Long): ByteArray? = report?.utf8()
}

internal class FakeBindings(
    val media: FakeMediaBindings = FakeMediaBindings(),
    val themes: FakeThemeBindings = FakeThemeBindings(),
) : LuxBindings, LuxMediaBindings by media, LuxThemeBindings by themes {
    val calls = mutableListOf<String>()
    val queue = ArrayDeque<FakeEntry>()
    val settings =
        mutableMapOf("playback.lifecycle.pause_on_stop" to "true", "playback.background.enabled" to "false")
    var source = ""
    var autoplay = false
    var loop = false
    var muted = false
    var preservesPitch = true
    var volume = 1.0
    var playbackRate = 1.0
    var defaultPlaybackRate = 1.0
    var currentTime = 0.0
    var duration = Double.NaN
    var preload = 2
    var paused = true
    var ended = false
    var seeking = false
    var readyState = 0
    var networkState = 0
    var errorCode = 0
    var errorMessage = ""
    var buffered = listOf<LuxTimeRange>()
    var lastPlayRequest = 0L
    var destroyed = 0
    private var sequence = 0L

    fun emit(type: LuxEventType, detail: String = "", error: Int = 0) {
        sequence += 1
        queue.add(
            FakeEntry(
                longArrayOf(0, type.value.toLong(), sequence, error.toLong(), 0, 0),
                doubleArrayOf(currentTime, duration),
                detail,
            ),
        )
    }

    fun resolvePlay(requestId: Long, result: LuxPlayResult) {
        queue.add(
            FakeEntry(
                longArrayOf(1, 0, 0, 0, requestId, result.value.toLong()),
                doubleArrayOf(0.0, 0.0),
                "",
            ),
        )
    }

    private fun dropEvents() {
        queue.removeAll { it.longs[0] == 0L }
    }

    override fun create(listener: Runnable, headless: Boolean): Long = 1

    override fun destroy(handle: Long) {
        destroyed += 1
    }

    override fun getSource(handle: Long): ByteArray = source.utf8()

    override fun setSource(handle: Long, source: ByteArray) {
        calls.add("setSource")
        dropEvents()
        this.source = source.text()
    }

    override fun load(handle: Long) {
        calls.add("load")
        dropEvents()
        emit(LuxEventType.LoadStart)
    }

    override fun play(handle: Long) {
        calls.add("play")
        paused = false
    }

    override fun playWithId(handle: Long, requestId: Long) {
        calls.add("play")
        lastPlayRequest = requestId
        paused = false
    }

    override fun pause(handle: Long) {
        calls.add("pause")
        paused = true
    }

    override fun fastSeek(handle: Long, seconds: Double) {
        currentTime = seconds
    }

    override fun canPlayType(handle: Long, type: ByteArray): Int = 0

    override fun getPaused(handle: Long): Boolean = paused

    override fun getEnded(handle: Long): Boolean = ended

    override fun getSeeking(handle: Long): Boolean = seeking

    override fun getAutoplay(handle: Long): Boolean = autoplay

    override fun setAutoplay(handle: Long, value: Boolean) {
        autoplay = value
    }

    override fun getLoop(handle: Long): Boolean = loop

    override fun setLoop(handle: Long, value: Boolean) {
        loop = value
    }

    override fun getMuted(handle: Long): Boolean = muted

    override fun setMuted(handle: Long, value: Boolean) {
        muted = value
    }

    override fun getPreservesPitch(handle: Long): Boolean = preservesPitch

    override fun setPreservesPitch(handle: Long, value: Boolean) {
        preservesPitch = value
    }

    override fun getDuration(handle: Long): Double = duration

    override fun getCurrentTime(handle: Long): Double = currentTime

    override fun setCurrentTime(handle: Long, seconds: Double) {
        currentTime = seconds
    }

    override fun getVolume(handle: Long): Double = volume

    override fun setVolume(handle: Long, volume: Double) {
        this.volume = volume
    }

    override fun getPlaybackRate(handle: Long): Double = playbackRate

    override fun setPlaybackRate(handle: Long, rate: Double) {
        playbackRate = rate
    }

    override fun getDefaultPlaybackRate(handle: Long): Double = defaultPlaybackRate

    override fun setDefaultPlaybackRate(handle: Long, rate: Double) {
        defaultPlaybackRate = rate
    }

    override fun getContentTime(handle: Long): Double = currentTime

    override fun getPreload(handle: Long): Int = preload

    override fun setPreload(handle: Long, preload: Int) {
        this.preload = preload
    }

    override fun getReadyState(handle: Long): Int = readyState

    override fun getNetworkState(handle: Long): Int = networkState

    override fun timeRangeCount(handle: Long, kind: Int): Int = if (kind == 0) buffered.size else 0

    override fun timeRange(handle: Long, kind: Int, index: Int): DoubleArray =
        doubleArrayOf(buffered[index].start, buffered[index].end)

    override fun getStartDate(handle: Long): LongArray = longArrayOf(0, 0)

    override fun dateAt(handle: Long, seconds: Double): LongArray = longArrayOf(0, 0)

    override fun seekToLive(handle: Long): Boolean = false

    override fun isAtLiveEdge(handle: Long): Boolean = false

    override fun getLiveLatency(handle: Long): Double = Double.NaN

    override fun getTargetLatency(handle: Long): Double = Double.NaN

    override fun seekToContentTime(handle: Long, seconds: Double): Boolean = false

    override fun getStatistics(handle: Long, longs: LongArray, doubles: DoubleArray) = Unit

    override fun getError(handle: Long, code: IntArray): ByteArray {
        code[0] = errorCode
        return errorMessage.utf8()
    }

    override fun pollEntry(handle: Long, longs: LongArray, doubles: DoubleArray): ByteArray? {
        val entry = queue.removeFirstOrNull() ?: return null
        entry.longs.copyInto(longs)
        entry.doubles.copyInto(doubles)
        return entry.detail.utf8()
    }

    override fun settingsGet(handle: Long, key: ByteArray): ByteArray =
        (settings[key.text()] ?: throw LuxException(LUX_STATUS_INVALID_ARGUMENT)).utf8()

    override fun settingsSet(handle: Long, key: ByteArray, value: ByteArray) {
        settings[key.text()] = value.text()
    }

    override fun settingsSetApp(handle: Long, key: ByteArray, value: ByteArray) {
        calls.add("setApp ${key.text()}=${value.text()}")
    }

    override fun settingsResetUser(handle: Long, key: ByteArray) {
        calls.add("reset ${key.text()}")
    }
}

internal class FakeScheduler : LuxScheduler {
    var current = true
    val posted = mutableListOf<Runnable>()
    val delayed = mutableListOf<Runnable>()

    override val dispatcher: CoroutineDispatcher =
        object : CoroutineDispatcher() {
            override fun isDispatchNeeded(context: CoroutineContext): Boolean = false

            override fun dispatch(context: CoroutineContext, block: Runnable) = block.run()
        }

    override fun isCurrent(): Boolean = current

    override fun post(task: Runnable) {
        posted.add(task)
    }

    override fun postDelayed(task: Runnable, delayMillis: Long) {
        delayed.add(task)
    }

    override fun remove(task: Runnable) {
        posted.remove(task)
        delayed.remove(task)
    }

    fun runPosted() {
        current = true
        while (posted.isNotEmpty()) {
            posted.removeAt(0).run()
        }
    }
}

internal class Fixture {
    val bindings = FakeBindings()
    val scheduler = FakeScheduler()
    val player = LuxPlayer(bindings, scheduler, false, 16)
}

@OptIn(ExperimentalCoroutinesApi::class)
internal fun TestScope.eager(): CoroutineDispatcher = UnconfinedTestDispatcher(testScheduler)
