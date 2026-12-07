#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

_Static_assert(LUX_UI_SECTION_COUNT == LUX_UI_SECTION_MODES + 1,
               "one slot per section");
_Static_assert(sizeof(lux_ui_intent) == 24, "intent layout");
_Static_assert(offsetof(lux_ui_intent, value) == 16, "intent layout");
_Static_assert(sizeof(lux_ui_frame) == 16 + 8 * LUX_UI_SECTION_COUNT,
               "frame layout");
_Static_assert(sizeof(lux_ui_effect) == 24, "effect layout");
_Static_assert(sizeof(lux_ui_config) == 12, "config layout");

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
  for (uint32_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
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
  if (lux_ui_destroy(ui) != LUX_STATUS_OK ||
      lux_ui_take_frame(ui, &frame) != LUX_STATUS_INVALID_HANDLE) {
    return 15;
  }
  return 0;
}
