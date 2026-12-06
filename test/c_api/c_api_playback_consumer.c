#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"

int RunCPlaybackStart(const char* source, lux_handle* player) {
  if (source == NULL || player == NULL) {
    return 1;
  }
  *player = 0;
  lux_player_config config = {
      .struct_size = sizeof(lux_player_config),
      .notify = NULL,
      .user_data = NULL,
      .headless = 1,
  };
  if (lux_player_create(&config, player) != LUX_STATUS_OK || *player == 0) {
    return 1;
  }
  if (lux_settings_set(*player, "buffer.start_threshold_ms",
                       sizeof("buffer.start_threshold_ms") - 1, "100",
                       3) != LUX_STATUS_OK ||
      lux_settings_set(*player, "buffer.rebuffer_threshold_ms",
                       sizeof("buffer.rebuffer_threshold_ms") - 1, "100",
                       3) != LUX_STATUS_OK ||
      lux_player_set_source(*player, source, strlen(source)) != LUX_STATUS_OK ||
      lux_player_set_default_playback_rate(*player, 16.0) != LUX_STATUS_OK ||
      lux_player_play(*player) != LUX_STATUS_OK ||
      lux_player_set_playback_rate(*player, 16.0) != LUX_STATUS_OK) {
    (void)lux_player_destroy(*player);
    *player = 0;
    return 1;
  }
  return 0;
}

int RunCPlaybackPoll(lux_handle player, uint8_t* ended_event,
                     uint8_t* error_event, uint8_t* ended_state,
                     double* duration, double* current_time) {
  if (player == 0 || ended_event == NULL || error_event == NULL ||
      ended_state == NULL || duration == NULL || current_time == NULL) {
    return 1;
  }
  *ended_event = 0;
  *error_event = 0;
  lux_event event = {.struct_size = sizeof(lux_event)};
  uint8_t available = 0;
  for (size_t index = 0; index < 64; ++index) {
    if (lux_player_poll_event(player, &event, &available) != LUX_STATUS_OK) {
      return 1;
    }
    if (available == 0) {
      break;
    }
    if (event.type == LUX_EVENT_ENDED) {
      *ended_event = 1;
    } else if (event.type == LUX_EVENT_ERROR) {
      *error_event = 1;
    }
  }
  return lux_player_get_ended(player, ended_state) == LUX_STATUS_OK &&
                 lux_player_get_duration(player, duration) == LUX_STATUS_OK &&
                 lux_player_get_current_time(player, current_time) ==
                     LUX_STATUS_OK
             ? 0
             : 1;
}

int RunCPlaybackFinish(lux_handle player) {
  return lux_player_destroy(player) != LUX_STATUS_OK;
}
