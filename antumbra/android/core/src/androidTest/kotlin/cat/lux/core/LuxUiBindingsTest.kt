package cat.lux.core

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import cat.lux.LuxUiAdEvent
import cat.lux.LuxUiAdFlag
import cat.lux.LuxUiContrast
import cat.lux.LuxUiDensity
import cat.lux.LuxUiDynamicRange
import cat.lux.LuxUiEffect
import cat.lux.LuxUiGamut
import cat.lux.LuxUiIntent
import cat.lux.LuxUiLayout
import cat.lux.LuxUiMotion
import cat.lux.LuxUiPresentation
import cat.lux.LuxUiScheme
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class LuxUiBindingsTest {
    private fun <T> onMain(block: () -> T): T {
        var outcome: Result<T>? = null
        InstrumentationRegistry.getInstrumentation().runOnMainSync { outcome = runCatching(block) }
        return outcome!!.getOrThrow()
    }

    @Test
    fun theNativeProjectionDecodesAndTakesIntents() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                LuxUi(player, LuxUiLayout.Tv, true).use { ui ->
                    assertEquals(LuxUiPhase.Idle, ui.modes.value.phase)
                    assertEquals(LuxUiLayout.Tv, ui.modes.value.layout)
                    assertTrue(ui.modes.value.rightToLeft)
                    assertNotNull(ui.controls.value["play_pause"])
                    assertNotNull(ui.controls.value["seek_bar"])
                    assertNull(ui.menu.value.root?.children?.firstOrNull { it.id == "audio" })
                    assertTrue(ui.dispatchKey("Space"))
                    assertTrue(ui.nowUs() >= ui.seekBar.value.playhead.anchorUs)
                }
            }
        }
    }

    @Test
    fun customControlsAndHostEffectsCrossTheBoundary() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                LuxUi(player).use { ui ->
                    val effects = mutableListOf<LuxUiHostEffect>()
                    ui.listener = LuxUiEffectListener { effects.add(it) }
                    val name = "cast \uD83D\uDCFA"
                    val controlId = ui.registerControl(name, "app.cast", "app.icon_cast")
                    ui.updateControl(name, pressed = true)

                    val control = requireNotNull(ui.controls.value[name])
                    assertEquals(controlId, control.controlId)
                    assertEquals(LuxUiControlKind.Custom, control.kind)
                    assertEquals(true, control.pressed)

                    ui.send(LuxUiIntent.ActivateCustom, controlId)
                    ui.send(LuxUiIntent.ToggleFullscreen)

                    assertEquals(
                        listOf(LuxUiEffect.CustomAction, LuxUiEffect.RequestPresentation),
                        effects.map { it.kind },
                    )
                    assertEquals(name, effects.first().text)
                    assertEquals(LuxUiPresentation.Fullscreen, effects.last().presentation)

                    ui.notifyPresentation(LuxUiPresentation.Fullscreen)
                    assertEquals(LuxUiPresentation.Fullscreen, ui.modes.value.presentation)
                }
            }
        }
    }

    @Test
    fun hostReportsReachTheNativeUi() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                LuxUi(player).use { ui ->
                    for (gamut in LuxUiGamut.entries) {
                        ui.reportGamut(gamut)
                    }
                    assertEquals(false, requireNotNull(ui.controls.value["pip"]).visible)
                    ui.reportPresentationAvailable(LuxUiPresentation.PictureInPicture, true)
                    assertEquals(true, requireNotNull(ui.controls.value["pip"]).visible)
                    assertEquals(true, requireNotNull(ui.controls.value["fullscreen"]).visible)
                    ui.reportPresentationAvailable(LuxUiPresentation.Fullscreen, false)
                    assertEquals(false, requireNotNull(ui.controls.value["fullscreen"]).visible)
                    ui.reportPresentationAvailable(LuxUiPresentation.Fullscreen, true)
                    ui.reportContexts(
                        LuxUiContexts(
                            scheme = LuxUiScheme.Light,
                            contrast = LuxUiContrast.High,
                            density = LuxUiDensity.Tv,
                            motion = LuxUiMotion.Reduced,
                            dynamicRange = LuxUiDynamicRange.Hdr,
                        ),
                    )
                    assertEquals(false, ui.modes.value.ad.active)

                    ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.BreakStart, podSize = 2))
                    ui.reportAdEvent(
                        LuxUiProviderAdEvent(
                            type = LuxUiAdEvent.AdStart,
                            flags = setOf(LuxUiAdFlag.Skippable),
                            podSize = 2,
                            positionSeconds = 0.0,
                            skipOffsetSeconds = 5.0,
                        ),
                    )

                    val ad = ui.modes.value.ad
                    assertTrue(ad.active)
                    assertEquals(LuxUiSkip.Waiting, ad.skip)
                    assertEquals(1, ad.podIndex)
                    assertEquals(2, ad.podSize)
                    assertEquals(5, ad.countdownSeconds)

                    ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.BreakEnd))
                    assertEquals(false, ui.modes.value.ad.active)
                }
            }
        }
    }

    @Test
    fun oneUiPerPlayerIsReleasedWithItOrBeforeIt() {
        onMain {
            val before = LuxNative.diagnostics()
            val player = LuxPlayer(headless = true)
            val first = LuxUi(player)
            assertThrows(LuxException::class.java) { LuxUi(player) }
            first.close()
            val second = LuxUi(player)
            player.close()
            assertTrue(second.isClosed)
            second.close()
            assertArrayEquals(before, LuxNative.diagnostics())
        }
    }
}
