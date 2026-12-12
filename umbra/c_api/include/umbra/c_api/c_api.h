#ifndef LUX_C_API_H_
#define LUX_C_API_H_

#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUX_C_API_VERSION 1u

#define LUX_QUEUE_EVENT 0
#define LUX_QUEUE_PLAY_RESULT 1
#define LUX_PLAY_OK 0
#define LUX_PLAY_NOT_ALLOWED 1
#define LUX_PLAY_NOT_SUPPORTED 2
#define LUX_PLAY_ABORT 3

#define LUX_UI_SECTION_COUNT 6U

typedef uint64_t lux_handle;
typedef uint64_t lux_track_handle;
typedef uint64_t lux_ui_handle;

typedef struct lux_queue_entry {
  uint32_t struct_size;
  uint32_t kind;
  lux_event event;
  uint64_t request_id;
  uint32_t play_result;
} lux_queue_entry;

typedef struct lux_text_cue {
  uint32_t struct_size;
  uint32_t reserved;
  uint64_t id;
  double start_time;
  double end_time;
} lux_text_cue;

typedef struct lux_version_info {
  uint32_t struct_size;
  uint32_t requested_version;
  uint32_t supported_version;
} lux_version_info;

typedef struct lux_player_config {
  uint32_t struct_size;
  void (*notify)(void* user_data);
  void* user_data;
  uint32_t headless;
} lux_player_config;

typedef struct lux_error_info {
  uint32_t struct_size;
  uint32_t code;
  uint32_t message_size;
} lux_error_info;

typedef struct lux_statistics {
  uint32_t struct_size;
  uint32_t reserved;
  uint64_t present_mask;
  double average_initial_startup_time_s;
  uint64_t startup_failures;
  double playback_failure_percentage;
  double average_playback_stalled_count;
  double average_stalled_time_percentage;
  double average_playback_bitrate_kbps;
  double average_segment_bitrate_bps;
  uint64_t rendition_switch_count;
  uint64_t dropped_frames;
  double live_latency_ms;
  uint32_t display_width;
  uint32_t display_height;
  uint32_t overload_height;
  uint32_t rendition_cap_height;
  uint32_t rendition_cap_reason;
  uint32_t reserved_limits;
} lux_statistics;

typedef struct lux_ui_config {
  uint32_t struct_size;
  uint32_t layout;
  uint32_t right_to_left;
} lux_ui_config;

typedef struct lux_ui_intent {
  uint32_t struct_size;
  uint32_t kind;
  int32_t argument;
  uint32_t reserved;
  double value;
} lux_ui_intent;

typedef struct lux_ui_frame {
  uint32_t struct_size;
  uint32_t changed_sections;
  int64_t now_us;
  uint64_t section_versions[LUX_UI_SECTION_COUNT];
} lux_ui_frame;

typedef struct lux_ui_effect {
  uint32_t struct_size;
  uint32_t kind;
  uint64_t sequence;
  uint32_t presentation;
  uint32_t enabled;
} lux_ui_effect;

typedef struct lux_caption_frame {
  uint32_t struct_size;
  uint32_t changed;
  uint64_t version;
  uint32_t showing;
  uint32_t cue_count;
} lux_caption_frame;

uint32_t lux_c_api_version(void);
lux_status lux_negotiate_version(lux_version_info* info);
lux_status lux_player_create(const lux_player_config* config,
                             lux_handle* player);
lux_status lux_player_destroy(lux_handle player);
lux_status lux_player_get_source(lux_handle player, char* source,
                                 size_t* source_size);
lux_status lux_player_set_source(lux_handle player, const char* source,
                                 size_t source_size);
lux_status lux_player_load(lux_handle player);
lux_status lux_player_play(lux_handle player);
lux_status lux_player_play_with_id(lux_handle player, uint64_t request_id);
lux_status lux_player_pause(lux_handle player);
lux_status lux_player_fast_seek(lux_handle player, double seconds);
lux_status lux_player_can_play_type(lux_handle player, const char* type,
                                    size_t type_size, uint32_t* result);
lux_status lux_player_get_paused(lux_handle player, uint8_t* paused);
lux_status lux_player_get_ended(lux_handle player, uint8_t* ended);
lux_status lux_player_get_autoplay(lux_handle player, uint8_t* autoplay);
lux_status lux_player_set_autoplay(lux_handle player, uint8_t autoplay);
lux_status lux_player_get_loop(lux_handle player, uint8_t* loop);
lux_status lux_player_set_loop(lux_handle player, uint8_t loop);
lux_status lux_player_get_duration(lux_handle player, double* seconds);
lux_status lux_player_get_preload(lux_handle player, uint32_t* preload);
lux_status lux_player_set_preload(lux_handle player, uint32_t preload);
lux_status lux_player_get_default_playback_rate(lux_handle player,
                                                double* rate);
lux_status lux_player_set_default_playback_rate(lux_handle player, double rate);
lux_status lux_player_get_preserves_pitch(lux_handle player,
                                          uint8_t* preserves_pitch);
lux_status lux_player_set_preserves_pitch(lux_handle player,
                                          uint8_t preserves_pitch);
lux_status lux_player_get_time_ranges(lux_handle player, uint32_t kind,
                                      size_t* count);
lux_status lux_player_get_time_range(lux_handle player, uint32_t kind,
                                     size_t index, double* start, double* end);
lux_status lux_player_get_start_date(lux_handle player,
                                     int64_t* unix_milliseconds,
                                     uint8_t* available);
lux_status lux_player_date_at(lux_handle player, double seconds,
                              int64_t* unix_milliseconds, uint8_t* available);
lux_status lux_player_get_current_time(lux_handle player, double* seconds);
lux_status lux_player_set_current_time(lux_handle player, double seconds);
lux_status lux_player_get_seeking(lux_handle player, uint8_t* seeking);
lux_status lux_player_get_volume(lux_handle player, double* volume);
lux_status lux_player_set_volume(lux_handle player, double volume);
lux_status lux_player_get_muted(lux_handle player, uint8_t* muted);
lux_status lux_player_set_muted(lux_handle player, uint8_t muted);
lux_status lux_player_get_playback_rate(lux_handle player, double* rate);
lux_status lux_player_set_playback_rate(lux_handle player, double rate);
lux_status lux_player_get_ready_state(lux_handle player, uint32_t* state);
lux_status lux_player_get_network_state(lux_handle player, uint32_t* state);
lux_status lux_player_get_statistics(lux_handle player,
                                     lux_statistics* statistics);
lux_status lux_player_get_error(lux_handle player, lux_error_info* error,
                                char* message, size_t* message_size);
lux_status lux_player_poll_event(lux_handle player, lux_event* event,
                                 uint8_t* available);
lux_status lux_player_poll_entry(lux_handle player, lux_queue_entry* entry,
                                 uint8_t* available);
lux_status lux_player_poll_entry_with_detail(lux_handle player,
                                             lux_queue_entry* entry,
                                             char* detail, size_t* detail_size,
                                             uint8_t* available);
lux_status lux_settings_get(lux_handle player, const char* key, size_t key_size,
                            char* value, size_t* value_size);
lux_status lux_settings_set(lux_handle player, const char* key, size_t key_size,
                            const char* value, size_t value_size);
lux_status lux_player_text_track_count(lux_handle player, size_t* count);
lux_status lux_player_text_track_at(lux_handle player, size_t index,
                                    lux_track_handle* track);
lux_status lux_player_add_text_track(lux_handle player, uint32_t kind,
                                     const char* label, size_t label_size,
                                     const char* language, size_t language_size,
                                     lux_track_handle* track);
lux_status lux_player_add_text_track_from_url(
    lux_handle player, uint32_t kind, const char* url, size_t url_size,
    const char* label, size_t label_size, const char* language,
    size_t language_size, lux_track_handle* track);
lux_status lux_text_track_release(lux_track_handle track);
lux_status lux_text_track_get_kind(lux_track_handle track, uint32_t* kind);
lux_status lux_text_track_get_mode(lux_track_handle track, uint32_t* mode);
lux_status lux_text_track_set_mode(lux_track_handle track, uint32_t mode);
lux_status lux_text_track_get_id(lux_track_handle track, char* id,
                                 size_t* id_size);
lux_status lux_text_track_get_label(lux_track_handle track, char* label,
                                    size_t* label_size);
lux_status lux_text_track_get_language(lux_track_handle track, char* language,
                                       size_t* language_size);
lux_status lux_text_track_active_cue_count(lux_track_handle track,
                                           size_t* count);
lux_status lux_text_track_active_cue_at(lux_track_handle track, size_t index,
                                        lux_text_cue* cue, char* text,
                                        size_t* text_size);
lux_status lux_ui_create(lux_handle player, const lux_ui_config* config,
                         lux_ui_handle* ui);
lux_status lux_ui_destroy(lux_ui_handle ui);
lux_status lux_ui_dispatch(lux_ui_handle ui, const lux_ui_intent* intent);
lux_status lux_ui_dispatch_key(lux_ui_handle ui, const char* key,
                               size_t key_size, uint8_t* handled);
lux_status lux_ui_notify_presentation(lux_ui_handle ui, uint32_t presentation);
lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame);
lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json,
                               size_t* json_size);
lux_status lux_ui_poll_effect(lux_ui_handle ui, lux_ui_effect* effect,
                              char* text, size_t* text_size,
                              uint8_t* available);
lux_status lux_ui_get_time(lux_ui_handle ui, int64_t* now_us);
lux_status lux_player_take_caption_frame(lux_handle player,
                                         lux_caption_frame* frame);
lux_status lux_player_read_caption_frame(lux_handle player, char* json,
                                         size_t* json_size);

#ifdef __cplusplus
}
#endif

#endif
