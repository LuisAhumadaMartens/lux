package cat.lux.core

import cat.lux.LuxStatus
import com.example.themes.useTheme
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class LuxPlayerThemeTest {
    private val fixture = Fixture()
    private val themes = fixture.bindings.themes
    private val player = fixture.player

    @Test
    fun aRegistrationPassesItsChoicesAndReturnsTheReport() {
        themes.reportAfterRegistration =
            """{"applied":true,"diagnostics":[],"id":"cat.example.theme.dusk","operation":"registration",""" +
                """"registered":true,"version":"1.2.0"}"""

        val report = player.registerTheme(byteArrayOf(1, 2, 3), "ab", allowDowngrade = true)
        player.registerTheme(byteArrayOf(4), allowPublisherChange = true)
        player.registerTheme(byteArrayOf(5), allowDowngrade = true, allowPublisherChange = true)
        player.registerTheme(byteArrayOf(6))

        assertEquals(
            LuxThemeReport(
                LuxThemeOperation.Registration,
                true,
                "1.2.0",
                true,
                "cat.example.theme.dusk",
                emptyList(),
            ),
            report,
        )
        assertArrayEquals(byteArrayOf(1, 2, 3), themes.registrations[0].first)
        assertEquals(listOf("ab", null, null, null), themes.registrations.map { it.second })
        assertEquals(listOf(1, 2, 3, 0), themes.registrations.map { it.third })
    }

    @Test
    fun aSelectionReportCarriesItsDiagnosticsAndNoRegistration() {
        assertNull(player.themeReport)
        themes.report =
            """{"applied":false,"diagnostics":[{"file":"theme.json","member":"id","message":"unknown",""" +
                """"rule":"theme.registry.unknown","severity":"error"},{"file":"","member":"","message":"note",""" +
                """"rule":"theme.note","severity":"warning"}],"id":"cat.example.theme.nowhere",""" +
                """"operation":"selection"}"""

        assertEquals(
            LuxThemeReport(
                LuxThemeOperation.Selection,
                null,
                null,
                false,
                "cat.example.theme.nowhere",
                listOf(
                    LuxThemeDiagnostic(
                        LuxThemeSeverity.Error,
                        "theme.registry.unknown",
                        "theme.json",
                        "id",
                        "unknown",
                    ),
                    LuxThemeDiagnostic(LuxThemeSeverity.Warning, "theme.note", "", "", "note"),
                ),
            ),
            player.themeReport,
        )
    }

    @Test
    fun aBuildWithoutReportsRefusesRegistrationAsUnsupported() {
        themes.report = null
        themes.reportAfterRegistration = null

        assertNull(player.themeReport)
        val failure = assertThrows(LuxException::class.java) { player.registerTheme(byteArrayOf(1)) }

        assertEquals(LuxStatus.Unsupported, failure.status)
    }

    @Test
    fun theDesignGuideSampleSelectsOnlyARegisteredTheme() {
        themes.reportAfterRegistration =
            """{"applied":false,"diagnostics":[],"id":"","operation":"registration","registered":false}"""
        assertEquals(false, useTheme(player, byteArrayOf(1))?.registered)
        assertNull(fixture.bindings.settings["ui.theme.id"])

        themes.reportAfterRegistration =
            """{"applied":false,"diagnostics":[],"id":"com.example.theme.dusk","operation":"registration",""" +
                """"registered":true}"""
        useTheme(player, byteArrayOf(2))

        assertEquals("com.example.theme.dusk", fixture.bindings.settings["ui.theme.id"])
    }

    @Test
    fun aClosedPlayerRegistersNothing() {
        player.close()

        assertThrows(IllegalStateException::class.java) { player.registerTheme(byteArrayOf(1)) }
        assertThrows(IllegalStateException::class.java) { player.themeReport }
        assertEquals(0, themes.registrations.size)
    }
}
