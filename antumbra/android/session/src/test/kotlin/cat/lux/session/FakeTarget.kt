package cat.lux.session

import cat.lux.core.LuxPlaybackState
import cat.lux.core.LuxSettingKey
import cat.lux.core.LuxTimeRange
import cat.lux.core.LuxTimeline
import cat.lux.settings.LuxSettings
import kotlinx.coroutines.flow.MutableStateFlow

internal fun state(
    source: String = "https://example.test/video.mp4",
    paused: Boolean = true,
    ended: Boolean = false,
    seeking: Boolean = false,
    readyState: Int = 4,
    muted: Boolean = false,
    volume: Double = 1.0,
): LuxPlaybackState =
    LuxPlaybackState(
        source = source,
        paused = paused,
        ended = ended,
        seeking = seeking,
        readyState = readyState,
        networkState = 1,
        autoplay = false,
        loop = false,
        muted = muted,
        volume = volume,
        playbackRate = 1.0,
        error = null,
    )

internal fun timeline(
    currentTime: Double = 0.0,
    duration: Double = 120.0,
    buffered: List<LuxTimeRange> = emptyList(),
    seekable: List<LuxTimeRange> = listOf(LuxTimeRange(0.0, duration)),
): LuxTimeline = LuxTimeline(currentTime, duration, buffered, seekable)

internal class FakeTarget : SessionTarget {
    override val playbackState = MutableStateFlow(state())
    override val timeline = MutableStateFlow(timeline())
    override var isClosed = false
    override var loadGeneration = 0L
    override var pauseRequestCount = 0L
    val calls = mutableListOf<String>()
    var observer: ((LuxPlaybackState) -> Unit)? = null
    private val settings =
        mutableMapOf<String, Any>(
            LuxSettings.AUDIO_FOCUS_ENABLED.name to true,
            LuxSettings.AUDIO_RESUME_AFTER_INTERRUPTION.name to true,
            LuxSettings.AUDIO_PAUSE_ON_ROUTE_LOSS.name to true,
        )

    fun update(value: LuxPlaybackState) {
        playbackState.value = value
        observer?.invoke(value)
    }

    fun set(key: LuxSettingKey<Boolean>, value: Boolean) {
        settings[key.name] = value
    }

    override fun play() {
        calls.add("play")
        update(playbackState.value.copy(paused = false))
    }

    override fun pause() {
        calls.add("pause")
        pauseRequestCount++
        update(playbackState.value.copy(paused = true))
    }

    override fun load() {
        loadGeneration++
        calls.add("load")
    }

    override fun seekTo(seconds: Double) {
        calls.add("seek:$seconds")
    }

    override fun seekToLive() {
        calls.add("seekToLive")
    }

    override fun setPlaybackRate(rate: Double) {
        calls.add("rate:$rate")
    }

    override fun setVolume(volume: Double) {
        calls.add("volume:$volume")
    }

    override fun setMuted(muted: Boolean) {
        calls.add("muted:$muted")
        update(playbackState.value.copy(muted = muted))
    }

    @Suppress("UNCHECKED_CAST")
    override fun <T : Any> setting(key: LuxSettingKey<T>): T = checkNotNull(settings[key.name]) as T
}
