package cat.lux.port

import android.content.Context
import android.hardware.display.DisplayManager
import android.media.AudioDeviceCallback
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.Display
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.roundToInt

public class LuxCapabilityProbe internal constructor(
    context: Context,
    private val snapshotOverride: (() -> String)?,
) {
    public constructor(context: Context) : this(context, null)

    private val applicationContext = context.applicationContext ?: context
    private val displays =
        applicationContext.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
    private val audio =
        applicationContext.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private var nativeHandle = 0L
    private var lastSnapshot = ""

    private val displayListener =
        object : DisplayManager.DisplayListener {
            override fun onDisplayAdded(displayId: Int) = checkForChange()

            override fun onDisplayRemoved(displayId: Int) = checkForChange()

            override fun onDisplayChanged(displayId: Int) = checkForChange()
        }

    private val audioCallback =
        object : AudioDeviceCallback() {
            override fun onAudioDevicesAdded(addedDevices: Array<out AudioDeviceInfo>?) =
                checkForChange()

            override fun onAudioDevicesRemoved(removedDevices: Array<out AudioDeviceInfo>?) =
                checkForChange()
        }

    public fun describeDecoders(): ByteArray {
        val report = StringBuilder()
        for (info in codecInfos()) {
            if (info.isEncoder || isAlias(info)) {
                continue
            }
            for (type in info.supportedTypes) {
                val capabilities =
                    runCatching { info.getCapabilitiesForType(type) }.getOrNull() ?: continue
                report.append(info.name).append('\t')
                report.append(type.lowercase()).append('\t')
                report.append(flagsOf(info, capabilities)).append('\t')
                report.append(channelRanges(capabilities.audioCapabilities)).append('\t')
                capabilities.profileLevels.joinTo(report, ",") { "${it.profile}:${it.level}" }
                report.append('\t')
                capabilities.audioCapabilities
                    ?.supportedSampleRateRanges
                    ?.joinTo(report, ",") { "${it.lower}:${it.upper}" }
                report.append('\n')
            }
        }
        return report.toString().toByteArray(Charsets.UTF_8)
    }

    public fun describeDevice(): ByteArray =
        "${Build.VERSION.SDK_INT}\t${Build.MODEL.replace('\t', ' ')}".toByteArray(Charsets.UTF_8)

    public fun videoSupport(
        decoder: ByteArray,
        mime: ByteArray,
        width: Int,
        height: Int,
        frameRate: Double,
        profiles: IntArray,
        level: Int,
    ): Int {
        val name = decoder.toString(Charsets.UTF_8)
        val type = mime.toString(Charsets.UTF_8)
        val info = codecInfos().firstOrNull { it.name == name && !it.isEncoder } ?: return 0
        val capabilities =
            runCatching { info.getCapabilitiesForType(type) }.getOrNull() ?: return 0
        val video = capabilities.videoCapabilities ?: return 0
        val alignedWidth = align(width, video.widthAlignment)
        val alignedHeight = align(height, video.heightAlignment)
        val accepts = { rate: Int ->
            formats(type, alignedWidth, alignedHeight, rate, profiles, level).any {
                capabilities.isFormatSupported(it)
            }
        }
        if (!accepts(0)) {
            return 0
        }
        var bits = SIZE_SUPPORTED
        if (frameRate <= 0.0 || accepts(floor(frameRate).toInt())) {
            bits = bits or RATE_SUPPORTED
        }
        if (frameRate > 0.0 && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val points = video.supportedPerformancePoints
            if (!points.isNullOrEmpty()) {
                bits = bits or PERFORMANCE_POINTS_KNOWN
                val wanted =
                    MediaCodecInfo.VideoCapabilities.PerformancePoint(
                        alignedWidth,
                        alignedHeight,
                        ceil(frameRate).toInt(),
                    )
                if (points.any { it.covers(wanted) }) {
                    bits = bits or PERFORMANCE_POINT_COVERED
                }
            }
        }
        return bits
    }

    public fun describeDisplay(): IntArray {
        val display = displays.getDisplay(Display.DEFAULT_DISPLAY) ?: return intArrayOf(0, 0)
        @Suppress("DEPRECATION")
        val hdrTypes = display.hdrCapabilities?.supportedHdrTypes ?: IntArray(0)
        val types = hdrTypes.fold(0) { mask, type -> mask or (1 shl type) }
        val modes = display.supportedModes
        val report = ArrayList<Int>(2 + modes.size * 3)
        report.add(types)
        report.add(modes.size)
        for (mode in modes) {
            report.add(mode.physicalWidth)
            report.add(mode.physicalHeight)
            report.add((mode.refreshRate * 1000f).roundToInt())
        }
        return report.toIntArray()
    }

    public fun describeAudioOutput(): IntArray {
        val outputs = audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
        val channels = outputs.flatMap { it.channelCounts.asList() }.maxOrNull() ?: 0
        val encodings = outputs.flatMap { it.encodings.asList() }.distinct().sorted()
        return (listOf(channels) + encodings).toIntArray()
    }

    @Synchronized
    public fun startObserving(handle: Long) {
        val alreadyObserving = nativeHandle != 0L
        nativeHandle = handle
        if (alreadyObserving) {
            return
        }
        lastSnapshot = snapshot()
        val handler = Handler(Looper.getMainLooper())
        displays.registerDisplayListener(displayListener, handler)
        audio.registerAudioDeviceCallback(audioCallback, handler)
    }

    @Synchronized
    public fun stopObserving() {
        if (nativeHandle == 0L) {
            return
        }
        nativeHandle = 0L
        displays.unregisterDisplayListener(displayListener)
        audio.unregisterAudioDeviceCallback(audioCallback)
    }

    @Synchronized
    internal fun checkForChange() {
        if (nativeHandle == 0L) {
            return
        }
        val current = snapshot()
        if (current != lastSnapshot) {
            lastSnapshot = current
            nativeOnPlatformChanged(nativeHandle)
        }
    }

    private fun snapshot(): String =
        snapshotOverride?.invoke()
            ?: (describeDisplay().contentToString() + describeAudioOutput().contentToString())

    private external fun nativeOnPlatformChanged(handle: Long)

    private fun codecInfos(): Array<MediaCodecInfo> =
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos

    private fun isAlias(info: MediaCodecInfo): Boolean =
        Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q && info.isAlias

    private fun flagsOf(
        info: MediaCodecInfo,
        capabilities: MediaCodecInfo.CodecCapabilities,
    ): Int {
        var flags = 0
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            if (info.isHardwareAccelerated) flags = flags or HARDWARE
            if (info.isSoftwareOnly) flags = flags or SOFTWARE_ONLY
        } else {
            flags = flags or if (isPlatformSoftwareName(info.name)) SOFTWARE_ONLY else HARDWARE
        }
        if (capabilities.isFeatureSupported(
                MediaCodecInfo.CodecCapabilities.FEATURE_AdaptivePlayback,
            )
        ) {
            flags = flags or ADAPTIVE
        }
        if (capabilities.isFeatureRequired(
                MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback,
            )
        ) {
            flags = flags or SECURE_ONLY
        }
        if (capabilities.isFeatureRequired(
                MediaCodecInfo.CodecCapabilities.FEATURE_TunneledPlayback,
            )
        ) {
            flags = flags or TUNNELED_ONLY
        }
        return flags
    }

    private fun isPlatformSoftwareName(name: String): Boolean {
        val lower = name.lowercase()
        return lower.startsWith("omx.google.") ||
            lower.startsWith("c2.android.") ||
            lower.startsWith("c2.google.") ||
            lower.startsWith("omx.ffmpeg.") ||
            (lower.startsWith("omx.sec.") && lower.contains(".sw.")) ||
            lower == "omx.qcom.video.decoder.hevcswvdec"
    }

    private fun align(value: Int, alignment: Int): Int =
        if (alignment <= 1) value else (value + alignment - 1) / alignment * alignment

    private fun channelRanges(audio: MediaCodecInfo.AudioCapabilities?): String {
        if (audio == null) {
            return ""
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            return audio.inputChannelCountRanges.joinToString(",") { "${it.lower}:${it.upper}" }
        }
        return "1:${audio.maxInputChannelCount.coerceAtLeast(1)}"
    }

    private fun formats(
        type: String,
        width: Int,
        height: Int,
        frameRate: Int,
        profiles: IntArray,
        level: Int,
    ): List<MediaFormat> {
        val sized = {
            MediaFormat.createVideoFormat(type, width, height).apply {
                if (frameRate > 0) setInteger(MediaFormat.KEY_FRAME_RATE, frameRate)
            }
        }
        if (profiles.isEmpty()) {
            return listOf(sized())
        }
        return profiles.map { profile ->
            sized().apply {
                setInteger(MediaFormat.KEY_PROFILE, profile)
                if (level != 0) setInteger(MediaFormat.KEY_LEVEL, level)
            }
        }
    }

    private companion object {
        const val HARDWARE = 1
        const val SOFTWARE_ONLY = 2
        const val ADAPTIVE = 4
        const val SECURE_ONLY = 8
        const val TUNNELED_ONLY = 16
        const val SIZE_SUPPORTED = 1
        const val RATE_SUPPORTED = 2
        const val PERFORMANCE_POINTS_KNOWN = 4
        const val PERFORMANCE_POINT_COVERED = 8
    }
}
