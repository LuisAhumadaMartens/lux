package cat.lux.session

import android.app.Activity
import android.app.PictureInPictureParams
import android.content.res.Configuration
import androidx.test.platform.app.InstrumentationRegistry
import cat.lux.core.LuxPlaybackState
import cat.lux.core.LuxSettingKey
import cat.lux.core.LuxTimeRange
import cat.lux.core.LuxTimeline
import cat.lux.settings.LuxSettings
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.flow.MutableStateFlow

internal const val TIMEOUT_SECONDS = 20L

internal fun <T> onMain(block: () -> T): T {
    var outcome: Result<T>? = null
    InstrumentationRegistry.getInstrumentation().runOnMainSync { outcome = runCatching(block) }
    return outcome!!.getOrThrow()
}

internal fun <T : Any> LinkedBlockingQueue<T>.next(): T =
    checkNotNull(poll(TIMEOUT_SECONDS, TimeUnit.SECONDS)) { "Nothing arrived in $TIMEOUT_SECONDS seconds" }

internal fun <T : Any> LinkedBlockingQueue<T>.awaitValue(expected: T) {
    while (next() != expected) {
        continue
    }
}

class TestActivity : Activity() {
    internal var entryRequests = 0
        private set

    internal var lastParameters: PictureInPictureParams? = null
        private set

    override fun setPictureInPictureParams(params: PictureInPictureParams) {
        super.setPictureInPictureParams(params)
        lastParameters = params
    }

    override fun enterPictureInPictureMode(params: PictureInPictureParams): Boolean {
        entryRequests++
        return super.enterPictureInPictureMode(params)
    }

    override fun onPictureInPictureModeChanged(isInPictureInPictureMode: Boolean, newConfig: Configuration) {
        super.onPictureInPictureModeChanged(isInPictureInPictureMode, newConfig)
        controller?.onPictureInPictureModeChanged(isInPictureInPictureMode)
        modes.add(isInPictureInPictureMode to newConfig.screenWidthDp.toDouble() / newConfig.screenHeightDp)
    }

    internal var controller: LuxPictureInPicture? = null

    internal companion object {
        val modes = LinkedBlockingQueue<Pair<Boolean, Double>>()
    }
}

internal class RecordingTarget : SessionTarget {
    override val playbackState =
        MutableStateFlow(
            LuxPlaybackState(
                source = "https://example.test/video.mp4",
                paused = true,
                ended = false,
                seeking = false,
                readyState = 4,
                networkState = 1,
                autoplay = false,
                loop = false,
                muted = true,
                volume = 1.0,
                playbackRate = 1.0,
                error = null,
            ),
        )
    override val timeline =
        MutableStateFlow(
            LuxTimeline(0.0, 120.0, listOf(LuxTimeRange(0.0, 10.0)), listOf(LuxTimeRange(0.0, 120.0))),
        )
    override val isClosed: Boolean = false
    override var loadGeneration = 0L
    override var pauseRequestCount = 0L
    val calls = LinkedBlockingQueue<String>()
    val settings =
        mutableMapOf<String, Any>(
            LuxSettings.UI_NOW_PLAYING_ENABLED.name to true,
            LuxSettings.UI_CONTROLS_SEEK_STEP_MS.name to 10_000L,
            LuxSettings.AUDIO_FOCUS_ENABLED.name to true,
            LuxSettings.AUDIO_RESUME_AFTER_INTERRUPTION.name to true,
            LuxSettings.AUDIO_PAUSE_ON_ROUTE_LOSS.name to true,
            LuxSettings.UI_PIP_ENABLED.name to true,
            LuxSettings.UI_PIP_AUTO_ENTER.name to true,
            LuxSettings.PLAYBACK_BACKGROUND_ENABLED.name to false,
        )

    override fun play() {
        playbackState.value = playbackState.value.copy(paused = false)
        calls.add("play")
    }

    override fun pause() {
        pauseRequestCount++
        playbackState.value = playbackState.value.copy(paused = true)
        calls.add("pause")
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
        playbackState.value = playbackState.value.copy(muted = muted)
        calls.add("muted:$muted")
    }

    @Suppress("UNCHECKED_CAST")
    override fun <T : Any> setting(key: LuxSettingKey<T>): T = checkNotNull(settings[key.name]) as T
}
