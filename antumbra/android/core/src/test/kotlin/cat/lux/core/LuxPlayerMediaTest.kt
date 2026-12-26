package cat.lux.core

import cat.lux.LuxAssCuePlacement
import cat.lux.LuxAudioTrackKind
import cat.lux.LuxStyledCueFlag
import cat.lux.LuxStyledRunFlag
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class LuxPlayerMediaTest {
    private val fixture = Fixture()
    private val media = fixture.bindings.media
    private val player = fixture.player

    @Test
    fun everySourceAssignmentAndReloadStartsANewGeneration() {
        val url = "https://example.test/film.mp4"
        val before = player.loadGeneration
        player.source = url
        player.source = url
        player.pause()
        assertEquals(before + 2, player.loadGeneration)

        player.source = ""
        player.source = url
        player.load()
        assertEquals(before + 5, player.loadGeneration)
    }

    @Test
    fun aTimeMappingIsHandedToNativeCodeAndCleared() {
        val mapping =
            object : LuxAdTimeMapping {
                override fun hasMapping(): Boolean = true

                override fun contentTimeForStreamTime(streamTime: Double): Double = streamTime - 30.0

                override fun streamTimeForContentTime(contentTime: Double): Double = contentTime + 30.0

                override fun previousBreakForStreamTime(streamTime: Double): LuxAdBreak? =
                    if (streamTime < 10.0) {
                        null
                    } else {
                        LuxAdBreak("pré-roll", 1.0, 31.0, 2.0, 3.0, null, null, false, false)
                    }
            }

        player.setAdTimeMapping(mapping)
        val adapter = requireNotNull(media.mapping)

        assertTrue(adapter.hasMapping())
        assertEquals(12.0, adapter.contentTime(42.0), 0.0)
        assertEquals(42.0, adapter.streamTime(12.0), 0.0)
        val times = DoubleArray(4)
        assertNull(adapter.previousBreak(5.0, times))
        assertEquals("pré-roll", adapter.previousBreak(40.0, times)!!.text())
        assertArrayEquals(doubleArrayOf(1.0, 31.0, 2.0, 3.0), times, 0.0)

        player.setAdTimeMapping(null)

        assertNull(media.mapping)
        assertEquals(listOf("mapping set", "mapping cleared"), media.calls.filter { it.startsWith("mapping") })
    }

    @Test
    fun aStyledCueSurvivesEncodingAndDecoding() {
        val cue =
            LuxTextCue(
                startTime = 1.0,
                endTime = 2.5,
                runs =
                    listOf(
                        LuxTextRun(
                            text = "Héllo 😀",
                            voice = "Ada",
                            language = "en-GB",
                            classes = listOf("loud", ""),
                            flags = setOf(LuxStyledRunFlag.Bold, LuxStyledRunFlag.HasForegroundColor),
                            fontFamily = "Inter",
                            fontSize = 5.0,
                            foregroundArgb = 0x80FF0000.toInt(),
                            color = "red",
                        ),
                        LuxTextRun(text = "world", timestamp = 1.5),
                    ),
                id = 9,
                flags = setOf(LuxStyledCueFlag.Vertical, LuxStyledCueFlag.RightToLeft),
                line = 80.0,
                position = 25.0,
                size = 60.0,
                region = "bottom",
                alignment = "start",
                positionAlignment = "line-left",
                lineAlignment = "end",
                rubyAnnotation = "ruby",
                fadeInSeconds = 0.2,
                fadeOutSeconds = 0.3,
                assPlacement = LuxAssCuePlacement.Aligned,
                assScriptHeight = 720.0,
            )

        assertEquals(cue, LuxCueCodec.decode(LuxCueCodec.encode(cue)))
    }

    @Test
    fun aCueWithoutAnIdAsksForOne() {
        val encoded = LuxCueCodec.encode(LuxTextCue(0.0, 1.0, emptyList()))

        assertTrue(encoded.longs[0] and LuxStyledCueFlag.AssignId.value.toLong() != 0L)
    }

    @Test
    fun audioTrackStringsAreSplitByTheirSizes() {
        media.audio = listOf(FakeAudioTrack(intArrayOf(4, 1, 2, 9, 2), "a1Françaisfr"))

        val track = player.audioTracks.single()

        assertEquals(LuxAudioTrack("a1", LuxAudioTrackKind.Dub, "Français", "fr", true), track)
    }

    @Test
    fun serverGuidedBreaksCarryTheirOptionalFields() {
        val accepted =
            player.setServerGuidedAdBreaks(
                listOf(
                    LuxServerGuidedAdBreak("pré", 0.0, 10.0, resumeOffset = 2.0, restrictSkip = true),
                    LuxServerGuidedAdBreak("mid", 30.0, 5.0, skipControlDuration = 3.0),
                ),
            )

        assertTrue(accepted)
        assertEquals("prémid", media.adIds)
        assertArrayEquals(intArrayOf(4, 3), media.adIdSizes)
        assertArrayEquals(
            doubleArrayOf(0.0, 10.0, 2.0, 0.0, 0.0, 30.0, 5.0, 0.0, 0.0, 3.0),
            media.adValues,
            0.0,
        )
        assertArrayEquals(
            intArrayOf(AD_HAS_RESUME_OFFSET or AD_RESTRICT_SKIP, AD_HAS_SKIP_CONTROL_DURATION),
            media.adFlags,
        )
    }

    @Test
    fun theCurrentBreakOmitsAbsentValues() {
        assertNull(player.currentAdBreak)
        media.currentBreak = "mid"

        assertEquals(
            LuxAdBreak("mid", 1.0, 3.0, 1.0, 1.0, 0.5, null, restrictSkip = false, restrictJump = true),
            player.currentAdBreak,
        )
    }

    @Test
    fun restrictionsAreDeliveredOnlyWhileCollected() =
        runTest {
            val received = mutableListOf<LuxAdRestriction>()
            val job = backgroundScope.launch(eager()) { player.adRestrictions.collect { received.add(it) } }
            media.restrictions.add("mid" to 2.0)

            player.drain()
            job.cancel()

            assertEquals(listOf(LuxAdRestriction(LuxAdRestrictionKind.PlaybackRate, "mid", 2.0)), received)
            assertEquals(listOf("restrictions true", "restrictions false"), media.calls)
        }

    @Test
    fun timedMetadataIsSplitAndTheFlowEndsWhenThePlayerCloses() =
        runTest {
            val received = mutableListOf<LuxTimedMetadata>()
            val job = backgroundScope.launch(eager()) { player.timedMetadata.collect { received.add(it) } }
            media.metadata.add(longArrayOf(1, 7, 3, 1, 2) to byteArrayOf(105, 100, 51, 118, 1, 2))

            player.drain()
            player.close()

            val metadata = received.single()
            assertEquals(LuxTimedMetadataKind.Id3, metadata.kind)
            assertEquals("id3", metadata.scheme)
            assertEquals("v", metadata.value)
            assertEquals(7L, metadata.id)
            assertEquals(2.0, metadata.startTime, 0.0)
            assertArrayEquals(byteArrayOf(1, 2), metadata.payload)
            assertTrue(job.isCompleted)
            assertEquals(listOf("metadata true"), media.calls)
        }

    @Test
    fun nothingIsPolledWithoutACollector() {
        media.restrictions.add("mid" to 2.0)

        player.drain()

        assertEquals(1, media.restrictions.size)
    }
}
