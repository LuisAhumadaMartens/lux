package cat.lux.session

import cat.lux.core.LuxPlaybackState

internal data class AspectRatio(val width: Int, val height: Int)

internal fun pictureInPictureAspect(width: Int, height: Int): AspectRatio {
    if (width <= 0 || height <= 0) {
        return AspectRatio(16, 9)
    }
    val wide = width.toLong() * ASPECT_DENOMINATOR
    val tall = height.toLong() * ASPECT_DENOMINATOR
    return when {
        wide > height.toLong() * ASPECT_LIMIT -> AspectRatio(ASPECT_LIMIT, ASPECT_DENOMINATOR)
        tall > width.toLong() * ASPECT_LIMIT -> AspectRatio(ASPECT_DENOMINATOR, ASPECT_LIMIT)
        else -> AspectRatio(width, height)
    }
}

internal class HeldRequest(private val target: SessionTarget) {
    private var generation: Long? = null

    fun hold(): Boolean {
        val playback = target.playbackState.value
        if (playback.source.isEmpty() || playback.error != null) {
            drop()
            return false
        }
        generation = target.loadGeneration
        return true
    }

    fun drop() {
        generation = null
    }

    fun onPlaybackState(state: LuxPlaybackState) {
        if (state.source.isEmpty() || state.error != null) {
            drop()
        }
    }

    fun release(): Boolean {
        onPlaybackState(target.playbackState.value)
        val current = generation == target.loadGeneration
        drop()
        return current
    }
}

internal fun entersAutomatically(
    state: LuxPlaybackState,
    enabled: Boolean,
    autoEnter: Boolean,
    adBreakActive: Boolean,
): Boolean =
    enabled && autoEnter && !adBreakActive && state.source.isNotEmpty() && !state.paused && state.error == null

private const val ASPECT_LIMIT = 239
private const val ASPECT_DENOMINATOR = 100
