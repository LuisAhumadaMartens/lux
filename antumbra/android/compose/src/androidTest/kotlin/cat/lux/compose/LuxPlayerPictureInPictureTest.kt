package cat.lux.compose

import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import cat.lux.LuxUiEffect
import cat.lux.LuxUiIntent
import cat.lux.LuxUiPresentation
import cat.lux.core.LuxPlayer
import cat.lux.core.LuxUi
import cat.lux.core.LuxUiEffectListener
import cat.lux.core.LuxUiHostEffect
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class LuxPlayerPictureInPictureTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private val effects = mutableListOf<LuxUiHostEffect>()
    private var shown by mutableStateOf(true)
    private lateinit var player: LuxPlayer
    private lateinit var ui: LuxUi

    @Before
    fun createThePlayer() {
        compose.runOnUiThread {
            player = LuxPlayer(headless = true)
            ui = LuxUi(player)
            ui.listener = LuxUiEffectListener { effects.add(it) }
            ui.send(LuxUiIntent.ShowControls)
        }
    }

    @After
    fun closeThePlayer() {
        compose.runOnUiThread {
            ui.close()
            player.close()
        }
    }

    @Test
    fun theControlsLeaveForPictureInPictureAndReturnAfterIt() {
        show()
        compose.onNodeWithTag("mute").assertExists()

        pictureInPicture(true)

        assertEquals(LuxUiPresentation.PictureInPicture, presentation())
        compose.onNodeWithTag("mute").assertDoesNotExist()

        pictureInPicture(false)

        assertEquals(LuxUiPresentation.Inline, presentation())
        compose.onNodeWithTag("mute").assertExists()
        compose.runOnIdle {
            assertEquals(
                listOf(LuxUiEffect.SetCaptionMirroring to true, LuxUiEffect.SetCaptionMirroring to false),
                effects.map { it.kind to it.enabled },
            )
        }
    }

    @Test
    fun leavingPictureInPictureAsksForFullScreenAgain() {
        assertFullscreenReturns()
    }

    @Test
    fun leavingPictureInPictureRestoresFullscreenWhenTheHostForwardsBeforeSuper() {
        assertFullscreenReturns(forwardBeforeSuper = true)
    }

    @Test
    fun leavingPictureInPictureRestoresFullscreenWhenTheHostForwardsAfterSuper() {
        assertFullscreenReturns(forwardBeforeSuper = false)
    }

    @Test
    fun consecutiveCallbacksDoNotRepeatTheHostsFullscreenRestoration() {
        show()
        compose.runOnUiThread {
            ui.notifyPresentation(LuxUiPresentation.Fullscreen)
            dispatchPictureInPicture(true, forwardBeforeSuper = false)
            dispatchPictureInPicture(false, forwardBeforeSuper = false)
        }
        compose.waitForIdle()

        assertEquals(LuxUiPresentation.Fullscreen, presentation())
        compose.runOnIdle {
            assertEquals(
                listOf(LuxUiEffect.SetCaptionMirroring, LuxUiEffect.SetCaptionMirroring, LuxUiEffect.RequestPresentation),
                effects.map { it.kind },
            )
        }
    }

    private fun assertFullscreenReturns(forwardBeforeSuper: Boolean? = null) {
        show()
        compose.runOnUiThread { ui.notifyPresentation(LuxUiPresentation.Fullscreen) }

        pictureInPicture(true, forwardBeforeSuper)
        assertEquals(LuxUiPresentation.PictureInPicture, presentation())
        pictureInPicture(false, forwardBeforeSuper)

        assertEquals(LuxUiPresentation.Fullscreen, presentation())
        compose.runOnIdle {
            assertEquals(
                listOf(LuxUiPresentation.Fullscreen),
                effects.filter { it.kind == LuxUiEffect.RequestPresentation }.map { it.presentation },
            )
        }
    }

    @Test
    fun aViewShownAfterPictureInPictureEndedBringsTheControlsBack() {
        compose.runOnUiThread { ui.notifyPresentation(LuxUiPresentation.PictureInPicture) }

        show()

        assertEquals(LuxUiPresentation.Inline, presentation())
        compose.onNodeWithTag("mute").assertExists()
    }

    @Test
    fun aViewThatLeftTheCompositionStopsReporting() {
        show()
        compose.runOnUiThread { shown = false }
        compose.waitForIdle()

        pictureInPicture(true)

        assertEquals(LuxUiPresentation.Inline, presentation())
    }

    private fun show() {
        compose.setContent {
            if (shown) {
                Box(modifier = Modifier.size(360.dp, 400.dp)) { LuxPlayerView(ui) }
            }
        }
        compose.waitForIdle()
    }

    private fun pictureInPicture(active: Boolean, forwardBeforeSuper: Boolean? = null) {
        compose.runOnUiThread { dispatchPictureInPicture(active, forwardBeforeSuper) }
        compose.waitForIdle()
    }

    private fun dispatchPictureInPicture(active: Boolean, forwardBeforeSuper: Boolean?) {
        val mode = if (active) LuxUiPresentation.PictureInPicture else LuxUiPresentation.Inline
        if (forwardBeforeSuper == true) {
            ui.notifyPresentation(mode)
        }
        compose.activity.onPictureInPictureModeChanged(active, compose.activity.resources.configuration)
        if (forwardBeforeSuper == false) {
            ui.notifyPresentation(mode)
        }
    }

    private fun presentation(): LuxUiPresentation = compose.runOnIdle { ui.modes.value.presentation }
}
