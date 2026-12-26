#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

_Static_assert(LUX_UI_VIEW_MODEL_SECTION_COUNT == LUX_UI_SECTION_MODES + 1,
               "one slot per view model section");
_Static_assert(LUX_UI_SECTION_COUNT == LUX_UI_SECTION_ANIMATION + 1,
               "one slot per section");
_Static_assert(LUX_UI_SECTION_ANIMATION == LUX_UI_SECTION_THEME_FONTS + 1,
               "the animation section follows the theme fonts section");
_Static_assert(LUX_UI_SECTION_SIZE == LUX_UI_SECTION_PROGRESS + 1,
               "the size section follows the progress section");
_Static_assert(sizeof(lux_ui_intent) == 24, "intent layout");
_Static_assert(offsetof(lux_ui_intent, value) == 16, "intent layout");
_Static_assert(sizeof(lux_ui_frame) == 16 + 8 * LUX_UI_SECTION_COUNT,
               "frame layout");
_Static_assert(sizeof(lux_ui_effect) == 24, "effect layout");
_Static_assert(sizeof(lux_ui_config) == 16, "config layout");
_Static_assert(offsetof(lux_theme_registration, bundle) == 8,
               "theme registration layout");
_Static_assert(sizeof(lux_theme_registration) ==
                   8 + 2 * sizeof(void*) + 2 * sizeof(size_t),
               "theme registration layout");

static int ReadSection(lux_ui_handle ui, uint32_t section, char** text,
                       size_t* size) {
  *size = 0;
  if (lux_ui_read_section(ui, section, NULL, size) !=
          LUX_STATUS_BUFFER_TOO_SMALL ||
      *size == 0) {
    return 1;
  }
  *text = (char*)malloc(*size);
  if (*text == NULL) {
    return 1;
  }
  size_t capacity = *size;
  if (lux_ui_read_section(ui, section, *text, &capacity) != LUX_STATUS_OK ||
      capacity != *size) {
    free(*text);
    *text = NULL;
    return 1;
  }
  return 0;
}

static int Contains(const char* text, size_t size, const char* needle) {
  const size_t length = strlen(needle);
  for (size_t offset = 0; offset + length <= size; ++offset) {
    if (memcmp(text + offset, needle, length) == 0) {
      return 1;
    }
  }
  return 0;
}

int RunCUiConsumer(lux_handle player) {
  lux_ui_config config = {
      .struct_size = sizeof(config),
      .layout = LUX_UI_LAYOUT_MOBILE,
      .right_to_left = 0,
      .draws_theme_layout = 0,
  };
  lux_ui_handle ui = 0;
  if (lux_ui_create(player, &config, &ui) != LUX_STATUS_OK || ui == 0) {
    return 1;
  }

  lux_ui_frame frame = {.struct_size = sizeof(frame)};
  if (lux_ui_take_frame(ui, &frame) != LUX_STATUS_OK ||
      frame.changed_sections != (1u << LUX_UI_SECTION_COUNT) - 1u) {
    return 2;
  }
  for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
       ++section) {
    char* text = NULL;
    size_t size = 0;
    if (ReadSection(ui, section, &text, &size) != 0) {
      return 3;
    }
    const int object = text[0] == '{' && text[size - 1] == '}';
    const int versioned = Contains(text, size, "{\"version\":");
    free(text);
    if (!object || !versioned) {
      return 4;
    }
  }

  char* modes = NULL;
  size_t modes_size = 0;
  if (ReadSection(ui, LUX_UI_SECTION_MODES, &modes, &modes_size) != 0) {
    return 5;
  }
  const int mobile = Contains(modes, modes_size, "\"layout\":\"mobile\"");
  free(modes);
  if (!mobile) {
    return 6;
  }

  lux_ui_intent intent = {
      .struct_size = sizeof(intent),
      .kind = LUX_UI_INTENT_TOGGLE_FULLSCREEN,
      .argument = 0,
      .reserved = 0,
      .value = 0.0,
  };
  if (lux_ui_dispatch(ui, &intent) != LUX_STATUS_OK) {
    return 7;
  }
  lux_ui_effect effect = {.struct_size = sizeof(effect)};
  size_t text_size = 0;
  uint8_t available = 0;
  if (lux_ui_poll_effect(ui, &effect, NULL, &text_size, &available) !=
          LUX_STATUS_OK ||
      available != 1 || effect.kind != LUX_UI_EFFECT_REQUEST_PRESENTATION ||
      effect.presentation != LUX_UI_PRESENTATION_FULLSCREEN || text_size != 0) {
    return 8;
  }
  if (lux_ui_notify_presentation(ui, effect.presentation) != LUX_STATUS_OK ||
      lux_ui_take_frame(ui, &frame) != LUX_STATUS_OK ||
      (frame.changed_sections & (1u << LUX_UI_SECTION_MODES)) == 0) {
    return 9;
  }
  if (ReadSection(ui, LUX_UI_SECTION_MODES, &modes, &modes_size) != 0) {
    return 10;
  }
  const int fullscreen =
      Contains(modes, modes_size, "\"presentation\":\"fullscreen\"");
  free(modes);
  if (!fullscreen) {
    return 11;
  }

  uint8_t handled = 0;
  if (lux_ui_dispatch_key(ui, "m", 1, &handled) != LUX_STATUS_OK ||
      handled != 1) {
    return 12;
  }
  uint8_t muted = 0;
  if (lux_player_get_muted(player, &muted) != LUX_STATUS_OK || muted != 1) {
    return 13;
  }
  int64_t now_us = 0;
  if (lux_ui_get_time(ui, &now_us) != LUX_STATUS_OK || now_us < frame.now_us) {
    return 14;
  }
  uint32_t control_id = 0;
  if (lux_ui_register_control(ui, "share", 5, "control.share", 13, NULL, 0,
                              LUX_UI_SLOT_TRAILING,
                              &control_id) != LUX_STATUS_OK ||
      control_id < 64 ||
      lux_ui_update_control(ui, "share", 5, LUX_UI_TRISTATE_UNCHANGED,
                            LUX_UI_TRISTATE_ON,
                            LUX_UI_TRISTATE_OFF) != LUX_STATUS_OK) {
    return 16;
  }
  intent.kind = LUX_UI_INTENT_ACTIVATE_CUSTOM;
  intent.argument = (int32_t)control_id;
  char name[8] = {0};
  text_size = sizeof(name);
  available = 0;
  if (lux_ui_dispatch(ui, &intent) != LUX_STATUS_OK ||
      lux_ui_poll_effect(ui, &effect, name, &text_size, &available) !=
          LUX_STATUS_OK ||
      available != 1 || effect.kind != LUX_UI_EFFECT_CUSTOM_ACTION ||
      text_size != 5 || memcmp(name, "share", 5) != 0) {
    return 17;
  }
  lux_ui_ad_event ad_event;
  memset(&ad_event, 0, sizeof(ad_event));
  ad_event.struct_size = sizeof(ad_event);
  ad_event.type = LUX_UI_AD_EVENT_BREAK_END;
  if (lux_ui_report_ad_event(ui, &ad_event) != LUX_STATUS_OK) {
    return 24;
  }
  if (lux_ui_report_presentation_available(
          ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE, 1) != LUX_STATUS_OK ||
      lux_ui_report_presentation_available(ui, LUX_UI_PRESENTATION_FULLSCREEN,
                                           0) != LUX_STATUS_OK ||
      lux_ui_report_presentation_available(ui, LUX_UI_PRESENTATION_INLINE, 1) !=
          LUX_STATUS_INVALID_ARGUMENT) {
    return 26;
  }
  if (lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3) != LUX_STATUS_OK ||
      lux_ui_report_gamut(ui, LUX_UI_GAMUT_REC2020 + 1) !=
          LUX_STATUS_INVALID_ARGUMENT) {
    return 18;
  }
  const lux_ui_contexts contexts = {
      .struct_size = sizeof(contexts),
      .scheme = LUX_UI_SCHEME_LIGHT,
      .contrast = LUX_UI_CONTRAST_HIGH,
      .density = LUX_UI_DENSITY_PHONE,
      .motion = LUX_UI_MOTION_REDUCED,
      .dynamic_range = LUX_UI_DYNAMIC_RANGE_SDR,
  };
  if (lux_ui_report_contexts(ui, &contexts) != LUX_STATUS_OK) {
    return 21;
  }
  const uint32_t palette_bit = 1u << LUX_UI_SECTION_THEME_PALETTE;
  char* palette = NULL;
  size_t palette_size = 0;
  if (lux_ui_take_frame(ui, &frame) != LUX_STATUS_OK ||
      (frame.changed_sections & palette_bit) == 0 ||
      ReadSection(ui, LUX_UI_SECTION_THEME_PALETTE, &palette, &palette_size) !=
          0) {
    return 19;
  }
  const int themed =
      Contains(palette, palette_size, "\"theme\":\"cat.lux.theme.classic\"") &&
      Contains(palette, palette_size, "\"palette\":\"display-p3\"");
  free(palette);
  if (!themed) {
    return 20;
  }
  static const char kThemeKey[] = "ui.theme.id";
  static const char kEdge[] = "cat.lux.theme.edge";
  if (lux_settings_set_app(player, kThemeKey, sizeof(kThemeKey) - 1, kEdge,
                           sizeof(kEdge) - 1) != LUX_STATUS_OK ||
      lux_ui_take_frame(ui, &frame) != LUX_STATUS_OK ||
      (frame.changed_sections & palette_bit) == 0 ||
      ReadSection(ui, LUX_UI_SECTION_THEME_PALETTE, &palette, &palette_size) !=
          0) {
    return 22;
  }
  const int switched =
      Contains(palette, palette_size, "\"theme\":\"cat.lux.theme.edge\"");
  free(palette);
  if (!switched) {
    return 23;
  }
  char report[256];
  size_t report_size = sizeof(report);
  if (lux_theme_read_report(player, report, &report_size) != LUX_STATUS_OK ||
      !Contains(report, report_size, "\"operation\":\"selection\"") ||
      !Contains(report, report_size, "\"applied\":true")) {
    return 24;
  }
  const lux_theme_registration registration = {
      .struct_size = sizeof(registration),
      .flags = LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE,
      .bundle = NULL,
      .bundle_size = 0,
      .expected_digest = NULL,
      .expected_digest_size = 0,
  };
  uint8_t registered = 1;
  if (lux_theme_register(player, &registration, &registered) !=
          LUX_STATUS_INVALID_ARGUMENT ||
      registered != 0) {
    return 25;
  }
  if (lux_ui_destroy(ui) != LUX_STATUS_OK ||
      lux_ui_take_frame(ui, &frame) != LUX_STATUS_INVALID_HANDLE) {
    return 15;
  }
  return 0;
}
