package cat.lux.core

import android.os.Looper
import cat.lux.ErrorCode
import cat.lux.LuxAudioTrackKind
import cat.lux.LuxBitmapCueFlag
import cat.lux.LuxEvent
import cat.lux.LuxEventType
import cat.lux.LuxStatus
import cat.lux.LuxTextTrackKind
import cat.lux.LuxTextTrackMode
import cat.lux.LuxThemeRegistrationFlag
import cat.lux.LuxVideoTrackKind
import java.util.concurrent.atomic.AtomicBoolean
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.buffer
import kotlinx.coroutines.flow.callbackFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.withContext

public class LuxPlayer internal constructor(
    private val bindings: LuxBindings,
    private val scheduler: LuxScheduler,
    headless: Boolean,
    private val pumpIntervalMillis: Long,
) : AutoCloseable {
    @JvmOverloads
    public constructor(
        looper: Looper = Looper.getMainLooper(),
        headless: Boolean = false,
        pumpIntervalMillis: Long = DEFAULT_PUMP_INTERVAL_MILLIS,
    ) : this(NativeBindings, LooperScheduler(looper), headless, pumpIntervalMillis)

    private val wakeScheduled = AtomicBoolean(false)
    private val entryLongs = LongArray(ENTRY_LONG_COUNT)
    private val entryDoubles = DoubleArray(ENTRY_DOUBLE_COUNT)
    private var handle: Long = 0
    private var draining = false
    private var preparation: CompletableDeferred<Unit>? = null
    private val playRequests = mutableMapOf<Long, CompletableDeferred<LuxPlayResult>>()
    private var nextPlayRequest = FIRST_INTERNAL_PLAY_REQUEST
    private val restrictionSignal =
        LuxSignal<LuxAdRestriction> { enabled ->
            if (handle != 0L) {
                bindings.setAdRestrictionsEnabled(handle, enabled)
            }
        }
    private val metadataSignal =
        LuxSignal<LuxTimedMetadata> { enabled ->
            if (handle != 0L) {
                bindings.setTimedMetadataEnabled(handle, enabled)
            }
        }

    public var listener: LuxPlayerListener? = null

    public var pauseRequestCount: Long = 0
        private set

    public var loadGeneration: Long = 0
        private set

    internal var ui: LuxUi? = null

    internal val nativeHandle: Long
        get() = live()

    private val drainRunnable = Runnable {
        wakeScheduled.set(false)
        drain()
    }

    private val pumpRunnable = object : Runnable {
        override fun run() {
            if (handle == 0L) {
                return
            }
            drain()
            if (handle != 0L) {
                scheduler.postDelayed(this, pumpIntervalMillis)
            }
        }
    }

    init {
        require(pumpIntervalMillis > 0) { "pumpIntervalMillis must be positive" }
        check(scheduler.isCurrent()) { "A LuxPlayer must be created on its looper thread" }
        handle = bindings.create({ wake() }, headless)
        scheduler.postDelayed(pumpRunnable, pumpIntervalMillis)
    }

    private val mutablePlaybackState = MutableStateFlow(readPlaybackState())
    private val mutableTimeline = MutableStateFlow(readTimeline())
    private val mutableTracks = MutableStateFlow(readTracks())
    private val mutableEvents = MutableSharedFlow<LuxQueueEntry.Event>(extraBufferCapacity = Int.MAX_VALUE)

    public val playbackState: StateFlow<LuxPlaybackState> = mutablePlaybackState.asStateFlow()

    public val timeline: StateFlow<LuxTimeline> = mutableTimeline.asStateFlow()

    public val tracks: StateFlow<LuxTrackList> = mutableTracks.asStateFlow()

    public val events: SharedFlow<LuxQueueEntry.Event> = mutableEvents.asSharedFlow()

    public val isClosed: Boolean
        get() = handle == 0L

    public var source: String
        get() = bindings.getSource(live()).text()
        set(value) {
            bindings.setSource(live(), value.utf8())
            onNewLoad()
            refreshWithTracks()
        }

    public var autoplay: Boolean
        get() = bindings.getAutoplay(live())
        set(value) = update { bindings.setAutoplay(live(), value) }

    public var loop: Boolean
        get() = bindings.getLoop(live())
        set(value) = update { bindings.setLoop(live(), value) }

    public var muted: Boolean
        get() = bindings.getMuted(live())
        set(value) = update { bindings.setMuted(live(), value) }

    public var preservesPitch: Boolean
        get() = bindings.getPreservesPitch(live())
        set(value) = bindings.setPreservesPitch(live(), value)

    public var volume: Double
        get() = bindings.getVolume(live())
        set(value) = update { bindings.setVolume(live(), value) }

    public var playbackRate: Double
        get() = bindings.getPlaybackRate(live())
        set(value) = update { bindings.setPlaybackRate(live(), value) }

    public var defaultPlaybackRate: Double
        get() = bindings.getDefaultPlaybackRate(live())
        set(value) = bindings.setDefaultPlaybackRate(live(), value)

    public var currentTime: Double
        get() = bindings.getCurrentTime(live())
        set(value) = update { bindings.setCurrentTime(live(), value) }

    public var preload: LuxPreload
        get() = LuxPreload.fromValue(bindings.getPreload(live()))
        set(value) = bindings.setPreload(live(), value.value)

    public val paused: Boolean
        get() = bindings.getPaused(live())

    public val ended: Boolean
        get() = bindings.getEnded(live())

    public val seeking: Boolean
        get() = bindings.getSeeking(live())

    public val duration: Double
        get() = bindings.getDuration(live())

    public val contentTime: Double
        get() = bindings.getContentTime(live())

    public val readyState: Int
        get() = bindings.getReadyState(live())

    public val networkState: Int
        get() = bindings.getNetworkState(live())

    public val buffered: List<LuxTimeRange>
        get() = timeRanges(TIME_RANGES_BUFFERED)

    public val seekable: List<LuxTimeRange>
        get() = timeRanges(TIME_RANGES_SEEKABLE)

    public val startDateMillis: Long?
        get() = bindings.getStartDate(live()).optionalLong()

    public val isAtLiveEdge: Boolean
        get() = bindings.isAtLiveEdge(live())

    public val liveLatency: Double?
        get() = bindings.getLiveLatency(live()).takeUnless { it.isNaN() }

    public val targetLatency: Double?
        get() = bindings.getTargetLatency(live()).takeUnless { it.isNaN() }

    public val error: LuxPlayerError?
        get() {
            val code = IntArray(1)
            val message = bindings.getError(live(), code).text()
            return if (code[0] == 0) null else LuxPlayerError(code[0], message)
        }

    public val statistics: LuxStatistics
        get() {
            val longs = LongArray(STATISTICS_LONG_COUNT)
            val doubles = DoubleArray(STATISTICS_DOUBLE_COUNT)
            bindings.getStatistics(live(), longs, doubles)
            return LuxStatistics(longs, doubles)
        }

    public fun load() {
        bindings.load(live())
        onNewLoad()
        refreshWithTracks()
    }

    public fun play(): Unit = update { bindings.play(live()) }

    public fun play(requestId: Long) {
        require(requestId < FIRST_INTERNAL_PLAY_REQUEST) { "requestId must be below 2^62" }
        submitPlay(requestId)
    }

    public fun pause(): Unit = update {
        bindings.pause(live())
        countPauseRequest()
    }

    internal fun countPauseRequest() {
        pauseRequestCount++
    }

    public fun fastSeek(seconds: Double): Unit = update { bindings.fastSeek(live(), seconds) }

    public suspend fun prepare(source: String) {
        require(source.isNotEmpty()) { "source must not be empty" }
        withContext(scheduler.dispatcher) {
            this@LuxPlayer.source = source
            load()
            val outcome = CompletableDeferred<Unit>()
            preparation = outcome
            try {
                outcome.await()
            } finally {
                if (preparation === outcome) {
                    preparation = null
                }
            }
        }
    }

    public suspend fun awaitPlay() {
        withContext(scheduler.dispatcher) {
            val requestId = nextPlayRequest++
            val outcome = CompletableDeferred<LuxPlayResult>()
            playRequests[requestId] = outcome
            val result =
                try {
                    submitPlay(requestId)
                    outcome.await()
                } finally {
                    playRequests.remove(requestId)
                }
            if (result != LuxPlayResult.Ok) {
                throw LuxPlayException(result)
            }
        }
    }

    public fun canPlayType(type: String): LuxCanPlayType =
        LuxCanPlayType.fromValue(bindings.canPlayType(live(), type.utf8()))

    public fun seekToLive(): Boolean = bindings.seekToLive(live()).also { refresh() }

    public fun seekToContentTime(seconds: Double): Boolean =
        bindings.seekToContentTime(live(), seconds).also { refresh() }

    public fun dateAtMillis(seconds: Double): Long? = bindings.dateAt(live(), seconds).optionalLong()

    public fun getSetting(key: String): String = bindings.settingsGet(live(), key.utf8()).text()

    public fun setSetting(key: String, value: String): Unit =
        bindings.settingsSet(live(), key.utf8(), value.utf8())

    public fun setAppSetting(key: String, value: String): Unit =
        bindings.settingsSetApp(live(), key.utf8(), value.utf8())

    public fun resetUserSetting(key: String): Unit = bindings.settingsResetUser(live(), key.utf8())

    public fun <T : Any> getSetting(key: LuxSettingKey<T>): T = key.decode(getSetting(key.name))

    public fun <T : Any> setSetting(key: LuxSettingKey<T>, value: T): Unit =
        setSetting(key.name, key.encode(value))

    public fun <T : Any> setAppSetting(key: LuxSettingKey<T>, value: T): Unit =
        setAppSetting(key.name, key.encode(value))

    public fun resetUserSetting(key: LuxSettingKey<*>): Unit = resetUserSetting(key.name)

    @JvmOverloads
    public fun registerTheme(
        bundle: ByteArray,
        digest: String? = null,
        allowDowngrade: Boolean = false,
        allowPublisherChange: Boolean = false,
    ): LuxThemeReport {
        var flags = 0U
        if (allowDowngrade) {
            flags = flags or LuxThemeRegistrationFlag.AllowDowngrade.value
        }
        if (allowPublisherChange) {
            flags = flags or LuxThemeRegistrationFlag.AllowPublisherChange.value
        }
        bindings.registerTheme(live(), bundle, digest?.utf8(), flags.toInt())
        val report = themeReport
        ui?.update()
        return report ?: throw LuxException(LuxStatus.Unsupported.value)
    }

    public val themeReport: LuxThemeReport?
        get() =
            bindings.themeReport(live())
                ?.takeIf { it.isNotEmpty() }
                ?.let { LuxThemeDecoder.report(LuxUiJson.parse(it.text())) }

    public val audioTracks: List<LuxAudioTrack>
        get() {
            val player = live()
            return List(bindings.audioTrackCount(player)) { index -> audioTrack(player, index) }
        }

    public val videoTracks: List<LuxVideoTrack>
        get() {
            val player = live()
            return List(bindings.videoTrackCount(player)) { index -> videoTrack(player, index) }
        }

    public val textTracks: List<LuxTextTrack>
        get() {
            val player = live()
            return List(bindings.textTrackCount(player)) { index -> textTrack(player, index) }
        }

    public fun selectAudioTrack(id: String): Boolean =
        bindings.selectAudioTrack(live(), id.utf8()).also { refreshWithTracks() }

    public fun selectVideoTrack(id: String): Boolean =
        bindings.selectVideoTrack(live(), id.utf8()).also { refreshWithTracks() }

    public fun clearVideoTrackSelection(): Boolean =
        bindings.clearVideoTrackSelection(live()).also { refreshWithTracks() }

    public fun setTextTrackMode(index: Int, mode: LuxTextTrackMode) {
        bindings.setTextTrackMode(live(), index, mode.value.toInt())
        refreshWithTracks()
    }

    public fun addTextTrack(kind: LuxTextTrackKind, label: String = "", language: String = ""): Int =
        bindings.addTextTrack(live(), kind.value.toInt(), label.utf8(), language.utf8()).also { refreshWithTracks() }

    public fun addTextTrackFromUrl(
        kind: LuxTextTrackKind,
        url: String,
        label: String = "",
        language: String = "",
    ): Int =
        bindings
            .addTextTrackFromUrl(live(), kind.value.toInt(), url.utf8(), label.utf8(), language.utf8())
            .also { refreshWithTracks() }

    public fun activeCues(trackIndex: Int): List<LuxActiveCue> {
        val player = live()
        val longs = LongArray(1)
        val doubles = DoubleArray(2)
        return List(bindings.activeCueCount(player, trackIndex)) { cue ->
            val text = bindings.activeCue(player, trackIndex, cue, longs, doubles).text()
            LuxActiveCue(longs[0], doubles[0], doubles[1], text)
        }
    }

    public fun cues(trackIndex: Int): List<LuxTextCue> {
        val player = live()
        return List(bindings.cueCount(player, trackIndex)) { cue -> textCue(player, trackIndex, cue) }
    }

    public fun addCue(trackIndex: Int, cue: LuxTextCue): Long? {
        val encoded = LuxCueCodec.encode(cue)
        return bindings
            .addCue(
                live(),
                trackIndex,
                encoded.longs,
                encoded.doubles,
                encoded.runLongs,
                encoded.runDoubles,
                encoded.data,
            )
            .optionalLong()
    }

    public fun addBitmapCue(trackIndex: Int, cue: LuxBitmapCue): Long? {
        val region = cue.region
        var flags = 0u
        if (region != null) {
            flags = flags or LuxBitmapCueFlag.HasRegion.value
        }
        if (cue.id == null) {
            flags = flags or LuxBitmapCueFlag.AssignId.value
        }
        val longs = longArrayOf(flags.toLong(), cue.id ?: 0, cue.width.toLong(), cue.height.toLong())
        val doubles =
            doubleArrayOf(
                cue.startTime,
                cue.endTime,
                region?.xPercent ?: 0.0,
                region?.yPercent ?: 0.0,
                region?.widthPercent ?: FULL_PERCENT,
                region?.heightPercent ?: FULL_PERCENT,
            )
        return bindings.addBitmapCue(live(), trackIndex, longs, doubles, cue.rgba).optionalLong()
    }

    public fun removeCue(trackIndex: Int, id: Long): Unit = bindings.removeCue(live(), trackIndex, id)

    public fun setStitchedAdBreaks(breaks: List<LuxStitchedAdBreak>): Boolean {
        val ids = EncodedIds.of(breaks.map { it.id })
        val values =
            breaks
                .flatMap { listOf(it.start, it.duration, it.skipControlOffset ?: 0.0, it.skipControlDuration ?: 0.0) }
                .toDoubleArray()
        val flags =
            breaks
                .map { adBreakFlags(it.skipControlOffset, it.skipControlDuration, it.restrictSkip, it.restrictJump) }
                .toIntArray()
        return bindings.setStitchedAdBreaks(live(), ids.bytes, ids.sizes, values, flags).also { refresh() }
    }

    public fun setServerGuidedAdBreaks(breaks: List<LuxServerGuidedAdBreak>): Boolean {
        val ids = EncodedIds.of(breaks.map { it.id })
        val values =
            breaks
                .flatMap {
                    listOf(
                        it.contentStart,
                        it.duration,
                        it.resumeOffset ?: 0.0,
                        it.skipControlOffset ?: 0.0,
                        it.skipControlDuration ?: 0.0,
                    )
                }
                .toDoubleArray()
        val flags =
            breaks
                .map {
                    val common =
                        adBreakFlags(it.skipControlOffset, it.skipControlDuration, it.restrictSkip, it.restrictJump)
                    if (it.resumeOffset != null) common or AD_HAS_RESUME_OFFSET else common
                }
                .toIntArray()
        return bindings.setServerGuidedAdBreaks(live(), ids.bytes, ids.sizes, values, flags).also { refresh() }
    }

    public fun setClientSideAdBreaks(breaks: List<LuxClientSideAdBreak>): Boolean {
        val ids = EncodedIds.of(breaks.map { it.id })
        val values = breaks.map { it.contentStart }.toDoubleArray()
        return bindings.setClientSideAdBreaks(live(), ids.bytes, ids.sizes, values).also { refresh() }
    }

    public fun setAdTimeMapping(mapping: LuxAdTimeMapping?): Unit =
        update { bindings.setAdTimeMapping(live(), mapping?.let { LuxAdTimeMappingAdapter(it) }) }

    public fun reportClientSideAdBreak(id: String, time: Double): Boolean =
        bindings.reportClientSideAdBreak(live(), id.utf8(), time).also { refresh() }

    public fun endClientSideAdBreak(): Unit = update { bindings.endClientSideAdBreak(live()) }

    public val adBreaks: List<LuxAdBreak>
        get() {
            val player = live()
            val values = DoubleArray(AD_BREAK_DOUBLE_COUNT)
            val flags = IntArray(1)
            return List(bindings.adBreakCount(player)) { index ->
                val id = bindings.adBreak(player, index, values, flags).text()
                adBreakFrom(id, values, flags[0])
            }
        }

    public val currentAdBreak: LuxAdBreak?
        get() {
            val values = DoubleArray(AD_BREAK_DOUBLE_COUNT)
            val flags = IntArray(1)
            val id = bindings.currentAdBreak(live(), values, flags) ?: return null
            return adBreakFrom(id.text(), values, flags[0])
        }

    public val currentAdBreakTime: Double
        get() = bindings.getCurrentAdBreakTime(live())

    public val canSkipAdBreak: Boolean
        get() = bindings.canSkipAdBreak(live())

    public fun skipAdBreak(): Boolean = bindings.skipAdBreak(live()).also { refresh() }

    public val adRestrictions: Flow<LuxAdRestriction>
        get() = signalFlow(restrictionSignal)

    public val timedMetadata: Flow<LuxTimedMetadata>
        get() = signalFlow(metadataSignal)

    public fun takeCaptionFrame(): LuxCaptionFrame? {
        val longs = LongArray(CAPTION_LONG_COUNT)
        val json = bindings.takeCaptionFrame(live(), longs) ?: return null
        return LuxCaptionFrame(longs[0], longs[1].toInt(), longs[2].toInt(), json.text())
    }

    internal fun pollEntry(): LuxQueueEntry? {
        val detail = bindings.pollEntry(live(), entryLongs, entryDoubles) ?: return null
        return entryFrom(detail.text())
    }

    internal fun drain() {
        if (handle == 0L || draining) {
            return
        }
        draining = true
        try {
            while (handle != 0L) {
                val entry = pollEntry() ?: break
                deliver(entry)
            }
            deliverSignals()
        } finally {
            draining = false
        }
        ui?.update()
    }

    internal fun runOnLooper(task: () -> Unit) {
        if (scheduler.isCurrent()) {
            task()
        } else {
            scheduler.post { task() }
        }
    }

    override fun close() {
        if (handle == 0L) {
            return
        }
        check(scheduler.isCurrent()) { "A LuxPlayer must be closed on its looper thread" }
        scheduler.remove(pumpRunnable)
        scheduler.remove(drainRunnable)
        val closing = handle
        handle = 0
        listener = null
        ui?.release()
        bindings.destroy(closing)
        val reason = CancellationException("The LuxPlayer was closed")
        preparation?.cancel(reason)
        preparation = null
        val pending = playRequests.values.toList()
        playRequests.clear()
        pending.forEach { it.cancel(reason) }
        restrictionSignal.close()
        metadataSignal.close()
    }

    private fun <T> signalFlow(signal: LuxSignal<T>): Flow<T> =
        callbackFlow<T> {
            live()
            signal.add(channel)
            awaitClose { signal.remove(channel) }
        }
            .buffer(Channel.UNLIMITED)
            .flowOn(scheduler.dispatcher)

    private fun deliverSignals() {
        while (handle != 0L && restrictionSignal.active) {
            restrictionSignal.emit(pollAdRestriction() ?: break)
        }
        while (handle != 0L && metadataSignal.active) {
            metadataSignal.emit(pollTimedMetadata() ?: break)
        }
    }

    private fun pollAdRestriction(): LuxAdRestriction? {
        val ints = IntArray(1)
        val doubles = DoubleArray(1)
        val id = bindings.pollAdRestriction(live(), ints, doubles) ?: return null
        val kind = LuxAdRestrictionKind.entries.first { it.value == ints[0] }
        return LuxAdRestriction(kind, id.text(), doubles[0])
    }

    private fun pollTimedMetadata(): LuxTimedMetadata? {
        val longs = LongArray(METADATA_LONG_COUNT)
        val doubles = DoubleArray(2)
        val data = bindings.pollTimedMetadata(live(), longs, doubles) ?: return null
        val schemeEnd = longs[2].toInt()
        val valueEnd = schemeEnd + longs[3].toInt()
        val payloadEnd = valueEnd + longs[4].toInt()
        return LuxTimedMetadata(
            kind = LuxTimedMetadataKind.entries.first { it.value.toLong() == longs[0] },
            scheme = data.copyOfRange(0, schemeEnd).text(),
            value = data.copyOfRange(schemeEnd, valueEnd).text(),
            id = longs[1],
            startTime = doubles[0],
            duration = doubles[1],
            payload = data.copyOfRange(valueEnd, payloadEnd),
        )
    }

    private fun audioTrack(player: Long, index: Int): LuxAudioTrack {
        val ints = IntArray(AUDIO_TRACK_INT_COUNT)
        val strings = Strings(bindings.audioTrack(player, index, ints))
        val id = strings.take(ints[2])
        val label = strings.take(ints[3])
        val language = strings.take(ints[4])
        val kind = LuxAudioTrackKind.entries.first { it.value.toInt() == ints[0] }
        return LuxAudioTrack(id, kind, label, language, ints[1] != 0)
    }

    private fun videoTrack(player: Long, index: Int): LuxVideoTrack {
        val longs = LongArray(VIDEO_TRACK_LONG_COUNT)
        val strings = Strings(bindings.videoTrack(player, index, longs))
        val id = strings.take(longs[4].toInt())
        val label = strings.take(longs[5].toInt())
        val language = strings.take(longs[6].toInt())
        val codec = strings.take(longs[7].toInt())
        val kind = LuxVideoTrackKind.entries.first { it.value.toLong() == longs[0] }
        return LuxVideoTrack(id, kind, label, language, longs[1] != 0L, longs[2].toInt(), longs[3], codec)
    }

    private fun textTrack(player: Long, index: Int): LuxTextTrack {
        val ints = IntArray(2)
        bindings.textTrackInfo(player, index, ints)
        return LuxTextTrack(
            index = index,
            id = bindings.textTrackString(player, index, TEXT_TRACK_ID).text(),
            kind = LuxTextTrackKind.entries.first { it.value.toInt() == ints[0] },
            label = bindings.textTrackString(player, index, TEXT_TRACK_LABEL).text(),
            language = bindings.textTrackString(player, index, TEXT_TRACK_LANGUAGE).text(),
            mode = LuxTextTrackMode.entries.first { it.value.toInt() == ints[1] },
        )
    }

    private fun textCue(player: Long, trackIndex: Int, cue: Int): LuxTextCue {
        val sizes = IntArray(2)
        bindings.cueSizes(player, trackIndex, cue, sizes)
        val longs = LongArray(CUE_LONG_COUNT)
        val doubles = DoubleArray(CUE_DOUBLE_COUNT)
        val runLongs = LongArray(sizes[0] * RUN_LONG_COUNT)
        val runDoubles = DoubleArray(sizes[0] * RUN_DOUBLE_COUNT)
        val data = bindings.readCue(player, trackIndex, cue, longs, doubles, runLongs, runDoubles, sizes[1])
        return LuxCueCodec.decode(EncodedCue(longs, doubles, runLongs, runDoubles, data))
    }

    private class Strings(private val bytes: ByteArray) {
        private var offset = 0

        fun take(size: Int): String = bytes.copyOfRange(offset, offset + size).text().also { offset += size }
    }

    private fun submitPlay(requestId: Long): Unit = update { bindings.playWithId(live(), requestId) }

    private fun deliver(entry: LuxQueueEntry) {
        val awaited = preparation
        refresh()
        if (entry is LuxQueueEntry.Event && entry.event.type in TRACK_LIST_EVENTS) {
            refreshTracks()
        }
        when (entry) {
            is LuxQueueEntry.Event -> {
                settlePreparation(awaited, entry.event)
                mutableEvents.tryEmit(entry)
            }
            is LuxQueueEntry.PlayResult -> playRequests.remove(entry.requestId.toLong())?.complete(entry.result)
        }
        listener?.onEntry(entry)
    }

    private fun settlePreparation(awaited: CompletableDeferred<Unit>?, event: LuxEvent) {
        val pending = awaited?.takeIf { it === preparation } ?: return
        when (event.type) {
            LuxEventType.LoadedMetadata -> {
                preparation = null
                pending.complete(Unit)
            }
            LuxEventType.Error -> {
                preparation = null
                pending.completeExceptionally(LuxPlaybackException(error))
            }
            else -> Unit
        }
    }

    private fun onNewLoad() {
        loadGeneration++
        pauseRequestCount++
        val pending = preparation ?: return
        preparation = null
        pending.cancel(CancellationException("A new load replaced this one"))
    }

    private inline fun update(change: () -> Unit) {
        change()
        refresh()
    }

    private fun refresh() {
        if (handle == 0L) {
            return
        }
        mutablePlaybackState.value = readPlaybackState()
        if (handle != 0L) {
            mutableTimeline.value = readTimeline()
        }
    }

    private fun refreshWithTracks() {
        refresh()
        refreshTracks()
    }

    private fun refreshTracks() {
        if (handle != 0L) {
            mutableTracks.value = readTracks()
        }
    }

    private fun readTracks(): LuxTrackList = LuxTrackList(audioTracks, videoTracks, textTracks)

    private fun readPlaybackState(): LuxPlaybackState =
        LuxPlaybackState(
            source = source,
            paused = paused,
            ended = ended,
            seeking = seeking,
            readyState = readyState,
            networkState = networkState,
            autoplay = autoplay,
            loop = loop,
            muted = muted,
            volume = volume,
            playbackRate = playbackRate,
            error = error,
        )

    private fun readTimeline(): LuxTimeline =
        LuxTimeline(currentTime, duration, buffered, seekable)

    private fun wake() {
        if (wakeScheduled.compareAndSet(false, true)) {
            scheduler.post(drainRunnable)
        }
    }

    private fun live(): Long {
        check(handle != 0L) { "The LuxPlayer is closed" }
        return handle
    }

    private fun timeRanges(kind: Int): List<LuxTimeRange> {
        val player = live()
        return List(bindings.timeRangeCount(player, kind)) { index ->
            val range = bindings.timeRange(player, kind, index)
            LuxTimeRange(range[0], range[1])
        }
    }

    private fun entryFrom(detail: String): LuxQueueEntry? {
        if (entryLongs[0] == QUEUE_PLAY_RESULT) {
            val result = LuxPlayResult.fromValue(entryLongs[5].toInt()) ?: return null
            return LuxQueueEntry.PlayResult(entryLongs[4].toULong(), result)
        }
        val type: LuxEventType = LuxEvents.type(entryLongs[1].toInt()) ?: return null
        val event: LuxEvent =
            LuxEvents.create(
                type,
                entryLongs[2].toULong(),
                entryDoubles[0],
                entryDoubles[1],
                entryLongs[3].toUInt(),
            )
        return LuxQueueEntry.Event(event, detail)
    }

    private fun LongArray.optionalLong(): Long? = if (this[0] != 0L) this[1] else null

    private companion object {
        private const val DEFAULT_PUMP_INTERVAL_MILLIS = 16L
        private const val ENTRY_LONG_COUNT = 6
        private const val ENTRY_DOUBLE_COUNT = 2
        private const val STATISTICS_LONG_COUNT = 11
        private const val STATISTICS_DOUBLE_COUNT = 7
        private const val TIME_RANGES_BUFFERED = 0
        private const val TIME_RANGES_SEEKABLE = 1
        private const val QUEUE_PLAY_RESULT = 1L
        private const val FIRST_INTERNAL_PLAY_REQUEST = 1L shl 62
        private const val AUDIO_TRACK_INT_COUNT = 5
        private const val VIDEO_TRACK_LONG_COUNT = 8
        private const val METADATA_LONG_COUNT = 5
        private const val CAPTION_LONG_COUNT = 3
        private const val TEXT_TRACK_ID = 0
        private const val TEXT_TRACK_LABEL = 1
        private const val TEXT_TRACK_LANGUAGE = 2
        private const val FULL_PERCENT = 100.0
        private val TRACK_LIST_EVENTS =
            setOf(
                LuxEventType.Emptied,
                LuxEventType.LoadedMetadata,
                LuxEventType.AudioTrackAdd,
                LuxEventType.AudioTrackRemove,
                LuxEventType.AudioTracksChange,
                LuxEventType.VideoTrackAdd,
                LuxEventType.VideoTrackRemove,
                LuxEventType.VideoTracksChange,
                LuxEventType.TextTrackAdd,
                LuxEventType.TextTrackRemove,
                LuxEventType.TextTracksChange,
            )
    }
}

public fun interface LuxPlayerListener {
    public fun onEntry(entry: LuxQueueEntry)
}

public sealed interface LuxQueueEntry {
    public data class Event(val event: LuxEvent, val detail: String) : LuxQueueEntry

    public data class PlayResult(val requestId: ULong, val result: LuxPlayResult) : LuxQueueEntry
}

public enum class LuxPlayResult(public val value: Int) {
    Ok(0),
    NotAllowed(1),
    NotSupported(2),
    Abort(3);

    internal companion object {
        fun fromValue(value: Int): LuxPlayResult? = entries.firstOrNull { it.value == value }
    }
}

public enum class LuxPreload(public val value: Int) {
    None(0),
    Metadata(1),
    Auto(2);

    internal companion object {
        fun fromValue(value: Int): LuxPreload =
            entries.firstOrNull { it.value == value } ?: throw LuxException(LUX_STATUS_INVALID_ARGUMENT)
    }
}

public enum class LuxCanPlayType(public val value: Int) {
    None(0),
    Maybe(1),
    Probably(2);

    internal companion object {
        fun fromValue(value: Int): LuxCanPlayType =
            entries.firstOrNull { it.value == value } ?: throw LuxException(LUX_STATUS_INVALID_ARGUMENT)
    }
}

public data class LuxTimeRange(val start: Double, val end: Double)

public enum class LuxMediaErrorCode(public val value: Int) {
    Aborted(1),
    Network(2),
    Decode(3),
    SourceNotSupported(4),
}

public data class LuxPlayerError(val rawCode: Int, val message: String) {
    public val code: LuxMediaErrorCode?
        get() = LuxMediaErrorCode.entries.firstOrNull { it.value == rawCode }

    public val detail: ErrorCode?
        get() {
            val number = catalogueCode.find(message)?.groupValues?.get(1)?.toInt()
            return ErrorCode.entries.firstOrNull { it.code == number }
        }
}

private val catalogueCode = Regex("^LUX-([0-9]{4})")

internal const val LUX_STATUS_INVALID_ARGUMENT = 1

internal fun String.utf8(): ByteArray = toByteArray(Charsets.UTF_8)

internal fun ByteArray.text(): String = String(this, Charsets.UTF_8)
