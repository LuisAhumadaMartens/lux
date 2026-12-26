package cat.lux.compose

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class LuxCaptionAvoidanceTest {
    @get:Rule
    val compose = createComposeRule()

    @Test
    fun anAuthoredCueClearsBothSurfacesWithTheNearestTranslation() {
        val home = Rect(40f, 40f, 60f, 60f)
        val safe = Rect(0f, 0f, 100f, 100f)
        val corner = listOf(Rect(0f, 47f, 100f, 100f), Rect(48f, 0f, 100f, 47f))
        assertEquals(Offset(-12f, -13f), captionTarget(home, safe, corner))
        assertEquals(Offset.Zero, captionTarget(home, safe, listOf(Rect(0f, 0f, 100f, 40f))))
        assertEquals(Offset(0f, -15f), captionTarget(home, safe, listOf(Rect(45f, 45f, 55f, 55f))))
    }

    @Test
    fun aCloserClearPlaceWaitsForTheHold() {
        val home = Rect(40f, 40f, 60f, 60f)
        val safe = Rect(0f, 0f, 100f, 100f)
        val bar = Rect(0f, 55f, 100f, 100f)
        val menu = Rect(30f, 20f, 70f, 55f)
        var occupied by mutableStateOf(listOf(bar, menu))
        var target = Offset.Zero
        compose.mainClock.autoAdvance = false
        compose.setContent {
            val motion = captionMotion(home, safe, occupied, reducedMotion = true)
            SideEffect { target = motion.second }
        }
        compose.mainClock.advanceTimeByFrame()
        assertEquals(Offset(-30f, -5f), target)
        compose.runOnUiThread { occupied = listOf(bar) }
        compose.mainClock.advanceTimeBy(64)
        assertEquals(Offset(-30f, -5f), target)
        compose.mainClock.advanceTimeBy(400)
        assertEquals(Offset(0f, -5f), target)
    }

    @Test
    fun twoViewsOfTheSameUiKeepTheirOwnGeometryThroughDisposal() {
        val fixture = LuxChromeFixture()
        val first = LuxCaptionLayoutState()
        val second = LuxCaptionLayoutState()
        var showFirst by mutableStateOf(true)
        compose.setContent {
            Column {
                if (showFirst) LuxPlayerChrome(fixture.state, first, Modifier.size(150.dp))
                LuxPlayerChrome(fixture.state, second, Modifier.size(200.dp))
            }
        }
        compose.runOnIdle {
            assertTrue(first.occupied.isNotEmpty())
            assertTrue(second.occupied.first().width > first.occupied.first().width)
            showFirst = false
        }
        compose.runOnIdle {
            assertTrue(first.occupied.isEmpty())
            assertTrue(second.occupied.isNotEmpty())
        }
    }

    @Test
    fun aMeasuredControlBarMovesTheCueAndReleasesItWhenHidden() {
        val fixture = LuxChromeFixture()
        val layout = LuxCaptionLayoutState()
        var offset = Offset.Zero
        compose.setContent {
            Box(Modifier.size(200.dp)) {
                LuxPlayerChrome(fixture.state, layout)
                val side = with(LocalDensity.current) { 200.dp.toPx() }
                val home = Rect(side * 0.4f, side * 0.9f, side * 0.6f, side)
                val safe = Rect(0f, 0f, side, side)
                val translations = rememberLuxCaptionOffsets(layout, mapOf("cue" to home), safe, reducedMotion = true)
                SideEffect { offset = translations.getValue("cue") }
            }
        }
        compose.runOnIdle {
            assertTrue(offset.y < 0f)
            fixture.modes.value = modes(chromeVisible = false)
        }
        compose.waitUntil(5_000) { offset == Offset.Zero }
        compose.runOnIdle {
            assertEquals(Offset.Zero, offset)
            assertTrue(layout.occupied.isEmpty())
        }
    }
}
