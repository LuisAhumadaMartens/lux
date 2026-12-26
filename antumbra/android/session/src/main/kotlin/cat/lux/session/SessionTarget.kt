package cat.lux.session

import cat.lux.core.LuxPlaybackState
import cat.lux.core.LuxPlayer
import cat.lux.core.LuxSettingKey
import cat.lux.core.LuxTimeline
import kotlinx.coroutines.flow.StateFlow

internal interface SessionTarget {
    val playbackState: StateFlow<LuxPlaybackState>
    val timeline: StateFlow<LuxTimeline>
    val isClosed: Boolean
    val loadGeneration: Long
    val pauseRequestCount: Long

    fun play()

    fun pause()

    fun load()

    fun seekTo(seconds: Double)

    fun seekToLive()

    fun setPlaybackRate(rate: Double)

    fun setVolume(volume: Double)

    fun setMuted(muted: Boolean)

    fun <T : Any> setting(key: LuxSettingKey<T>): T
}

internal class PlayerSessionTarget(private val player: LuxPlayer) : SessionTarget {
    override val playbackState: StateFlow<LuxPlaybackState>
        get() = player.playbackState

    override val timeline: StateFlow<LuxTimeline>
        get() = player.timeline

    override val isClosed: Boolean
        get() = player.isClosed

    override val loadGeneration: Long
        get() = player.loadGeneration

    override val pauseRequestCount: Long
        get() = player.pauseRequestCount

    override fun play() = player.play()

    override fun pause() = player.pause()

    override fun load() = player.load()

    override fun seekTo(seconds: Double) {
        player.currentTime = seconds
    }

    override fun seekToLive() {
        player.seekToLive()
    }

    override fun setPlaybackRate(rate: Double) {
        player.playbackRate = rate
    }

    override fun setVolume(volume: Double) {
        player.volume = volume
    }

    override fun setMuted(muted: Boolean) {
        player.muted = muted
    }

    override fun <T : Any> setting(key: LuxSettingKey<T>): T = player.getSetting(key)
}
