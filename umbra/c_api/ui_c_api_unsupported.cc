#include <cstddef>
#include <cstdint>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"

namespace umbra::c_api::internal {

void ReleasePlayerUi([[maybe_unused]] lux_handle player) {}

void ReleasePlayerCaptions([[maybe_unused]] lux_handle player) {}

}

extern "C" {

lux_status lux_ui_create([[maybe_unused]] lux_handle player,
                         [[maybe_unused]] const lux_ui_config* config,
                         lux_ui_handle* ui) {
  if (ui != nullptr) {
    *ui = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_destroy([[maybe_unused]] lux_ui_handle ui) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_dispatch([[maybe_unused]] lux_ui_handle ui,
                           [[maybe_unused]] const lux_ui_intent* intent) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_dispatch_key([[maybe_unused]] lux_ui_handle ui,
                               [[maybe_unused]] const char* key,
                               [[maybe_unused]] size_t key_size,
                               uint8_t* handled) {
  if (handled != nullptr) {
    *handled = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_notify_presentation([[maybe_unused]] lux_ui_handle ui,
                                      [[maybe_unused]] uint32_t presentation) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_report_contexts(
    [[maybe_unused]] lux_ui_handle ui,
    [[maybe_unused]] const lux_ui_contexts* contexts) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_report_presentation_available(
    [[maybe_unused]] lux_ui_handle ui, [[maybe_unused]] uint32_t presentation,
    [[maybe_unused]] uint32_t available) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_report_gamut([[maybe_unused]] lux_ui_handle ui,
                               [[maybe_unused]] uint32_t gamut) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_report_ad_event(
    [[maybe_unused]] lux_ui_handle ui,
    [[maybe_unused]] const lux_ui_ad_event* event) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_take_frame([[maybe_unused]] lux_ui_handle ui,
                             [[maybe_unused]] lux_ui_frame* frame) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_read_section([[maybe_unused]] lux_ui_handle ui,
                               [[maybe_unused]] uint32_t section,
                               [[maybe_unused]] char* json, size_t* json_size) {
  if (json_size != nullptr) {
    *json_size = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_poll_effect([[maybe_unused]] lux_ui_handle ui,
                              [[maybe_unused]] lux_ui_effect* effect,
                              [[maybe_unused]] char* text, size_t* text_size,
                              uint8_t* available) {
  if (text_size != nullptr) {
    *text_size = 0;
  }
  if (available != nullptr) {
    *available = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_get_time([[maybe_unused]] lux_ui_handle ui,
                           [[maybe_unused]] int64_t* now_us) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_register_control([[maybe_unused]] lux_ui_handle ui,
                                   [[maybe_unused]] const char* name,
                                   [[maybe_unused]] size_t name_size,
                                   [[maybe_unused]] const char* label_key,
                                   [[maybe_unused]] size_t label_key_size,
                                   [[maybe_unused]] const char* icon_token,
                                   [[maybe_unused]] size_t icon_token_size,
                                   [[maybe_unused]] uint32_t slot,
                                   uint32_t* control_id) {
  if (control_id != nullptr) {
    *control_id = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_update_control([[maybe_unused]] lux_ui_handle ui,
                                 [[maybe_unused]] const char* name,
                                 [[maybe_unused]] size_t name_size,
                                 [[maybe_unused]] uint32_t visible,
                                 [[maybe_unused]] uint32_t enabled,
                                 [[maybe_unused]] uint32_t pressed) {
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_player_take_caption_frame([[maybe_unused]] lux_handle player,
                                         lux_caption_frame* frame) {
  if (frame != nullptr && frame->struct_size >= sizeof(lux_caption_frame)) {
    frame->changed = 0;
    frame->version = 0;
    frame->showing = 0;
    frame->cue_count = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_player_read_caption_frame([[maybe_unused]] lux_handle player,
                                         [[maybe_unused]] char* json,
                                         size_t* json_size) {
  if (json_size != nullptr) {
    *json_size = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_theme_register(
    [[maybe_unused]] lux_handle player,
    [[maybe_unused]] const lux_theme_registration* registration,
    uint8_t* registered) {
  if (registered != nullptr) {
    *registered = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_theme_read_report([[maybe_unused]] lux_handle player,
                                 [[maybe_unused]] char* json,
                                 size_t* json_size) {
  if (json_size != nullptr) {
    *json_size = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}
}
