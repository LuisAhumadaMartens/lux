package org.lux

internal object UiStringCatalogue {
  val localeDirections: Map<String, String> = mapOf("en" to "ltr", "ru" to "ltr", "en-XA" to "ltr", "ar-XB" to "rtl")
  val messages: Map<String, Map<String, String>> = mapOf(
    "ad.countdown" to mapOf("en" to "{seconds, plural, one {Skip in # second} other {Skip in # seconds}}", "ru" to "{seconds, plural, one {Пропустить через # секунду} few {Пропустить через # секунды} many {Пропустить через # секунд} other {Пропустить через # секунды}}", "en-XA" to "[{seconds, plural, one {Skíp íñ # séçóñd} other {Skíp íñ # séçóñds}} ~~~]", "ar-XB" to "[{seconds, plural, one {Skip in # second} other {Skip in # seconds}}]"),
    "ad.pod_position" to mapOf("en" to "Ad {index} of {count}", "ru" to "Реклама {index} из {count}", "en-XA" to "[Ád {index} óf {count} ~~~]", "ar-XB" to "[Ad {index} of {count}]"),
    "announce.ad_started" to mapOf("en" to "Advertisement", "ru" to "Реклама", "en-XA" to "[Ádvértíséméñt ~~~]", "ar-XB" to "[Advertisement]"),
    "announce.behind_live_edge" to mapOf("en" to "Behind live", "ru" to "Отставание от прямого эфира", "en-XA" to "[Béhíñd lívé ~~~]", "ar-XB" to "[Behind live]"),
    "announce.error" to mapOf("en" to "Playback error {code}", "ru" to "Ошибка воспроизведения {code}", "en-XA" to "[Pláýbáçk érrór {code} ~~~]", "ar-XB" to "[Playback error {code}]"),
    "announce.live_edge" to mapOf("en" to "Live", "ru" to "В прямом эфире", "en-XA" to "[Lívé ~~~]", "ar-XB" to "[Live]"),
    "announce.pause" to mapOf("en" to "Paused", "ru" to "Пауза", "en-XA" to "[Páúséd ~~~]", "ar-XB" to "[Paused]"),
    "announce.play" to mapOf("en" to "Playing", "ru" to "Воспроизведение", "en-XA" to "[Pláýíñg ~~~]", "ar-XB" to "[Playing]"),
    "announce.seeked" to mapOf("en" to "Playback position changed to {position_s, plural, one {# second} other {# seconds}}", "ru" to "Позиция воспроизведения изменена на {position_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}", "en-XA" to "[Pláýbáçk pósítíóñ çháñgéd tó {position_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]", "ar-XB" to "[Playback position changed to {position_s, plural, one {# second} other {# seconds}}]"),
    "control.ad_learn_more" to mapOf("en" to "Learn more", "ru" to "Подробнее", "en-XA" to "[Léárñ móré ~~~]", "ar-XB" to "[Learn more]"),
    "control.fullscreen" to mapOf("en" to "Full screen", "ru" to "На весь экран", "en-XA" to "[Fúll sçrééñ ~~~]", "ar-XB" to "[Full screen]"),
    "control.go_live" to mapOf("en" to "Go to live", "ru" to "Перейти в эфир", "en-XA" to "[Gó tó lívé ~~~]", "ar-XB" to "[Go to live]"),
    "control.live" to mapOf("en" to "LIVE", "ru" to "В ЭФИРЕ", "en-XA" to "[LÍVÉ ~~~]", "ar-XB" to "[LIVE]"),
    "control.mute" to mapOf("en" to "Mute", "ru" to "Выключить звук", "en-XA" to "[Múté ~~~]", "ar-XB" to "[Mute]"),
    "control.pause" to mapOf("en" to "Pause", "ru" to "Пауза", "en-XA" to "[Páúsé ~~~]", "ar-XB" to "[Pause]"),
    "control.pip" to mapOf("en" to "Picture in picture", "ru" to "Картинка в картинке", "en-XA" to "[Píçtúré íñ píçtúré ~~~]", "ar-XB" to "[Picture in picture]"),
    "control.play" to mapOf("en" to "Play", "ru" to "Воспроизвести", "en-XA" to "[Pláý ~~~]", "ar-XB" to "[Play]"),
    "control.seek" to mapOf("en" to "Seek", "ru" to "Перемотка", "en-XA" to "[Séék ~~~]", "ar-XB" to "[Seek]"),
    "control.settings" to mapOf("en" to "Settings", "ru" to "Настройки", "en-XA" to "[Séttíñgs ~~~]", "ar-XB" to "[Settings]"),
    "control.skip_ad" to mapOf("en" to "Skip ad", "ru" to "Пропустить рекламу", "en-XA" to "[Skíp ád ~~~]", "ar-XB" to "[Skip ad]"),
    "control.volume" to mapOf("en" to "Volume", "ru" to "Громкость", "en-XA" to "[Vólúmé ~~~]", "ar-XB" to "[Volume]"),
    "error.message" to mapOf("en" to "{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}", "ru" to "{category, select, network {Ошибка сети {code}.} decode {Ошибка декодирования {code}.} other {Воспроизведение остановлено. Ошибка {code}.}}", "en-XA" to "[{category, select, network {Ñétwórk érrór {code}.} decode {Déçódér érrór {code}.} other {Pláýbáçk stóppéd. Érrór {code}.}} ~~~]", "ar-XB" to "[{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}]"),
    "error.title" to mapOf("en" to "Playback error", "ru" to "Ошибка воспроизведения", "en-XA" to "[Pláýbáçk érrór ~~~]", "ar-XB" to "[Playback error]"),
    "menu.audio" to mapOf("en" to "Audio", "ru" to "Звук", "en-XA" to "[Áúdíó ~~~]", "ar-XB" to "[Audio]"),
    "menu.captions" to mapOf("en" to "Captions", "ru" to "Субтитры", "en-XA" to "[Çáptíóñs ~~~]", "ar-XB" to "[Captions]"),
    "menu.captions.off" to mapOf("en" to "Off", "ru" to "Выкл.", "en-XA" to "[Óff ~~~]", "ar-XB" to "[Off]"),
    "menu.literal" to mapOf("en" to "{text}", "ru" to "{text}", "en-XA" to "[{text} ~~~]", "ar-XB" to "[{text}]"),
    "menu.quality" to mapOf("en" to "Quality", "ru" to "Качество", "en-XA" to "[Qúálítý ~~~]", "ar-XB" to "[Quality]"),
    "menu.quality.auto" to mapOf("en" to "Auto", "ru" to "Авто", "en-XA" to "[Áútó ~~~]", "ar-XB" to "[Auto]"),
    "menu.speed" to mapOf("en" to "Speed", "ru" to "Скорость", "en-XA" to "[Spééd ~~~]", "ar-XB" to "[Speed]"),
    "menu.speed.normal" to mapOf("en" to "Normal", "ru" to "Обычная", "en-XA" to "[Ñórmál ~~~]", "ar-XB" to "[Normal]"),
    "time.behind_live" to mapOf("en" to "-{clock}", "ru" to "-{clock}", "en-XA" to "[-{clock} ~~~]", "ar-XB" to "[-{clock}]"),
    "value.live" to mapOf("en" to "Live, {behind_s, plural, one {# second} other {# seconds}} behind", "ru" to "Прямой эфир, отставание на {behind_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}", "en-XA" to "[Lívé, {behind_s, plural, one {# séçóñd} other {# séçóñds}} béhíñd ~~~]", "ar-XB" to "[Live, {behind_s, plural, one {# second} other {# seconds}} behind]"),
    "value.muted" to mapOf("en" to "Muted", "ru" to "Без звука", "en-XA" to "[Mútéd ~~~]", "ar-XB" to "[Muted]"),
    "value.percent" to mapOf("en" to "{percent}%", "ru" to "{percent}%", "en-XA" to "[{percent}% ~~~]", "ar-XB" to "[{percent}%]"),
    "value.time_of_total" to mapOf("en" to "{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}", "ru" to "{elapsed_s, plural, one {# секунда} few {# секунды} many {# секунд} other {# секунды}} из {total_s, plural, one {# секунды} few {# секунд} many {# секунд} other {# секунд}}", "en-XA" to "[{elapsed_s, plural, one {# séçóñd} other {# séçóñds}} óf {total_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]", "ar-XB" to "[{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}]")
  )
}
