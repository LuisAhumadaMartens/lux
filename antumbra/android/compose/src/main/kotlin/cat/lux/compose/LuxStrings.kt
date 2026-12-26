package cat.lux.compose

import android.content.res.Resources
import android.icu.text.MessageFormat
import cat.lux.core.LuxUiText
import java.util.Locale

internal class LuxStrings(private val resources: Resources) {
    private val locale: Locale =
        resources.configuration.locales
            .getFirstMatch(arrayOf("en", "ru"))
            ?.takeIf { it.language == "ru" } ?: Locale.ENGLISH

    private val drawables: Map<String, Int> = readDrawables()

    fun has(key: String): Boolean = key in IDS

    fun text(key: String, args: Map<String, Any> = emptyMap()): String {
        val id = IDS[key] ?: return key
        val pattern = resources.getString(id)
        val prepared =
            args.mapValues { (name, value) ->
                if (value is Number && !pattern.contains("{$name, plural")) whole(value) else value
            }
        return MessageFormat(pattern, locale).format(prepared as Any)
    }

    fun text(message: LuxUiText): String = text(message.key, message.args)

    fun icon(token: String): Int? = drawables[token]

    private fun whole(value: Number): String {
        val number = value.toDouble()
        return if (number == Math.rint(number)) number.toLong().toString() else number.toString()
    }

    private fun readDrawables(): Map<String, Int> {
        val tokens = resources.getStringArray(R.array.lux_icon_tokens)
        val icons = resources.obtainTypedArray(R.array.lux_icon_drawables)
        try {
            return tokens.indices.associate { tokens[it] to icons.getResourceId(it, 0) }
        } finally {
            icons.recycle()
        }
    }

    private companion object {
        private val IDS: Map<String, Int> =
            mapOf(
                "ad.countdown" to R.string.ad_countdown,
                "ad.pod_position" to R.string.ad_pod_position,
                "announce.ad_started" to R.string.announce_ad_started,
                "announce.behind_live_edge" to R.string.announce_behind_live_edge,
                "announce.error" to R.string.announce_error,
                "announce.live_edge" to R.string.announce_live_edge,
                "announce.pause" to R.string.announce_pause,
                "announce.play" to R.string.announce_play,
                "announce.seeked" to R.string.announce_seeked,
                "control.ad_learn_more" to R.string.control_ad_learn_more,
                "control.fullscreen" to R.string.control_fullscreen,
                "control.go_live" to R.string.control_go_live,
                "control.live" to R.string.control_live,
                "control.mute" to R.string.control_mute,
                "control.pause" to R.string.control_pause,
                "control.pip" to R.string.control_pip,
                "control.play" to R.string.control_play,
                "control.seek" to R.string.control_seek,
                "control.settings" to R.string.control_settings,
                "control.skip_ad" to R.string.control_skip_ad,
                "control.volume" to R.string.control_volume,
                "error.message" to R.string.error_message,
                "error.title" to R.string.error_title,
                "menu.audio" to R.string.menu_audio,
                "menu.captions" to R.string.menu_captions,
                "menu.captions.off" to R.string.menu_captions_off,
                "menu.literal" to R.string.menu_literal,
                "menu.quality" to R.string.menu_quality,
                "menu.quality.auto" to R.string.menu_quality_auto,
                "menu.speed" to R.string.menu_speed,
                "menu.speed.normal" to R.string.menu_speed_normal,
                "time.behind_live" to R.string.time_behind_live,
                "value.live" to R.string.value_live,
                "value.muted" to R.string.value_muted,
                "value.percent" to R.string.value_percent,
                "value.time_of_total" to R.string.value_time_of_total,
            )
    }
}

internal fun formatClock(micros: Long): String {
    val whole = micros.coerceAtLeast(0L) / MICROS_PER_SECOND
    val hours = whole / SECONDS_PER_HOUR
    val minutes = whole % SECONDS_PER_HOUR / SECONDS_PER_MINUTE
    val seconds = whole % SECONDS_PER_MINUTE
    return if (hours > 0) {
        String.format(Locale.ROOT, "%d:%02d:%02d", hours, minutes, seconds)
    } else {
        String.format(Locale.ROOT, "%d:%02d", minutes, seconds)
    }
}

private const val MICROS_PER_SECOND = 1_000_000L
private const val SECONDS_PER_MINUTE = 60L
private const val SECONDS_PER_HOUR = 3600L
