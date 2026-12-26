package cat.lux.session

import cat.lux.core.LuxPlayerError
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PictureInPictureRulesTest {
    @Test
    fun theAspectRatioStaysWithinThePlatformLimits() {
        assertEquals(AspectRatio(16, 9), pictureInPictureAspect(16, 9))
        assertEquals(AspectRatio(239, 100), pictureInPictureAspect(239, 100))
        assertEquals(AspectRatio(239, 100), pictureInPictureAspect(32, 9))
        assertEquals(AspectRatio(100, 239), pictureInPictureAspect(9, 32))
        assertEquals(AspectRatio(16, 9), pictureInPictureAspect(0, 9))
        assertEquals(AspectRatio(239, 100), pictureInPictureAspect(Int.MAX_VALUE, 1))
    }

    @Test
    fun automaticEntryNeedsTheSettingAndPlayingMedia() {
        val playing = state(paused = false)

        assertTrue(entersAutomatically(playing, enabled = true, autoEnter = true, adBreakActive = false))
        assertFalse(entersAutomatically(playing, enabled = false, autoEnter = true, adBreakActive = false))
        assertFalse(entersAutomatically(playing, enabled = true, autoEnter = false, adBreakActive = false))
        assertFalse(entersAutomatically(playing, enabled = true, autoEnter = true, adBreakActive = true))
        assertFalse(entersAutomatically(state(), enabled = true, autoEnter = true, adBreakActive = false))
        assertFalse(
            entersAutomatically(state(source = "", paused = false), enabled = true, autoEnter = true, adBreakActive = false),
        )
    }

    private val target = FakeTarget()
    private val request = HeldRequest(target)

    @Test
    fun aHeldRequestIsReleasedOnce() {
        assertTrue(request.hold())
        target.play()
        request.onPlaybackState(target.playbackState.value)

        assertTrue(request.release())
        assertFalse(request.release())
    }

    @Test
    fun aHeldRequestCannotCrossALoadEvenWhenThePlaybackSnapshotIsIdentical() {
        assertTrue(request.hold())
        target.load()

        assertFalse(request.release())
        assertTrue(request.hold())
        assertTrue(request.release())
    }

    @Test
    fun unavailablePlaybackCannotHoldOrReviveARequest() {
        for (unavailable in listOf(state(source = ""), state().copy(error = LuxPlayerError(3, "decode")))) {
            assertTrue(request.hold())
            target.update(unavailable)
            request.onPlaybackState(unavailable)
            target.update(state())
            assertFalse(request.release())

            target.update(unavailable)
            assertFalse(request.hold())
            target.update(state())
            assertFalse(request.release())
        }
    }
}
