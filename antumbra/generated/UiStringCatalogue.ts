export type UiStringKey =
  | "ad.countdown"
  | "ad.pod_position"
  | "announce.ad_started"
  | "announce.behind_live_edge"
  | "announce.error"
  | "announce.live_edge"
  | "announce.pause"
  | "announce.play"
  | "announce.seeked"
  | "control.ad_learn_more"
  | "control.fullscreen"
  | "control.go_live"
  | "control.live"
  | "control.mute"
  | "control.pause"
  | "control.pip"
  | "control.play"
  | "control.seek"
  | "control.settings"
  | "control.skip_ad"
  | "control.volume"
  | "error.message"
  | "error.title"
  | "menu.audio"
  | "menu.captions"
  | "menu.captions.off"
  | "menu.literal"
  | "menu.quality"
  | "menu.quality.auto"
  | "menu.speed"
  | "menu.speed.normal"
  | "time.behind_live"
  | "value.live"
  | "value.muted"
  | "value.percent"
  | "value.time_of_total"

export const uiStrings = {
  "ad.countdown": {
    "ar-XB": "[{seconds, plural, one {Skip in # second} other {Skip in # seconds}}]",
    "en": "{seconds, plural, one {Skip in # second} other {Skip in # seconds}}",
    "en-XA": "[{seconds, plural, one {Skíp íñ # séçóñd} other {Skíp íñ # séçóñds}} ~~~]",
    "ru": "{seconds, plural, one {Пропустить через # секунду} few {Пропустить через # секунды} many {Пропустить через # секунд} other {Пропустить через # секунды}}"
  },
  "ad.pod_position": {
    "ar-XB": "[Ad {index} of {count}]",
    "en": "Ad {index} of {count}",
    "en-XA": "[Ád {index} óf {count} ~~~]",
    "ru": "Реклама {index} из {count}"
  },
  "announce.ad_started": {
    "ar-XB": "[Advertisement]",
    "en": "Advertisement",
    "en-XA": "[Ádvértíséméñt ~~~]",
    "ru": "Реклама"
  },
  "announce.behind_live_edge": {
    "ar-XB": "[Behind live]",
    "en": "Behind live",
    "en-XA": "[Béhíñd lívé ~~~]",
    "ru": "Отставание от прямого эфира"
  },
  "announce.error": {
    "ar-XB": "[Playback error {code}]",
    "en": "Playback error {code}",
    "en-XA": "[Pláýbáçk érrór {code} ~~~]",
    "ru": "Ошибка воспроизведения {code}"
  },
  "announce.live_edge": {
    "ar-XB": "[Live]",
    "en": "Live",
    "en-XA": "[Lívé ~~~]",
    "ru": "В прямом эфире"
  },
  "announce.pause": {
    "ar-XB": "[Paused]",
    "en": "Paused",
    "en-XA": "[Páúséd ~~~]",
    "ru": "Пауза"
  },
  "announce.play": {
    "ar-XB": "[Playing]",
    "en": "Playing",
    "en-XA": "[Pláýíñg ~~~]",
    "ru": "Воспроизведение"
  },
  "announce.seeked": {
    "ar-XB": "[Playback position changed to {position_s, plural, one {# second} other {# seconds}}]",
    "en": "Playback position changed to {position_s, plural, one {# second} other {# seconds}}",
    "en-XA": "[Pláýbáçk pósítíóñ çháñgéd tó {position_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]",
    "ru": "Позиция воспроизведения изменена на {position_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}"
  },
  "control.ad_learn_more": {
    "ar-XB": "[Learn more]",
    "en": "Learn more",
    "en-XA": "[Léárñ móré ~~~]",
    "ru": "Подробнее"
  },
  "control.fullscreen": {
    "ar-XB": "[Full screen]",
    "en": "Full screen",
    "en-XA": "[Fúll sçrééñ ~~~]",
    "ru": "На весь экран"
  },
  "control.go_live": {
    "ar-XB": "[Go to live]",
    "en": "Go to live",
    "en-XA": "[Gó tó lívé ~~~]",
    "ru": "Перейти в эфир"
  },
  "control.live": {
    "ar-XB": "[LIVE]",
    "en": "LIVE",
    "en-XA": "[LÍVÉ ~~~]",
    "ru": "В ЭФИРЕ"
  },
  "control.mute": {
    "ar-XB": "[Mute]",
    "en": "Mute",
    "en-XA": "[Múté ~~~]",
    "ru": "Выключить звук"
  },
  "control.pause": {
    "ar-XB": "[Pause]",
    "en": "Pause",
    "en-XA": "[Páúsé ~~~]",
    "ru": "Пауза"
  },
  "control.pip": {
    "ar-XB": "[Picture in picture]",
    "en": "Picture in picture",
    "en-XA": "[Píçtúré íñ píçtúré ~~~]",
    "ru": "Картинка в картинке"
  },
  "control.play": {
    "ar-XB": "[Play]",
    "en": "Play",
    "en-XA": "[Pláý ~~~]",
    "ru": "Воспроизвести"
  },
  "control.seek": {
    "ar-XB": "[Seek]",
    "en": "Seek",
    "en-XA": "[Séék ~~~]",
    "ru": "Перемотка"
  },
  "control.settings": {
    "ar-XB": "[Settings]",
    "en": "Settings",
    "en-XA": "[Séttíñgs ~~~]",
    "ru": "Настройки"
  },
  "control.skip_ad": {
    "ar-XB": "[Skip ad]",
    "en": "Skip ad",
    "en-XA": "[Skíp ád ~~~]",
    "ru": "Пропустить рекламу"
  },
  "control.volume": {
    "ar-XB": "[Volume]",
    "en": "Volume",
    "en-XA": "[Vólúmé ~~~]",
    "ru": "Громкость"
  },
  "error.message": {
    "ar-XB": "[{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}]",
    "en": "{category, select, network {Network error {code}.} decode {Decoder error {code}.} other {Playback stopped. Error {code}.}}",
    "en-XA": "[{category, select, network {Ñétwórk érrór {code}.} decode {Déçódér érrór {code}.} other {Pláýbáçk stóppéd. Érrór {code}.}} ~~~]",
    "ru": "{category, select, network {Ошибка сети {code}.} decode {Ошибка декодирования {code}.} other {Воспроизведение остановлено. Ошибка {code}.}}"
  },
  "error.title": {
    "ar-XB": "[Playback error]",
    "en": "Playback error",
    "en-XA": "[Pláýbáçk érrór ~~~]",
    "ru": "Ошибка воспроизведения"
  },
  "menu.audio": {
    "ar-XB": "[Audio]",
    "en": "Audio",
    "en-XA": "[Áúdíó ~~~]",
    "ru": "Звук"
  },
  "menu.captions": {
    "ar-XB": "[Captions]",
    "en": "Captions",
    "en-XA": "[Çáptíóñs ~~~]",
    "ru": "Субтитры"
  },
  "menu.captions.off": {
    "ar-XB": "[Off]",
    "en": "Off",
    "en-XA": "[Óff ~~~]",
    "ru": "Выкл."
  },
  "menu.literal": {
    "ar-XB": "[{text}]",
    "en": "{text}",
    "en-XA": "[{text} ~~~]",
    "ru": "{text}"
  },
  "menu.quality": {
    "ar-XB": "[Quality]",
    "en": "Quality",
    "en-XA": "[Qúálítý ~~~]",
    "ru": "Качество"
  },
  "menu.quality.auto": {
    "ar-XB": "[Auto]",
    "en": "Auto",
    "en-XA": "[Áútó ~~~]",
    "ru": "Авто"
  },
  "menu.speed": {
    "ar-XB": "[Speed]",
    "en": "Speed",
    "en-XA": "[Spééd ~~~]",
    "ru": "Скорость"
  },
  "menu.speed.normal": {
    "ar-XB": "[Normal]",
    "en": "Normal",
    "en-XA": "[Ñórmál ~~~]",
    "ru": "Обычная"
  },
  "time.behind_live": {
    "ar-XB": "[-{clock}]",
    "en": "-{clock}",
    "en-XA": "[-{clock} ~~~]",
    "ru": "-{clock}"
  },
  "value.live": {
    "ar-XB": "[Live, {behind_s, plural, one {# second} other {# seconds}} behind]",
    "en": "Live, {behind_s, plural, one {# second} other {# seconds}} behind",
    "en-XA": "[Lívé, {behind_s, plural, one {# séçóñd} other {# séçóñds}} béhíñd ~~~]",
    "ru": "Прямой эфир, отставание на {behind_s, plural, one {# секунду} few {# секунды} many {# секунд} other {# секунды}}"
  },
  "value.muted": {
    "ar-XB": "[Muted]",
    "en": "Muted",
    "en-XA": "[Mútéd ~~~]",
    "ru": "Без звука"
  },
  "value.percent": {
    "ar-XB": "[{percent}%]",
    "en": "{percent}%",
    "en-XA": "[{percent}% ~~~]",
    "ru": "{percent}%"
  },
  "value.time_of_total": {
    "ar-XB": "[{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}]",
    "en": "{elapsed_s, plural, one {# second} other {# seconds}} of {total_s, plural, one {# second} other {# seconds}}",
    "en-XA": "[{elapsed_s, plural, one {# séçóñd} other {# séçóñds}} óf {total_s, plural, one {# séçóñd} other {# séçóñds}} ~~~]",
    "ru": "{elapsed_s, plural, one {# секунда} few {# секунды} many {# секунд} other {# секунды}} из {total_s, plural, one {# секунды} few {# секунд} many {# секунд} other {# секунд}}"
  }
} as const

export const uiLocaleDirections = {
  "ar-XB": "rtl",
  "en": "ltr",
  "en-XA": "ltr",
  "ru": "ltr"
} as const
