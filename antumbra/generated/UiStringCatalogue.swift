public enum UiStringCatalogue {
  public static let localeDirections: [String: String] = ["en": "ltr", "ru": "ltr", "en-XA": "ltr", "ar-XB": "rtl"]
  public static let messages: [String: [String: String]] = [
    "ad.countdown": ["en": "{seconds, plural, one {Skip in # second} other {Skip in # seconds}}", "ru": "{seconds, plural, one {Пропустить через # секунду} few {Пропустить через # секунды} many {Пропустить через # секунд} other {Пропустить через # секунды}}", "en-XA": "[{seconds, plural, one {Skíp íñ # séçóñd} other {Skíp íñ # séçóñds}} ~~~]", "ar-XB": "[{seconds, plural, one {Skip in # second} other {Skip in # seconds}}]"],
    "ad.pod_position": ["en": "Ad {index} of {count}", "ru": "Реклама {index} из {count}", "en-XA": "[Ád {index} óf {count} ~~~]", "ar-XB": "[Ad {index} of {count}]"],
    "announce.ad_started": ["en": "Advertisement", "ru": "Реклама", "en-XA": "[Ádvértíséméñt ~~~]", "ar-XB": "[Advertisement]"],
    "announce.error": ["en": "Playback error {code}", "ru": "Ошибка воспроизведения {code}", "en-XA": "[Pláýbáçk érrór {code} ~~~]", "ar-XB": "[Playback error {code}]"],
    "announce.pause": ["en": "Paused", "ru": "Пауза", "en-XA": "[Páúséd ~~~]", "ar-XB": "[Paused]"],
    "announce.play": ["en": "Playing", "ru": "Воспроизведение", "en-XA": "[Pláýíñg ~~~]", "ar-XB": "[Playing]"],
    "announce.seeked": ["en": "Playback position changed to {position_s, plural, one {# second} other {# seconds}}", "ru": "Позиция воспроизведения изменена на {position_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}", "en-XA": "[Pláýbáçk pósítíóñ çháñgéd tó {position_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]", "ar-XB": "[Playback position changed to {position_s, plural, one {# second} other {# seconds}}]"],
    "control.fullscreen": ["en": "Full screen", "ru": "На весь экран", "en-XA": "[Fúll sçrééñ ~~~]", "ar-XB": "[Full screen]"],
    "control.mute": ["en": "Mute", "ru": "Выключить звук", "en-XA": "[Múté ~~~]", "ar-XB": "[Mute]"],
    "control.pause": ["en": "Pause", "ru": "Пауза", "en-XA": "[Páúsé ~~~]", "ar-XB": "[Pause]"],
    "control.play": ["en": "Play", "ru": "Воспроизвести", "en-XA": "[Pláý ~~~]", "ar-XB": "[Play]"],
    "control.seek": ["en": "Seek", "ru": "Перемотка", "en-XA": "[Séék ~~~]", "ar-XB": "[Seek]"],
    "control.settings": ["en": "Settings", "ru": "Настройки", "en-XA": "[Séttíñgs ~~~]", "ar-XB": "[Settings]"],
    "control.skip_ad": ["en": "Skip ad", "ru": "Пропустить рекламу", "en-XA": "[Skíp ád ~~~]", "ar-XB": "[Skip ad]"],
    "control.volume": ["en": "Volume", "ru": "Громкость", "en-XA": "[Vólúmé ~~~]", "ar-XB": "[Volume]"],
    "error.message": ["en": "{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}", "ru": "{category, select, network {Ошибка сети {code}.} decode {Ошибка декодирования {code}.} other {Воспроизведение остановлено. Ошибка {code}.}}", "en-XA": "[{category, select, network {Ñétwórk érrór {code}.} decode {Déçódér érrór {code}.} other {Pláýbáçk stóppéd. Érrór {code}.}} ~~~]", "ar-XB": "[{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}]"],
    "error.title": ["en": "Playback error", "ru": "Ошибка воспроизведения", "en-XA": "[Pláýbáçk érrór ~~~]", "ar-XB": "[Playback error]"],
    "menu.audio": ["en": "Audio", "ru": "Звук", "en-XA": "[Áúdíó ~~~]", "ar-XB": "[Audio]"],
    "menu.literal": ["en": "{text}", "ru": "{text}", "en-XA": "[{text} ~~~]", "ar-XB": "[{text}]"],
    "menu.quality": ["en": "Quality", "ru": "Качество", "en-XA": "[Qúálítý ~~~]", "ar-XB": "[Quality]"],
    "menu.quality.auto": ["en": "Auto", "ru": "Авто", "en-XA": "[Áútó ~~~]", "ar-XB": "[Auto]"],
    "time.live": ["en": "LIVE", "ru": "В ЭФИРЕ", "en-XA": "[LÍVÉ ~~~]", "ar-XB": "[LIVE]"],
    "value.live": ["en": "Live, {behind_s, plural, one {# second} other {# seconds}} behind", "ru": "Прямой эфир, отставание на {behind_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}", "en-XA": "[Lívé, {behind_s, plural, one {# séçóñd} other {# séçóñds}} béhíñd ~~~]", "ar-XB": "[Live, {behind_s, plural, one {# second} other {# seconds}} behind]"],
    "value.muted": ["en": "Muted", "ru": "Без звука", "en-XA": "[Mútéd ~~~]", "ar-XB": "[Muted]"],
    "value.percent": ["en": "{percent}%", "ru": "{percent}%", "en-XA": "[{percent}% ~~~]", "ar-XB": "[{percent}%]"],
    "value.time_of_total": ["en": "{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}", "ru": "{elapsed_s, plural, one {# секунда} few {# секунды} many {# секунд} other {# секунды}} из {total_s, plural, one {# секунды} few {# секунд} many {# секунд} other {# секунд}}", "en-XA": "[{elapsed_s, plural, one {# séçóñd} other {# séçóñds}} óf {total_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]", "ar-XB": "[{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}]"]
  ]
}
