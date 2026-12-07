#include <cstddef>
#include <cstdint>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"

namespace umbra::c_api::internal {

void ReleasePlayerUi(lux_handle player) { static_cast<void>(player); }

}

extern "C" {

lux_status lux_ui_create(lux_handle player, const lux_ui_config* config,
                         lux_ui_handle* ui) {
  static_cast<void>(player);
  static_cast<void>(config);
  if (ui != nullptr) {
    *ui = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_destroy(lux_ui_handle ui) {
  static_cast<void>(ui);
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_dispatch(lux_ui_handle ui, const lux_ui_intent* intent) {
  static_cast<void>(ui);
  static_cast<void>(intent);
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_dispatch_key(lux_ui_handle ui, const char* key,
                               size_t key_size, uint8_t* handled) {
  static_cast<void>(ui);
  static_cast<void>(key);
  static_cast<void>(key_size);
  if (handled != nullptr) {
    *handled = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_notify_presentation(lux_ui_handle ui, uint32_t presentation) {
  static_cast<void>(ui);
  static_cast<void>(presentation);
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame) {
  static_cast<void>(ui);
  static_cast<void>(frame);
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json,
                               size_t* json_size) {
  static_cast<void>(ui);
  static_cast<void>(section);
  static_cast<void>(json);
  if (json_size != nullptr) {
    *json_size = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_poll_effect(lux_ui_handle ui, lux_ui_effect* effect,
                              char* text, size_t* text_size,
                              uint8_t* available) {
  static_cast<void>(ui);
  static_cast<void>(effect);
  static_cast<void>(text);
  if (text_size != nullptr) {
    *text_size = 0;
  }
  if (available != nullptr) {
    *available = 0;
  }
  return LUX_STATUS_UNSUPPORTED;
}

lux_status lux_ui_get_time(lux_ui_handle ui, int64_t* now_us) {
  static_cast<void>(ui);
  static_cast<void>(now_us);
  return LUX_STATUS_UNSUPPORTED;
}
}
