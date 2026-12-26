package cat.lux.port

import android.content.Context
import android.hardware.display.DisplayManager
import android.media.AudioManager
import android.media.MediaCodecInfo
import android.media.MediaCodecInfo.CodecProfileLevel
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.view.Display
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import kotlin.math.roundToInt
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

private const val SUPPORTED = 1
private const val SMOOTH = 2
private const val POWER_EFFICIENT = 4
private const val SOFTWARE_SMOOTH_SAMPLES_PER_SECOND = 1920.0 * 1080.0 * 60.0
private const val ASSUMED_FRAME_RATE = 60
private const val REPORTED_MISMATCHES = 40

private class VideoCodec(
    val codec: String,
    val mime: String,
    val profiles: List<Int> = emptyList(),
    val level: Int = 0,
)

private class AudioCodec(val codec: String, val mime: String, val profile: Int? = null)

private const val AVC = "video/avc"
private const val HEVC = "video/hevc"
private const val VP9 = "video/x-vnd.on2.vp9"
private const val AV1 = "video/av01"
private const val AAC = "audio/mp4a-latm"

private val baseline =
    listOf(CodecProfileLevel.AVCProfileBaseline, CodecProfileLevel.AVCProfileConstrainedBaseline)
private val constrainedHigh =
    listOf(CodecProfileLevel.AVCProfileHigh, CodecProfileLevel.AVCProfileConstrainedHigh)
private val hevcMain10 =
    listOf(
        CodecProfileLevel.HEVCProfileMain10,
        CodecProfileLevel.HEVCProfileMain10HDR10,
        CodecProfileLevel.HEVCProfileMain10HDR10Plus,
    )
private val vp9Profile2 =
    listOf(
        CodecProfileLevel.VP9Profile2,
        CodecProfileLevel.VP9Profile2HDR,
        CodecProfileLevel.VP9Profile2HDR10Plus,
    )
private val vp9Profile3 =
    listOf(
        CodecProfileLevel.VP9Profile3,
        CodecProfileLevel.VP9Profile3HDR,
        CodecProfileLevel.VP9Profile3HDR10Plus,
    )
private val av1TenBit =
    listOf(
        CodecProfileLevel.AV1ProfileMain10,
        CodecProfileLevel.AV1ProfileMain10HDR10,
        CodecProfileLevel.AV1ProfileMain10HDR10Plus,
    )
private val av1EightBit = listOf(CodecProfileLevel.AV1ProfileMain8) + av1TenBit

private val videoCodecs =
    listOf(
        VideoCodec("avc1", AVC),
        VideoCodec("avc1.42E00B", AVC, baseline, CodecProfileLevel.AVCLevel11),
        VideoCodec("avc1.42F00B", AVC, baseline, CodecProfileLevel.AVCLevel1b),
        VideoCodec("avc1.42E01E", AVC, baseline, CodecProfileLevel.AVCLevel3),
        VideoCodec(
            "avc1.42001E",
            AVC,
            listOf(CodecProfileLevel.AVCProfileBaseline),
            CodecProfileLevel.AVCLevel3,
        ),
        VideoCodec(
            "avc1.4D401F",
            AVC,
            listOf(CodecProfileLevel.AVCProfileMain),
            CodecProfileLevel.AVCLevel31,
        ),
        VideoCodec(
            "avc1.58001E",
            AVC,
            listOf(CodecProfileLevel.AVCProfileExtended),
            CodecProfileLevel.AVCLevel3,
        ),
        VideoCodec(
            "avc1.640028",
            AVC,
            listOf(CodecProfileLevel.AVCProfileHigh),
            CodecProfileLevel.AVCLevel4,
        ),
        VideoCodec("avc1.640C2A", AVC, constrainedHigh, CodecProfileLevel.AVCLevel42),
        VideoCodec(
            "avc1.64003E",
            AVC,
            listOf(CodecProfileLevel.AVCProfileHigh),
            CodecProfileLevel.AVCLevel62,
        ),
        VideoCodec(
            "avc1.6E0033",
            AVC,
            listOf(CodecProfileLevel.AVCProfileHigh10),
            CodecProfileLevel.AVCLevel51,
        ),
        VideoCodec(
            "avc1.7A0033",
            AVC,
            listOf(CodecProfileLevel.AVCProfileHigh422),
            CodecProfileLevel.AVCLevel51,
        ),
        VideoCodec(
            "avc1.F40033",
            AVC,
            listOf(CodecProfileLevel.AVCProfileHigh444),
            CodecProfileLevel.AVCLevel51,
        ),
        VideoCodec(
            "hvc1.1.6.L93.B0",
            HEVC,
            listOf(CodecProfileLevel.HEVCProfileMain),
            CodecProfileLevel.HEVCMainTierLevel31,
        ),
        VideoCodec(
            "hvc1.1.6.H120.B0",
            HEVC,
            listOf(CodecProfileLevel.HEVCProfileMain),
            CodecProfileLevel.HEVCHighTierLevel4,
        ),
        VideoCodec(
            "hvc1.1.6.L186.B0",
            HEVC,
            listOf(CodecProfileLevel.HEVCProfileMain),
            CodecProfileLevel.HEVCMainTierLevel62,
        ),
        VideoCodec("hvc1.2.4.L153.B0", HEVC, hevcMain10, CodecProfileLevel.HEVCMainTierLevel51),
        VideoCodec("hvc1.2.4.H156.B0", HEVC, hevcMain10, CodecProfileLevel.HEVCHighTierLevel52),
        VideoCodec(
            "hvc1.3.E.L93.B0",
            HEVC,
            listOf(CodecProfileLevel.HEVCProfileMainStill),
            CodecProfileLevel.HEVCMainTierLevel31,
        ),
        VideoCodec("vp8", "video/x-vnd.on2.vp8"),
        VideoCodec(
            "vp09.00.31.08",
            VP9,
            listOf(CodecProfileLevel.VP9Profile0),
            CodecProfileLevel.VP9Level31,
        ),
        VideoCodec(
            "vp09.00.51.08",
            VP9,
            listOf(CodecProfileLevel.VP9Profile0),
            CodecProfileLevel.VP9Level51,
        ),
        VideoCodec(
            "vp09.01.31.08",
            VP9,
            listOf(CodecProfileLevel.VP9Profile1),
            CodecProfileLevel.VP9Level31,
        ),
        VideoCodec("vp09.02.41.10", VP9, vp9Profile2, CodecProfileLevel.VP9Level41),
        VideoCodec("vp09.03.41.10", VP9, vp9Profile3, CodecProfileLevel.VP9Level41),
        VideoCodec("av01.0.04M.08", AV1, av1EightBit, CodecProfileLevel.AV1Level3),
        VideoCodec("av01.0.13M.10", AV1, av1TenBit, CodecProfileLevel.AV1Level51),
        VideoCodec("av01.0.08H.10", AV1, av1TenBit, CodecProfileLevel.AV1Level4),
    )

private val audioCodecs =
    listOf(
        AudioCodec("mp4a.40.2", AAC, CodecProfileLevel.AACObjectLC),
        AudioCodec("mp4a.40.5", AAC, CodecProfileLevel.AACObjectHE),
        AudioCodec("mp4a.40.29", AAC, CodecProfileLevel.AACObjectHE_PS),
        AudioCodec("mp4a.40.23", AAC, CodecProfileLevel.AACObjectLD),
        AudioCodec("mp4a.40.39", AAC, CodecProfileLevel.AACObjectELD),
        AudioCodec("mp4a.40.42", AAC, CodecProfileLevel.AACObjectXHE),
        AudioCodec("mp4a.40.1", AAC, CodecProfileLevel.AACObjectMain),
        AudioCodec("mp3", "audio/mpeg"),
        AudioCodec("opus", "audio/opus"),
        AudioCodec("vorbis", "audio/vorbis"),
        AudioCodec("flac", "audio/flac"),
        AudioCodec("ac-3", "audio/ac3"),
        AudioCodec("ec-3", "audio/eac3"),
    )

private val videoSizes =
    listOf(
        176 to 144,
        320 to 240,
        640 to 368,
        1280 to 720,
        1920 to 1088,
        2560 to 1440,
        3840 to 2160,
        4096 to 2304,
        8192 to 4320,
        16384 to 16384,
    )
private val frameRates = listOf(0, 30, 60, 120)
private val channelCounts = listOf(1, 2, 3, 5, 6, 7, 8, 12, 64)
private val sampleRates = listOf(8000, 11025, 22050, 44100, 48000, 88200, 96000, 192000, 384000)

@RunWith(AndroidJUnit4::class)
class LuxCapabilityAgreementTest {
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext

    private fun candidates(mime: String, software: Boolean): List<MediaCodecInfo> =
        platformDecoders().filter { info ->
            (software || !isSoftwareDecoder(info)) &&
                info.supportedTypes.any { it.equals(mime, ignoreCase = true) } &&
                info.getCapabilitiesForType(mime).let { capabilities ->
                    !capabilities.isFeatureRequired(
                        MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback,
                    ) &&
                        !capabilities.isFeatureRequired(
                            MediaCodecInfo.CodecCapabilities.FEATURE_TunneledPlayback,
                        )
                }
        }

    private fun align(value: Int, alignment: Int): Int =
        if (alignment <= 1) value else (value + alignment - 1) / alignment * alignment

    private fun isHardwareAccelerated(info: MediaCodecInfo): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            info.isHardwareAccelerated
        } else {
            !isSoftwareDecoder(info)
        }

    private fun decodes(
        info: MediaCodecInfo,
        codec: VideoCodec,
        width: Int,
        height: Int,
        frameRate: Int = 0,
    ): Boolean {
        val capabilities = info.getCapabilitiesForType(codec.mime)
        val video = capabilities.videoCapabilities
        val format =
            MediaFormat.createVideoFormat(
                codec.mime,
                align(width, video.widthAlignment),
                align(height, video.heightAlignment),
            )
        if (frameRate > 0) {
            format.setInteger(MediaFormat.KEY_FRAME_RATE, frameRate)
        }
        if (codec.profiles.isEmpty() || capabilities.profileLevels.isEmpty()) {
            return capabilities.isFormatSupported(format)
        }
        return codec.profiles.any { profile ->
            format.setInteger(MediaFormat.KEY_PROFILE, profile)
            format.setInteger(MediaFormat.KEY_LEVEL, codec.level)
            capabilities.isFormatSupported(format)
        }
    }

    private fun reaches(
        info: MediaCodecInfo,
        codec: VideoCodec,
        width: Int,
        height: Int,
        frameRate: Int,
    ): Boolean {
        val video = info.getCapabilitiesForType(codec.mime).videoCapabilities
        val alignedWidth = align(width, video.widthAlignment)
        val alignedHeight = align(height, video.heightAlignment)
        val samples =
            width.toDouble() * height * (if (frameRate > 0) frameRate else ASSUMED_FRAME_RATE)
        if (!isHardwareAccelerated(info) && samples > SOFTWARE_SMOOTH_SAMPLES_PER_SECOND) {
            return false
        }
        if (frameRate == 0) {
            return true
        }
        if (!video.areSizeAndRateSupported(alignedWidth, alignedHeight, frameRate.toDouble()) ||
            !decodes(info, codec, width, height, frameRate)
        ) {
            return false
        }
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            return true
        }
        val points = video.supportedPerformancePoints
        if (points.isNullOrEmpty()) {
            return true
        }
        val wanted =
            MediaCodecInfo.VideoCapabilities.PerformancePoint(
                alignedWidth,
                alignedHeight,
                frameRate,
            )
        return points.any { it.covers(wanted) }
    }

    private fun platformVideoAnswer(
        codec: VideoCodec,
        width: Int,
        height: Int,
        frameRate: Int,
        software: Boolean,
    ): Int {
        val able =
            candidates(codec.mime, software).filter { decodes(it, codec, width, height) }
        if (able.isEmpty()) {
            return 0
        }
        val smooth = able.filter { reaches(it, codec, width, height, frameRate) }
        val best = smooth.ifEmpty { able }
        return SUPPORTED or
            (if (smooth.isEmpty()) 0 else SMOOTH) or
            (if (best.any(::isHardwareAccelerated)) POWER_EFFICIENT else 0)
    }

    private fun platformAudioAnswer(codec: AudioCodec, channels: Int, sampleRate: Int): Int {
        val able =
            candidates(codec.mime, true).any { info ->
                val capabilities = info.getCapabilitiesForType(codec.mime)
                val format = MediaFormat.createAudioFormat(codec.mime, sampleRate, channels)
                if (codec.profile != null && capabilities.profileLevels.isNotEmpty()) {
                    format.setInteger(MediaFormat.KEY_PROFILE, codec.profile)
                }
                capabilities.isFormatSupported(format)
            }
        return if (able) SUPPORTED or SMOOTH or POWER_EFFICIENT else 0
    }

    private fun <T> withProvider(allowSoftware: Boolean = true, block: (Long) -> T): T {
        val handle = CapabilityNative.create(LuxCapabilityProbe(context), allowSoftware)
        assertTrue(handle != 0L)
        try {
            return block(handle)
        } finally {
            CapabilityNative.destroy(handle)
        }
    }

    private fun query(
        handle: Long,
        codec: String,
        width: Int = 0,
        height: Int = 0,
        frameRate: Int = 0,
        channels: Int = 0,
        sampleRate: Int = 0,
        hdrFormat: String = "",
    ): Int =
        CapabilityNative.query(
            handle,
            codec.toByteArray(),
            width,
            height,
            frameRate,
            channels,
            sampleRate,
            hdrFormat.toByteArray(),
        )

    private fun assertAgreement(compared: Int, supported: Int, mismatches: List<String>) {
        Log.i("LuxCapability", "compared $compared answers, $supported supported")
        assertTrue("nothing was supported", supported > 0)
        assertTrue("everything was supported", supported < compared)
        assertTrue(
            "${mismatches.size} of $compared answers differ from the platform: " +
                mismatches.take(REPORTED_MISMATCHES).joinToString("; "),
            mismatches.isEmpty(),
        )
    }

    @Test
    fun videoAnswersMatchThePlatformForEveryProfileSizeAndRate() {
        val mismatches = mutableListOf<String>()
        var compared = 0
        var supported = 0
        for (software in listOf(true, false)) {
            withProvider(software) { handle ->
                for (codec in videoCodecs) {
                    for ((width, height) in videoSizes) {
                        for (frameRate in frameRates) {
                            val expected =
                                platformVideoAnswer(codec, width, height, frameRate, software)
                            val actual = query(handle, codec.codec, width, height, frameRate)
                            compared++
                            if (expected and SUPPORTED != 0) supported++
                            if (expected != actual) {
                                mismatches +=
                                    "${codec.codec} ${width}x$height@$frameRate " +
                                    "software=$software platform=$expected lux=$actual"
                            }
                        }
                    }
                }
            }
        }
        assertAgreement(compared, supported, mismatches)
    }

    @Test
    fun audioAnswersMatchThePlatformForEveryChannelCountAndSampleRate() {
        val mismatches = mutableListOf<String>()
        var compared = 0
        var supported = 0
        withProvider { handle ->
            for (codec in audioCodecs) {
                for (channels in channelCounts) {
                    for (sampleRate in sampleRates) {
                        val expected = platformAudioAnswer(codec, channels, sampleRate)
                        val actual =
                            query(
                                handle,
                                codec.codec,
                                channels = channels,
                                sampleRate = sampleRate,
                            )
                        compared++
                        if (expected and SUPPORTED != 0) supported++
                        if (expected != actual) {
                            mismatches +=
                                "${codec.codec} ${channels}ch ${sampleRate}Hz " +
                                "platform=$expected lux=$actual"
                        }
                    }
                }
            }
        }
        assertAgreement(compared, supported, mismatches)
    }

    @Test
    fun hdrAnswersNeedThePlatformDisplayToShowTheTransfer() {
        val types = hdrTypes(defaultDisplay())
        val codec =
            VideoCodec(
                "hvc1.2.4.L120.B0",
                HEVC,
                hevcMain10,
                CodecProfileLevel.HEVCMainTierLevel4,
            )
        val decodable = platformVideoAnswer(codec, 1280, 720, 30, true)
        withProvider { handle ->
            for ((format, type) in
                listOf(
                    "pq" to Display.HdrCapabilities.HDR_TYPE_HDR10,
                    "hlg" to Display.HdrCapabilities.HDR_TYPE_HLG,
                )) {
                assertEquals(
                    format,
                    if (type in types) decodable else 0,
                    query(handle, codec.codec, 1280, 720, 30, hdrFormat = format),
                )
            }
        }
    }

    @Test
    fun outputDescriptionMatchesTheDisplayAndAudioManagers() {
        val display = defaultDisplay()
        val types = hdrTypes(display)
        val devices =
            (context.getSystemService(Context.AUDIO_SERVICE) as AudioManager)
                .getDevices(AudioManager.GET_DEVICES_OUTPUTS)
        val expected = mutableListOf<Int>()
        for (type in listOf(
            Display.HdrCapabilities.HDR_TYPE_HDR10,
            Display.HdrCapabilities.HDR_TYPE_HLG,
            Display.HdrCapabilities.HDR_TYPE_HDR10_PLUS,
            Display.HdrCapabilities.HDR_TYPE_DOLBY_VISION,
        )) {
            expected += if (type in types) 1 else 0
        }
        expected += devices.flatMap { it.channelCounts.asList() }.maxOrNull() ?: 0
        expected += display.supportedModes.size
        for (mode in display.supportedModes) {
            expected += mode.physicalWidth
            expected += mode.physicalHeight
            expected += (mode.refreshRate * 1000f).roundToInt()
        }
        expected += devices.flatMap { it.encodings.asList() }.distinct().sorted()
        withProvider { handle ->
            assertArrayEquals(expected.toIntArray(), CapabilityNative.output(handle))
        }
    }

    private fun defaultDisplay(): Display =
        (context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager)
            .getDisplay(Display.DEFAULT_DISPLAY)

    @Suppress("DEPRECATION")
    private fun hdrTypes(display: Display): List<Int> =
        display.hdrCapabilities?.supportedHdrTypes?.asList() ?: emptyList()
}
