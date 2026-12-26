package cat.lux.core

import cat.lux.LuxEventType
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
import cat.lux.LuxUiSection
import cat.lux.LuxUiSlot
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

private class FakeEffect(val longs: LongArray, val text: String)

private class FakeUiBindings : LuxUiBindings {
    val calls = mutableListOf<String>()
    val effects = ArrayDeque<FakeEffect>()
    val reads = mutableListOf<Int>()
    var changed = (1 shl 6) - 1
    var phase = "idle"
    var videoFillMode = "solid"
    var videoFillColor = ""
    var time = 5_000_000L
    var destroyed = 0
    var failingSection = -1
    var onDispatch: () -> Unit = {}

    override fun create(player: Long, layout: Int, rightToLeft: Boolean): Long {
        calls.add("create $player $layout $rightToLeft")
        return 7
    }

    override fun destroy(ui: Long) {
        destroyed += 1
    }

    override fun dispatch(ui: Long, kind: Int, argument: Int, value: Double) {
        calls.add("dispatch $kind $argument $value")
        onDispatch()
    }

    override fun dispatchKey(ui: Long, key: ByteArray): Boolean {
        calls.add("key ${key.text()}")
        onDispatch()
        return key.text() == "Space"
    }

    override fun notifyPresentation(ui: Long, presentation: Int) {
        calls.add("presentation $presentation")
    }

    override fun reportPresentationAvailable(ui: Long, presentation: Int, available: Boolean) {
        calls.add("available $presentation $available")
    }

    override fun reportGamut(ui: Long, gamut: Int) {
        calls.add("gamut $gamut")
    }

    override fun reportContexts(ui: Long, scheme: Int, contrast: Int, density: Int, motion: Int, dynamicRange: Int) {
        calls.add("contexts $scheme $contrast $density $motion $dynamicRange")
    }

    override fun reportAdEvent(
        ui: Long,
        type: Int,
        flags: Int,
        podPosition: Int,
        podSize: Int,
        positionSeconds: Double,
        skipOffsetSeconds: Double,
    ) {
        calls.add("ad $type $flags $podPosition $podSize $positionSeconds $skipOffsetSeconds")
    }

    override fun takeFrame(ui: Long, longs: LongArray) {
        longs[0] = changed.toLong()
        changed = 0
    }

    override fun readSection(ui: Long, section: Int): ByteArray {
        reads.add(section)
        if (section == failingSection) {
            return "{".utf8()
        }
        return sectionText(section).utf8()
    }

    override fun pollEffect(ui: Long, longs: LongArray): ByteArray? {
        val effect = effects.removeFirstOrNull() ?: return null
        effect.longs.copyInto(longs)
        return effect.text.utf8()
    }

    override fun getTime(ui: Long): Long = time

    override fun registerControl(
        ui: Long,
        name: ByteArray,
        labelKey: ByteArray,
        iconToken: ByteArray,
        slot: Int,
    ): Int {
        calls.add("register ${name.text()} ${labelKey.text()} ${iconToken.text()} $slot")
        return 64
    }

    override fun updateControl(ui: Long, name: ByteArray, visible: Int, enabled: Int, pressed: Int) {
        calls.add("update ${name.text()} $visible $enabled $pressed")
    }

    fun queueEffect(kind: LuxUiEffect, sequence: Long, text: String) {
        effects.add(FakeEffect(longArrayOf(kind.value.toLong(), sequence, 1, 1), text))
    }

    private fun sectionText(section: Int): String =
        when (section) {
            0 -> """{"version":1,"items":[]}"""
            1 -> """{"version":1,"open":false,"path":[],"highlighted":0,"root":null}"""
            2 ->
                """{"version":1,"playhead":{"position_us":1000000,"rate":2,"anchor_us":5000000},""" +
                    """"duration_us":9000000,"duration_known":true,"live":false,"at_live_edge":false,""" +
                    """"window_us":[0,9000000],"buffered_us":[],"ad_markers":[],"scrub":null}"""
            3 -> """{"version":1,"target":null,"restore":"play_pause","edges":[]}"""
            4 -> """{"version":1,"queue":[]}"""
            else ->
                """{"version":1,"phase":"$phase","spinner":false,"error":null,"chrome_visible":true,""" +
                    """"ad":{"active":false,"owner":"ui","skip":"not_skippable","phase":"loading",""" +
                    """"provider_owns_skip":false,"show_countdown":true,"show_pod_position":true,""" +
                    """"countdown_seconds":0,"pod_index":0,"pod_size":0},"presentation":"inline",""" +
                    """"pip":{"suspended":false,"held":false,"restore":"inline","captions_mirrored":false},""" +
                    """"layout":"mobile","rtl":true,"video_fit":"contain",""" +
                    """"video_fill_mode":"$videoFillMode","video_fill_color":"$videoFillColor"}"""
        }
}

@OptIn(ExperimentalCoroutinesApi::class)
class LuxUiTest {
    private val fixture = Fixture()
    private val player = fixture.player
    private val bindings = FakeUiBindings()
    private var nanos = 1_000_000_000L

    private fun ui(): LuxUi = LuxUi(player, bindings, LuxUiLayout.Mobile, true) { nanos }

    @Test
    fun pausingThroughTheUiCountsAsAPauseRequest() {
        val ui = ui()
        val before = player.pauseRequestCount

        ui.send(LuxUiIntent.Play)
        assertEquals(before, player.pauseRequestCount)
        ui.send(LuxUiIntent.Pause)

        assertEquals(before + 1, player.pauseRequestCount)
    }

    @Test
    fun aToggleThatPausesCountsAsAPauseRequest() {
        val ui = ui()
        bindings.onDispatch = { fixture.bindings.paused = !fixture.bindings.paused }
        fixture.bindings.paused = false
        val before = player.pauseRequestCount

        ui.send(LuxUiIntent.TogglePlay)
        ui.send(LuxUiIntent.TogglePlay)
        ui.dispatchKey("Space")
        ui.dispatchKey("Space")

        assertEquals(before + 2, player.pauseRequestCount)
    }

    @Test
    fun creationReadsEverySectionOnce() {
        val ui = ui()

        assertEquals("create 1 1 true", bindings.calls.first())
        assertEquals((0..5).toList(), bindings.reads)
        assertEquals("play_pause", ui.focus.value.restore)
        assertTrue(ui.modes.value.rightToLeft)
        assertTrue(ui.modes.value.controlBarRightToLeft)
    }

    @Test
    fun hostReportsCrossAsAbiValues() {
        val ui = ui()
        bindings.calls.clear()

        ui.reportPresentationAvailable(LuxUiPresentation.PictureInPicture, true)
        ui.reportPresentationAvailable(LuxUiPresentation.Fullscreen, false)
        assertThrows(IllegalArgumentException::class.java) {
            ui.reportPresentationAvailable(LuxUiPresentation.Inline, true)
        }
        ui.reportGamut(LuxUiGamut.DisplayP3)
        ui.reportContexts(LuxUiContexts())
        ui.reportContexts(
            LuxUiContexts(
                scheme = LuxUiScheme.Light,
                contrast = LuxUiContrast.High,
                density = LuxUiDensity.Tv,
                motion = LuxUiMotion.Reduced,
                dynamicRange = LuxUiDynamicRange.Hdr,
            ),
        )
        ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.BreakStart))
        ui.reportAdEvent(
            LuxUiProviderAdEvent(
                type = LuxUiAdEvent.Progress,
                flags = setOf(LuxUiAdFlag.Skippable, LuxUiAdFlag.ProviderOwnsSkip),
                podPosition = 1,
                podSize = 3,
                positionSeconds = 0.5,
                skipOffsetSeconds = 5.0,
            ),
        )

        assertEquals(
            listOf(
                "available 2 true",
                "available 1 false",
                "gamut 1",
                "contexts 0 0 1 0 0",
                "contexts 1 1 3 1 1",
                "ad 0 0 0 1 NaN NaN",
                "ad 2 5 1 3 0.5 5.0",
            ),
            bindings.calls,
        )
    }

    @Test
    fun aNegativePodOrAClosedUiSendsNoReport() {
        val ui = ui()
        bindings.calls.clear()

        assertThrows(IllegalArgumentException::class.java) {
            ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.AdStart, podPosition = -1))
        }
        assertThrows(IllegalArgumentException::class.java) {
            ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.AdStart, podSize = -1))
        }
        ui.close()
        assertThrows(IllegalStateException::class.java) {
            ui.reportPresentationAvailable(LuxUiPresentation.PictureInPicture, true)
        }
        assertThrows(IllegalStateException::class.java) { ui.reportGamut(LuxUiGamut.Srgb) }
        assertThrows(IllegalStateException::class.java) { ui.reportContexts(LuxUiContexts()) }
        assertThrows(IllegalStateException::class.java) {
            ui.reportAdEvent(LuxUiProviderAdEvent(LuxUiAdEvent.AdStart))
        }

        assertTrue(bindings.calls.isEmpty())
    }

    @Test
    fun theModesCarryTheVideoFillOfTheFrame() {
        bindings.videoFillMode = "ambient"
        bindings.videoFillColor = "#102030"

        val modes = ui().modes.value

        assertEquals(LuxUiVideoFillMode.Ambient, modes.videoFillMode)
        assertEquals("#102030", modes.videoFillColor)
    }

    @Test
    fun onlyChangedSectionsAreReadAgain() {
        val ui = ui()
        bindings.reads.clear()

        ui.send(LuxUiIntent.TogglePlay)
        assertTrue(bindings.reads.isEmpty())

        bindings.phase = "playing"
        bindings.changed = 1 shl LuxUiSection.Modes.value.toInt()
        ui.send(LuxUiIntent.SeekToFraction, value = 0.5)

        assertEquals(listOf(5), bindings.reads)
        assertEquals(LuxUiPhase.Playing, ui.modes.value.phase)
        assertEquals("dispatch 4 0 0.5", bindings.calls.last())
    }

    @Test
    fun aPlayerNotificationRefreshesTheState() {
        val ui = ui()
        bindings.phase = "buffering"
        bindings.changed = 1 shl LuxUiSection.Modes.value.toInt()

        fixture.bindings.emit(LuxEventType.Waiting)
        player.drain()

        assertEquals(LuxUiPhase.Buffering, ui.modes.value.phase)
    }

    @Test
    fun registrationReturnsItsReportWhenAnEffectRegistersAnotherTheme() {
        val ui = ui()
        val themes = fixture.bindings.themes
        themes.reportAfterRegistration =
            """{"operation":"registration","registered":true,"applied":true,"id":"first","diagnostics":[]}"""
        ui.listener =
            LuxUiEffectListener {
                themes.reportAfterRegistration =
                    """{"operation":"registration","registered":true,"applied":true,"id":"second","diagnostics":[]}"""
                player.registerTheme(byteArrayOf(2))
            }
        bindings.queueEffect(LuxUiEffect.CustomAction, 1, "theme")

        val first = player.registerTheme(byteArrayOf(1))

        assertEquals("first", first.id)
        assertEquals("second", player.themeReport?.id)
    }

    @Test
    fun effectsReachTheFlowAndTheListenerInOrder() =
        runTest {
            val ui = ui()
            val flowed = mutableListOf<String>()
            val heard = mutableListOf<LuxUiHostEffect>()
            backgroundScope.launch(eager()) { ui.effects.collect { flowed.add(it.text) } }
            ui.listener =
                LuxUiEffectListener {
                    heard.add(it)
                    if (it.sequence == 1L) {
                        bindings.queueEffect(LuxUiEffect.BackToApp, 3, "")
                        ui.send(LuxUiIntent.Play)
                    }
                }
            bindings.queueEffect(LuxUiEffect.CustomAction, 1, "cast")
            bindings.queueEffect(LuxUiEffect.MenuChoice, 2, "speed:2")

            ui.send(LuxUiIntent.ActivateCustom, 64)

            assertEquals(listOf(1L, 2L, 3L), heard.map { it.sequence })
            assertEquals(listOf("cast", "speed:2", ""), flowed)
            assertEquals(LuxUiEffect.CustomAction, heard.first().kind)
            assertEquals(LuxUiPresentation.Fullscreen, heard.first().presentation)
            assertTrue(heard.first().enabled)
        }

    @Test
    fun keysPresentationAndControlsAreForwarded() {
        val ui = ui()

        assertTrue(ui.dispatchKey("Space"))
        assertFalse(ui.dispatchKey("q"))
        ui.notifyPresentation(LuxUiPresentation.Fullscreen)
        assertEquals(64, ui.registerControl("cast", "app.cast", "app.icon_cast", LuxUiSlot.Leading))
        ui.updateControl("cast", visible = false, pressed = true)

        assertEquals(
            listOf(
                "key Space",
                "key q",
                "presentation 1",
                "register cast app.cast app.icon_cast 1",
                "update cast 0 2 1",
            ),
            bindings.calls.drop(1),
        )
    }

    @Test
    fun thePlayheadExtrapolatesOnTheMachineClock() {
        val ui = ui()
        assertEquals(5_000_000L, ui.nowUs())

        nanos += 1_500_000_000L

        assertEquals(6_500_000L, ui.nowUs())
        assertEquals(4_000_000L, ui.seekBar.value.positionUsAt(ui.nowUs()))
        assertEquals(9_000_000L, ui.seekBar.value.positionUsAt(60_000_000L))
        assertEquals(0L, ui.seekBar.value.positionUsAt(0L))
    }

    @Test
    fun closingTheUiLeavesThePlayerUsable() {
        val ui = ui()

        ui.close()
        ui.close()

        assertTrue(ui.isClosed)
        assertEquals(1, bindings.destroyed)
        assertThrows(IllegalStateException::class.java) { ui.send(LuxUiIntent.Play) }
        player.drain()
        assertFalse(player.isClosed)
    }

    @Test
    fun closingThePlayerReleasesTheUiWithoutDestroyingItTwice() {
        val ui = ui()

        player.close()
        ui.close()

        assertTrue(ui.isClosed)
        assertEquals(0, bindings.destroyed)
    }

    @Test
    fun aSectionThatCannotBeReadDestroysTheNewUi() {
        bindings.failingSection = LuxUiSection.Menu.value.toInt()

        assertThrows(IllegalArgumentException::class.java) { ui() }

        assertEquals(1, bindings.destroyed)
    }
}
