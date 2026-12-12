#include <stddef.h>
#include <stdint.h>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/error_codes.h"

_Static_assert(LUX_ERROR_NETWORK_TIMEOUT == 1001U, "C catalogue code");
_Static_assert(LUX_ERROR_PLAYER_INTERNAL == 8003U, "C catalogue code");

static uint32_t notification_count;
static lux_handle player_handle;

static void Notify(void* user_data) {
  uint32_t* count = (uint32_t*)user_data;
  ++*count;
}

int RunCLegacyConfig(void) {
  struct legacy_config {
    uint32_t struct_size;
    void (*notify)(void* user_data);
    void* user_data;
  };
  _Static_assert(
      sizeof(struct legacy_config) == offsetof(lux_player_config, headless),
      "legacy config size");
  struct legacy_config config = {.struct_size = sizeof(config)};
  lux_handle player = 0;
  if (lux_player_create((const lux_player_config*)&config, &player) !=
          LUX_STATUS_OK ||
      player == 0) {
    return 1;
  }
  return lux_player_destroy(player) != LUX_STATUS_OK;
}

int RunCConsumerBegin(void) {
  lux_version_info info = {
      .struct_size = sizeof(lux_version_info),
      .requested_version = LUX_C_API_VERSION,
      .supported_version = 0,
  };
  if (lux_c_api_version() != LUX_C_API_VERSION ||
      lux_negotiate_version(&info) != LUX_STATUS_OK ||
      info.supported_version != LUX_C_API_VERSION) {
    return 1;
  }
  info.struct_size = sizeof(info) - 1;
  if (lux_negotiate_version(&info) != LUX_STATUS_INVALID_ARGUMENT) {
    return 1;
  }
  info.struct_size = sizeof(info);
  info.requested_version = LUX_C_API_VERSION + 1;
  if (lux_negotiate_version(&info) != LUX_STATUS_UNSUPPORTED ||
      info.supported_version != LUX_C_API_VERSION) {
    return 1;
  }

  lux_player_config config = {
      .struct_size = sizeof(lux_player_config),
      .notify = Notify,
      .user_data = &notification_count,
  };
  player_handle = 0;
  config.struct_size = offsetof(lux_player_config, headless) - 1;
  if (lux_player_create(&config, &player_handle) !=
          LUX_STATUS_INVALID_ARGUMENT ||
      player_handle != 0) {
    return 1;
  }
  config.struct_size = sizeof(config);
  if (lux_player_create(&config, &player_handle) != LUX_STATUS_OK ||
      player_handle == 0) {
    return 1;
  }

  const char source[] = "fake://media";
  if (lux_player_set_source(player_handle, source, sizeof(source) - 1) !=
          LUX_STATUS_OK ||
      lux_player_load(player_handle) != LUX_STATUS_OK ||
      lux_player_play(player_handle) != LUX_STATUS_OK ||
      lux_player_set_current_time(player_handle, 1.25) != LUX_STATUS_OK) {
    return 1;
  }

  lux_track_handle track_handle = 0;
  const char track_label[] = "English";
  const char track_language[] = "en";
  if (lux_player_add_text_track(player_handle, LUX_TEXT_TRACK_SUBTITLES,
                                track_label, sizeof(track_label) - 1,
                                track_language, sizeof(track_language) - 1,
                                &track_handle) != LUX_STATUS_OK ||
      track_handle == 0) {
    return 1;
  }
  size_t track_count = 0;
  uint32_t track_kind = 0;
  uint32_t track_mode = 0;
  if (lux_player_text_track_count(player_handle, &track_count) !=
          LUX_STATUS_OK ||
      track_count != 1 ||
      lux_text_track_get_kind(track_handle, &track_kind) != LUX_STATUS_OK ||
      track_kind != LUX_TEXT_TRACK_SUBTITLES ||
      lux_text_track_set_mode(track_handle, LUX_TEXT_TRACK_SHOWING) !=
          LUX_STATUS_OK ||
      lux_text_track_get_mode(track_handle, &track_mode) != LUX_STATUS_OK ||
      track_mode != LUX_TEXT_TRACK_SHOWING) {
    return 1;
  }
  char returned_label[16] = {0};
  size_t returned_label_size = sizeof(returned_label);
  if (lux_text_track_get_label(track_handle, returned_label,
                               &returned_label_size) != LUX_STATUS_OK ||
      returned_label_size != sizeof(track_label) - 1 ||
      returned_label[0] != 'E' ||
      lux_text_track_release(track_handle) != LUX_STATUS_OK ||
      lux_text_track_release(track_handle) != LUX_STATUS_INVALID_HANDLE) {
    return 1;
  }

  char source_copy[32] = {0};
  size_t source_copy_size = sizeof(source_copy);
  uint8_t seeking = 0;
  if (lux_player_get_source(player_handle, source_copy, &source_copy_size) !=
          LUX_STATUS_OK ||
      source_copy_size != sizeof(source) - 1 ||
      lux_player_get_seeking(player_handle, &seeking) != LUX_STATUS_OK) {
    return 1;
  }

  double current_time = 0.0;
  uint32_t ready_state = 0;
  uint32_t network_state = 0;
  lux_statistics statistics = {.struct_size = sizeof(lux_statistics)};
  if (lux_player_get_current_time(player_handle, &current_time) !=
          LUX_STATUS_OK ||
      current_time != 1.25 ||
      lux_player_get_ready_state(player_handle, &ready_state) !=
          LUX_STATUS_OK ||
      lux_player_get_network_state(player_handle, &network_state) !=
          LUX_STATUS_OK ||
      lux_player_get_statistics(player_handle, &statistics) != LUX_STATUS_OK) {
    return 1;
  }
  const uint64_t limit_bits =
      (UINT64_C(1) << LUX_STATISTIC_DISPLAY_WIDTH) |
      (UINT64_C(1) << LUX_STATISTIC_DISPLAY_HEIGHT) |
      (UINT64_C(1) << LUX_STATISTIC_OVERLOAD_HEIGHT) |
      (UINT64_C(1) << LUX_STATISTIC_RENDITION_CAP_HEIGHT) |
      (UINT64_C(1) << LUX_STATISTIC_RENDITION_CAP_REASON);
  if (statistics.struct_size != sizeof(lux_statistics) ||
      (statistics.present_mask & limit_bits) != 0) {
    return 1;
  }
  lux_statistics earlier = {
      .struct_size = (uint32_t)offsetof(lux_statistics, display_width),
      .rendition_cap_height = 77};
  if (lux_player_get_statistics(player_handle, &earlier) != LUX_STATUS_OK ||
      earlier.struct_size != offsetof(lux_statistics, display_width) ||
      earlier.rendition_cap_height != 77) {
    return 1;
  }
  lux_statistics too_small = {
      .struct_size = (uint32_t)offsetof(lux_statistics, display_width) - 1};
  if (lux_player_get_statistics(player_handle, &too_small) !=
      LUX_STATUS_INVALID_ARGUMENT) {
    return 1;
  }

  double volume = 0.0;
  uint8_t muted = 0;
  double playback_rate = 0.0;
  if (lux_player_set_volume(player_handle, 0.5) != LUX_STATUS_OK ||
      lux_player_get_volume(player_handle, &volume) != LUX_STATUS_OK ||
      volume != 0.5 ||
      lux_player_set_muted(player_handle, 1) != LUX_STATUS_OK ||
      lux_player_get_muted(player_handle, &muted) != LUX_STATUS_OK ||
      muted != 1 ||
      lux_player_set_playback_rate(player_handle, 1.5) != LUX_STATUS_OK ||
      lux_player_get_playback_rate(player_handle, &playback_rate) !=
          LUX_STATUS_OK ||
      playback_rate != 1.5 ||
      lux_player_pause(player_handle) != LUX_STATUS_OK) {
    return 1;
  }

  uint8_t state_flag = 0;
  uint32_t preload = 0;
  double duration = 0.0;
  uint32_t can_play = 0;
  const char media_type[] = "video/mp4";
  size_t range_count = 0;
  if (lux_player_get_paused(player_handle, &state_flag) != LUX_STATUS_OK ||
      lux_player_get_ended(player_handle, &state_flag) != LUX_STATUS_OK ||
      lux_player_get_autoplay(player_handle, &state_flag) != LUX_STATUS_OK ||
      lux_player_set_autoplay(player_handle, 1) != LUX_STATUS_OK ||
      lux_player_get_autoplay(player_handle, &state_flag) != LUX_STATUS_OK ||
      state_flag != 1 ||
      lux_player_set_loop(player_handle, 1) != LUX_STATUS_OK ||
      lux_player_get_loop(player_handle, &state_flag) != LUX_STATUS_OK ||
      state_flag != 1 ||
      lux_player_get_duration(player_handle, &duration) != LUX_STATUS_OK ||
      duration != 3.0 ||
      lux_player_get_preload(player_handle, &preload) != LUX_STATUS_OK ||
      lux_player_set_preload(player_handle, LUX_PRELOAD_METADATA) !=
          LUX_STATUS_OK ||
      lux_player_get_default_playback_rate(player_handle, &playback_rate) !=
          LUX_STATUS_OK ||
      lux_player_set_default_playback_rate(player_handle, 1.25) !=
          LUX_STATUS_OK ||
      lux_player_get_preserves_pitch(player_handle, &state_flag) !=
          LUX_STATUS_OK ||
      lux_player_set_preserves_pitch(player_handle, 0) != LUX_STATUS_OK ||
      lux_player_can_play_type(player_handle, media_type,
                               sizeof(media_type) - 1,
                               &can_play) != LUX_STATUS_OK ||
      can_play > 2 ||
      lux_player_get_time_ranges(player_handle, LUX_TIME_RANGES_BUFFERED,
                                 &range_count) != LUX_STATUS_OK) {
    return 1;
  }

  char setting_value[16] = {0};
  size_t setting_size = sizeof(setting_value);
  if (lux_settings_get(player_handle, "player.events.timeupdate_interval_ms",
                       sizeof("player.events.timeupdate_interval_ms") - 1,
                       setting_value, &setting_size) != LUX_STATUS_OK ||
      setting_size != 3 || setting_value[0] != '2' || setting_value[1] != '5' ||
      setting_value[2] != '0' ||
      lux_settings_set(player_handle, "player.events.timeupdate_interval_ms",
                       sizeof("player.events.timeupdate_interval_ms") - 1,
                       "100", 3) != LUX_STATUS_OK) {
    return 1;
  }
  setting_size = sizeof(setting_value);
  if (lux_settings_get(player_handle, "player.events.timeupdate_interval_ms",
                       sizeof("player.events.timeupdate_interval_ms") - 1,
                       setting_value, &setting_size) != LUX_STATUS_OK ||
      setting_size != 3 || setting_value[0] != '1' || setting_value[1] != '0' ||
      setting_value[2] != '0' ||
      lux_settings_set(player_handle, "player.events.timeupdate_interval_ms",
                       sizeof("player.events.timeupdate_interval_ms") - 1,
                       "invalid",
                       sizeof("invalid") - 1) != LUX_STATUS_INVALID_ARGUMENT) {
    return 1;
  }
  return 0;
}

int RunCConsumerFinish(void) {
  lux_event event = {.struct_size = sizeof(lux_event)};
  uint8_t available = 0;
  event.struct_size = offsetof(lux_event, error_code);
  if (lux_player_poll_event(player_handle, &event, &available) !=
      LUX_STATUS_INVALID_ARGUMENT) {
    return 1;
  }
  event.struct_size = sizeof(event);
  int saw_error_event = 0;
  for (size_t index = 0; index < 32; ++index) {
    if (lux_player_poll_event(player_handle, &event, &available) !=
        LUX_STATUS_OK) {
      return 1;
    }
    if (available == 0) {
      break;
    }
    if (event.type == LUX_EVENT_ERROR) {
      saw_error_event = 1;
      if (event.error_code == 0) {
        return 1;
      }
    }
  }
  if (!saw_error_event || notification_count == 0) {
    return 1;
  }

  lux_error_info error = {.struct_size = sizeof(lux_error_info)};
  size_t message_size = 0;
  if (lux_player_get_error(player_handle, &error, 0, &message_size) !=
          LUX_STATUS_BUFFER_TOO_SMALL ||
      error.code == 0 || message_size == 0) {
    return 1;
  }
  char message[256] = {0};
  size_t message_capacity = sizeof(message);
  if (lux_player_get_error(player_handle, &error, message, &message_capacity) !=
      LUX_STATUS_OK) {
    return 1;
  }

  if (lux_player_destroy(player_handle) != LUX_STATUS_OK ||
      lux_player_destroy(player_handle) != LUX_STATUS_INVALID_HANDLE) {
    return 1;
  }
  return 0;
}
