package cat.lux.core

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import cat.lux.LuxStatus
import cat.lux.settings.LuxSettings
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class LuxThemeBindingsTest {
    private fun <T> onMain(block: () -> T): T {
        var outcome: Result<T>? = null
        InstrumentationRegistry.getInstrumentation().runOnMainSync { outcome = runCatching(block) }
        return outcome!!.getOrThrow()
    }

    @Test
    fun aLiveSelectionSwitchesTheThemeOfTheUiAndReportsWhy() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                assertNull(player.themeReport)
                LuxUi(player).use {
                    val created = requireNotNull(player.themeReport)
                    assertEquals(LuxThemeOperation.Selection, created.operation)
                    assertTrue(created.applied)
                    assertNull(created.registered)

                    player.setSetting(LuxSettings.UI_THEME_ID, "cat.lux.theme.edge")
                    val switched = requireNotNull(player.themeReport)
                    assertTrue(switched.applied)
                    assertEquals("cat.lux.theme.edge", switched.id)

                    player.setSetting(LuxSettings.UI_THEME_ID, "cat.example.theme.nowhere")
                    val refused = requireNotNull(player.themeReport)
                    assertFalse(refused.applied)
                    assertEquals("cat.example.theme.nowhere", refused.id)
                    assertTrue(refused.diagnostics.any { it.rule == "theme.library.unknown" })
                }
            }
        }
    }

    @Test
    fun theReleasedBuildSaysWhyItRegistersNoTheme() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                val report = player.registerTheme(byteArrayOf(1, 2, 3))

                assertEquals(LuxThemeOperation.Registration, report.operation)
                assertEquals(false, report.registered)
                assertFalse(report.applied)
                assertTrue(report.diagnostics.any { it.rule == "theme.registry.unavailable" })
                assertEquals(report, player.themeReport)
                val empty = assertThrows(LuxException::class.java) { player.registerTheme(ByteArray(0)) }
                assertEquals(LuxStatus.InvalidArgument, empty.status)
            }
        }
    }

    @Test
    fun anEmptyDigestIsRefusedBeforeTheBundleIsExamined() {
        onMain {
            LuxPlayer(headless = true).use { player ->
                val empty = assertThrows(LuxException::class.java) { player.registerTheme(byteArrayOf(1, 2, 3), "") }
                assertEquals(LuxStatus.InvalidArgument, empty.status)
                assertNull(player.themeReport)

                val report = player.registerTheme(byteArrayOf(1, 2, 3), "a".repeat(64))
                assertEquals(false, report.registered)
            }
        }
    }
}
