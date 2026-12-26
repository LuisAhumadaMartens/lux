package cat.lux.port

import android.content.Context
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

internal object CapabilityNative {
    init {
        System.loadLibrary("lux_android_capability_test")
    }

    external fun create(probe: LuxCapabilityProbe, allowSoftware: Boolean): Long

    external fun query(
        handle: Long,
        codec: ByteArray,
        width: Int,
        height: Int,
        frameRate: Int,
        channels: Int,
        sampleRate: Int,
        hdrFormat: ByteArray,
    ): Int

    external fun changes(handle: Long): Int

    external fun output(handle: Long): IntArray

    external fun destroy(handle: Long)
}

private const val TIMED_QUERIES = 1000
private const val CACHED_QUERY_BUDGET_NANOS = 1_000_000L

internal fun platformDecoders(): List<MediaCodecInfo> =
    MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter {
        !it.isEncoder && (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q || !it.isAlias)
    }

internal fun isSoftwareDecoder(info: MediaCodecInfo): Boolean =
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
        info.isSoftwareOnly
    } else {
        val name = info.name.lowercase()
        listOf("omx.google.", "c2.android.", "c2.google.", "omx.ffmpeg.")
            .any { name.startsWith(it) } ||
            (name.startsWith("omx.sec.") && name.contains(".sw.")) ||
            name == "omx.qcom.video.decoder.hevcswvdec"
    }

@RunWith(AndroidJUnit4::class)
class LuxCapabilityProbeTest {
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext

    private fun <T> withProvider(
        probe: LuxCapabilityProbe = LuxCapabilityProbe(context),
        allowSoftware: Boolean = true,
        block: (Long) -> T,
    ): T {
        val handle = CapabilityNative.create(probe, allowSoftware)
        assertNotEquals(0L, handle)
        try {
            return block(handle)
        } finally {
            CapabilityNative.destroy(handle)
        }
    }

    @Test
    fun reportListsExactlyThePlatformDecoders() {
        val reported =
            LuxCapabilityProbe(context)
                .describeDecoders()
                .toString(Charsets.UTF_8)
                .lines()
                .filter { it.isNotEmpty() }
                .map { line -> line.split('\t').let { it[0] + " " + it[1] } }
                .sorted()
        val expected =
            platformDecoders()
                .flatMap { info -> info.supportedTypes.map { info.name + " " + it.lowercase() } }
                .sorted()
        assertEquals(expected, reported)
    }

    @Test
    fun aCachedQueryStaysWithinTheLatencyBudget() {
        withProvider { handle ->
            val codec = "avc1.42E01E".toByteArray()
            val hdr = ByteArray(0)
            val first = CapabilityNative.query(handle, codec, 320, 240, 30, 2, 0, hdr)
            assertNotEquals(-1, first)
            val started = System.nanoTime()
            repeat(TIMED_QUERIES) {
                assertEquals(
                    first,
                    CapabilityNative.query(handle, codec, 320, 240, 30, 2, 0, hdr),
                )
            }
            val meanNanos = (System.nanoTime() - started) / TIMED_QUERIES
            Log.i("LuxCapability", "cached query mean ${meanNanos} ns")
            assertTrue("cached query took ${meanNanos} ns", meanNanos < CACHED_QUERY_BUDGET_NANOS)
        }
    }

    @Test
    fun deviceReportNamesThisDevice() {
        val report = LuxCapabilityProbe(context).describeDevice().toString(Charsets.UTF_8)
        assertEquals("${Build.VERSION.SDK_INT}\t${Build.MODEL}", report)
    }

    @Test
    fun aChangedOutputNotifiesOnceAndAnUnchangedOneDoesNot() {
        var output = "speaker"
        val probe = LuxCapabilityProbe(context) { output }
        withProvider(probe) { handle ->
            probe.checkForChange()
            assertEquals(0, CapabilityNative.changes(handle))
            output = "hdmi"
            probe.checkForChange()
            probe.checkForChange()
            assertEquals(1, CapabilityNative.changes(handle))
        }
        output = "headphones"
        probe.checkForChange()
    }
}
