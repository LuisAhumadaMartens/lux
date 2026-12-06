#ifndef LUX_C_API_H_
#define LUX_C_API_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUX_C_API_VERSION 1u

typedef uint64_t lux_handle;
typedef uint64_t lux_track_handle;
typedef int32_t lux_status;

#define LUX_STATUS_OK ((lux_status)0)
#define LUX_STATUS_INVALID_ARGUMENT ((lux_status)1)
#define LUX_STATUS_INVALID_HANDLE ((lux_status)2)
#define LUX_STATUS_UNSUPPORTED ((lux_status)3)
#define LUX_STATUS_BUFFER_TOO_SMALL ((lux_status)4)
#define LUX_STATUS_WRONG_THREAD ((lux_status)5)

typedef struct lux_version_info {
  uint32_t struct_size;
  uint32_t requested_version;
  uint32_t supported_version;
} lux_version_info;

typedef struct lux_player_config {
  uint32_t struct_size;
  void (*notify)(void* user_data);
  void* user_data;
} lux_player_config;

typedef struct lux_event {
  uint32_t struct_size;
  uint32_t type;
  uint64_t sequence;
  double current_time;
  double duration;
  uint32_t error_code;
} lux_event;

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
} lux_statistics;

#define LUX_EVENT_LOADSTART 0
#define LUX_EVENT_PROGRESS 1
#define LUX_EVENT_SUSPEND 2
#define LUX_EVENT_ABORT 3
#define LUX_EVENT_ERROR 4
#define LUX_EVENT_EMPTIED 5
#define LUX_EVENT_STALLED 6
#define LUX_EVENT_LOADEDMETADATA 7
#define LUX_EVENT_LOADEDDATA 8
#define LUX_EVENT_CANPLAY 9
#define LUX_EVENT_CANPLAYTHROUGH 10
#define LUX_EVENT_PLAYING 11
#define LUX_EVENT_WAITING 12
#define LUX_EVENT_SEEKING 13
#define LUX_EVENT_SEEKED 14
#define LUX_EVENT_ENDED 15
#define LUX_EVENT_DURATIONCHANGE 16
#define LUX_EVENT_TIMEUPDATE 17
#define LUX_EVENT_PLAY 18
#define LUX_EVENT_PAUSE 19
#define LUX_EVENT_RATECHANGE 20
#define LUX_EVENT_RESIZE 21
#define LUX_EVENT_VOLUMECHANGE 22
#define LUX_EVENT_WARNING 23

#define LUX_TEXT_TRACK_SUBTITLES 0
#define LUX_TEXT_TRACK_CAPTIONS 1
#define LUX_TEXT_TRACK_DESCRIPTIONS 2
#define LUX_TEXT_TRACK_CHAPTERS 3
#define LUX_TEXT_TRACK_METADATA 4

#define LUX_TEXT_TRACK_DISABLED 0
#define LUX_TEXT_TRACK_HIDDEN 1
#define LUX_TEXT_TRACK_SHOWING 2

#define LUX_PRELOAD_NONE 0
#define LUX_PRELOAD_METADATA 1
#define LUX_PRELOAD_AUTO 2

#define LUX_TIME_RANGES_BUFFERED 0
#define LUX_TIME_RANGES_SEEKABLE 1

#define LUX_STATISTIC_AVERAGE_INITIAL_STARTUP_TIME 0
#define LUX_STATISTIC_STARTUP_FAILURES 1
#define LUX_STATISTIC_PLAYBACK_FAILURE_PERCENTAGE 2
#define LUX_STATISTIC_AVERAGE_PLAYBACK_STALLED_COUNT 3
#define LUX_STATISTIC_AVERAGE_STALLED_TIME_PERCENTAGE 4
#define LUX_STATISTIC_AVERAGE_PLAYBACK_BITRATE 5
#define LUX_STATISTIC_AVERAGE_SEGMENT_BITRATE 6
#define LUX_STATISTIC_RENDITION_SWITCH_COUNT 7
#define LUX_STATISTIC_DROPPED_FRAMES 8
#define LUX_STATISTIC_LIVE_LATENCY 9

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

#ifdef __cplusplus
}
#endif

#endif
