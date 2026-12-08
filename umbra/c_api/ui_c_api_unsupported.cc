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
}
