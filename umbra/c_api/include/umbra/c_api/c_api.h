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

#define LUX_UI_VIEW_MODEL_SECTION_COUNT 6U
#define LUX_UI_SECTION_COUNT 16U
#define LUX_TIMED_METADATA_EMSG 0U
#define LUX_TIMED_METADATA_ID3 1U
#define LUX_AD_RESTRICTION_SEEK 0U
#define LUX_AD_RESTRICTION_PLAYBACK_RATE 1U
#define LUX_HTTP_METHOD_GET 0U
#define LUX_HTTP_METHOD_HEAD 1U
#define LUX_HTTP_METHOD_POST 2U
#define LUX_HTTP_REQUEST_MANIFEST 0U
#define LUX_HTTP_REQUEST_LICENCE 1U
#define LUX_HTTP_REQUEST_INIT 2U
#define LUX_HTTP_REQUEST_MEDIA 3U
#define LUX_HTTP_REQUEST_PREFETCH 4U
#define LUX_HTTP_PRIORITY_LOW 0U
#define LUX_HTTP_PRIORITY_NORMAL 1U
#define LUX_HTTP_PRIORITY_HIGH 2U
#define LUX_HTTP_PROTOCOL_UNKNOWN 0U
#define LUX_HTTP_PROTOCOL_1_0 1U
#define LUX_HTTP_PROTOCOL_1_1 2U
#define LUX_HTTP_PROTOCOL_2 3U
#define LUX_HTTP_PROTOCOL_3 4U
#define LUX_HTTP_FAILURE_CONNECTION 0U
#define LUX_HTTP_FAILURE_TIMEOUT 1U
#define LUX_HTTP_FAILURE_TLS 2U
#define LUX_HTTP_FAILURE_REDIRECT 3U
#define LUX_HTTP_FAILURE_INVALID_REQUEST 4U

typedef uint64_t lux_handle;
typedef uint64_t lux_track_handle;
typedef uint64_t lux_ui_handle;
typedef uint64_t lux_http_handle;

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

typedef struct lux_timed_metadata {
  uint32_t struct_size;
  uint32_t kind;
  uint32_t id;
  uint32_t scheme_size;
  uint32_t value_size;
  uint32_t payload_size;
  double start_time;
  double duration;
} lux_timed_metadata;

typedef struct lux_audio_track {
  uint32_t struct_size;
  uint32_t kind;
  uint32_t enabled;
  uint32_t id_size;
  uint32_t label_size;
  uint32_t language_size;
} lux_audio_track;

typedef struct lux_video_track {
  uint32_t struct_size;
  uint32_t kind;
  uint32_t selected;
  int32_t height;
  int64_t bitrate_bps;
  uint32_t id_size;
  uint32_t label_size;
  uint32_t language_size;
  uint32_t codec_size;
} lux_video_track;

typedef struct lux_stitched_ad_break {
  uint32_t struct_size;
  uint32_t id_size;
  double start;
  double duration;
  double skip_control_offset;
  double skip_control_duration;
  uint8_t has_skip_control_offset;
  uint8_t has_skip_control_duration;
  uint8_t restrict_skip;
  uint8_t restrict_jump;
} lux_stitched_ad_break;

typedef struct lux_server_guided_ad_break {
  uint32_t struct_size;
  uint32_t id_size;
  double content_start;
  double duration;
  double resume_offset;
  uint8_t has_resume_offset;
  double skip_control_offset;
  double skip_control_duration;
  uint8_t has_skip_control_offset;
  uint8_t has_skip_control_duration;
  uint8_t restrict_skip;
  uint8_t restrict_jump;
} lux_server_guided_ad_break;

typedef struct lux_client_side_ad_break {
  uint32_t struct_size;
  uint32_t id_size;
  double content_start;
} lux_client_side_ad_break;

typedef struct lux_ad_break {
  uint32_t struct_size;
  uint32_t id_size;
  double start;
  double end;
  double content_start;
  double content_resume;
  double skip_control_offset;
  double skip_control_duration;
  uint8_t has_skip_control_offset;
  uint8_t has_skip_control_duration;
  uint8_t restrict_skip;
  uint8_t restrict_jump;
} lux_ad_break;

typedef struct lux_ad_time_mapping {
  uint32_t struct_size;
  void* user_data;
  uint8_t (*has_mapping)(void* user_data);
  double (*content_time_for_stream_time)(void* user_data, double stream_time);
  double (*stream_time_for_content_time)(void* user_data, double content_time);
  uint8_t (*previous_break_for_stream_time)(void* user_data, double stream_time,
                                            lux_ad_break* ad_break, char* id,
                                            size_t id_capacity);
  void (*release)(void* user_data);
} lux_ad_time_mapping;

typedef struct lux_ad_restriction {
  uint32_t struct_size;
  uint32_t kind;
  uint32_t break_id_size;
  double requested;
} lux_ad_restriction;

typedef struct lux_styled_run {
  uint32_t flags;
  uint32_t foreground_argb;
  double timestamp;
  double font_size;
  uint32_t text_size;
  uint32_t voice_size;
  uint32_t language_size;
  uint32_t font_family_size;
  uint32_t color_size;
  uint32_t class_count;
  uint32_t background_argb;
  uint32_t reserved;
} lux_styled_run;

typedef struct lux_styled_cue {
  uint32_t struct_size;
  uint32_t flags;
  uint64_t id;
  double start_time;
  double end_time;
  double line;
  double position;
  double size;
  double fade_in_seconds;
  double fade_out_seconds;
  double ass_script_height;
  uint32_t ass_placement;
  uint32_t run_struct_size;
  uint32_t run_count;
  uint32_t region_size;
  uint32_t alignment_size;
  uint32_t position_alignment_size;
  uint32_t line_alignment_size;
  uint32_t ruby_annotation_size;
} lux_styled_cue;

typedef struct lux_bitmap_cue {
  uint32_t struct_size;
  uint32_t flags;
  uint64_t id;
  double start_time;
  double end_time;
  double region_x_percent;
  double region_y_percent;
  double region_width_percent;
  double region_height_percent;
  uint32_t width;
  uint32_t height;
} lux_bitmap_cue;

typedef struct lux_version_info {
  uint32_t struct_size;
  uint32_t requested_version;
  uint32_t supported_version;
} lux_version_info;

typedef struct lux_http_header {
  const char* name;
  size_t name_size;
  const char* value;
  size_t value_size;
} lux_http_header;

typedef struct lux_http_request {
  uint32_t struct_size;
  uint32_t method;
  uint32_t request_class;
  uint32_t priority;
  const char* url;
  size_t url_size;
  const lux_http_header* headers;
  size_t header_count;
  const uint8_t* body;
  size_t body_size;
  uint64_t range_offset;
  uint64_t range_length;
  uint8_t has_range;
  uint8_t has_range_length;
  uint8_t include_credentials;
  uint8_t allow_https_downgrade;
  uint32_t max_redirects;
  uint32_t connect_timeout_ms;
} lux_http_request;

typedef struct lux_http_response {
  uint32_t struct_size;
  uint32_t status;
  uint32_t protocol;
  uint32_t buffered;
  const char* final_url;
  size_t final_url_size;
  const lux_http_header* headers;
  size_t header_count;
} lux_http_response;

typedef struct lux_http_transport {
  uint32_t struct_size;
  void* user_data;
  void (*start)(void* user_data, lux_http_handle request,
                const lux_http_request* description);
  void (*cancel)(void* user_data, lux_http_handle request);
  void (*pause)(void* user_data, lux_http_handle request);
  void (*resume)(void* user_data, lux_http_handle request);
  void (*release)(void* user_data);
} lux_http_transport;

typedef struct lux_player_config {
  uint32_t struct_size;
  void (*notify)(void* user_data);
  void* user_data;
  uint32_t headless;
  const lux_http_transport* http_transport;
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
  uint32_t playback_path;
  uint32_t playback_path_reason;
} lux_statistics;

typedef struct lux_ui_config {
  uint32_t struct_size;
  uint32_t layout;
  uint32_t right_to_left;
  uint32_t draws_theme_layout;
} lux_ui_config;

typedef struct lux_ui_contexts {
  uint32_t struct_size;
  uint32_t scheme;
  uint32_t contrast;
  uint32_t density;
  uint32_t motion;
  uint32_t dynamic_range;
} lux_ui_contexts;

typedef struct lux_ui_intent {
  uint32_t struct_size;
  uint32_t kind;
  int32_t argument;
  uint32_t reserved;
  double value;
} lux_ui_intent;

typedef struct lux_ui_ad_event {
  uint32_t struct_size;
  uint32_t type;
  uint32_t flags;
  uint32_t pod_position;
  uint32_t pod_size;
  uint32_t reserved;
  double position_seconds;
  double skip_offset_seconds;
} lux_ui_ad_event;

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

typedef struct lux_theme_registration {
  uint32_t struct_size;
  uint32_t flags;
  const uint8_t* bundle;
  size_t bundle_size;
  const char* expected_digest;
  size_t expected_digest_size;
} lux_theme_registration;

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
lux_status lux_http_request_respond(lux_http_handle request,
                                    const lux_http_response* response);
lux_status lux_http_request_receive(lux_http_handle request,
                                    const uint8_t* data, size_t size);
lux_status lux_http_request_finish(lux_http_handle request);
lux_status lux_http_request_fail(lux_http_handle request, uint32_t failure);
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
lux_status lux_player_seek_to_live(lux_handle player, uint8_t* seeked);
lux_status lux_player_is_at_live_edge(lux_handle player, uint8_t* at_live_edge);
lux_status lux_player_get_live_latency(lux_handle player, double* seconds,
                                       uint8_t* available);
lux_status lux_player_get_target_latency(lux_handle player, double* seconds,
                                         uint8_t* available);
lux_status lux_player_get_content_time(lux_handle player, double* seconds);
lux_status lux_player_seek_to_content_time(lux_handle player, double seconds,
                                           uint8_t* seeked);
lux_status lux_player_set_stitched_ad_breaks(
    lux_handle player, const lux_stitched_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted);
lux_status lux_player_set_server_guided_ad_breaks(
    lux_handle player, const lux_server_guided_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted);
lux_status lux_player_set_client_side_ad_breaks(
    lux_handle player, const lux_client_side_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted);
lux_status lux_player_report_client_side_ad_break(lux_handle player,
                                                  const char* id,
                                                  size_t id_size, double time,
                                                  uint8_t* accepted);
lux_status lux_player_end_client_side_ad_break(lux_handle player);
lux_status lux_player_set_ad_time_mapping(lux_handle player,
                                          const lux_ad_time_mapping* mapping);
lux_status lux_player_ad_break_count(lux_handle player, size_t* count);
lux_status lux_player_ad_break_at(lux_handle player, size_t index,
                                  lux_ad_break* ad_break, char* id,
                                  size_t* id_size);
lux_status lux_player_get_current_ad_break(lux_handle player,
                                           lux_ad_break* ad_break, char* id,
                                           size_t* id_size, uint8_t* available);
lux_status lux_player_get_current_ad_break_time(lux_handle player,
                                                double* seconds);
lux_status lux_player_can_skip_ad_break(lux_handle player, uint8_t* can_skip);
lux_status lux_player_skip_ad_break(lux_handle player, uint8_t* skipped);
lux_status lux_player_set_ad_restrictions_enabled(lux_handle player,
                                                  uint8_t enabled);
lux_status lux_player_poll_ad_restriction(lux_handle player,
                                          lux_ad_restriction* restriction,
                                          char* break_id, size_t* break_id_size,
                                          uint8_t* available);
lux_status lux_player_get_current_time(lux_handle player, double* seconds);
lux_status lux_player_set_current_time(lux_handle player, double seconds);
lux_status lux_player_get_seeking(lux_handle player, uint8_t* seeking);
lux_status lux_player_get_volume(lux_handle player, double* volume);
lux_status lux_player_set_volume(lux_handle player, double volume);
lux_status lux_player_get_muted(lux_handle player, uint8_t* muted);
lux_status lux_player_set_muted(lux_handle player, uint8_t muted);
lux_status lux_player_set_video_output(lux_handle player, void* native_window);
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
lux_status lux_player_set_timed_metadata_enabled(lux_handle player,
                                                 uint8_t enabled);
lux_status lux_player_poll_timed_metadata(lux_handle player,
                                          lux_timed_metadata* metadata,
                                          uint8_t* data, size_t* data_size,
                                          uint8_t* available);
lux_status lux_settings_get(lux_handle player, const char* key, size_t key_size,
                            char* value, size_t* value_size);
lux_status lux_settings_set(lux_handle player, const char* key, size_t key_size,
                            const char* value, size_t value_size);
lux_status lux_settings_set_app(lux_handle player, const char* key,
                                size_t key_size, const char* value,
                                size_t value_size);
lux_status lux_settings_reset_user(lux_handle player, const char* key,
                                   size_t key_size);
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
lux_status lux_text_track_cue_count(lux_track_handle track, size_t* count);
lux_status lux_text_track_cue_at(lux_track_handle track, size_t index,
                                 lux_styled_cue* cue, lux_styled_run* runs,
                                 size_t* run_capacity, uint8_t* data,
                                 size_t* data_size);
lux_status lux_text_track_add_cue(lux_track_handle track,
                                  const lux_styled_cue* cue,
                                  const lux_styled_run* runs,
                                  const uint8_t* data, size_t data_size,
                                  uint64_t* id, uint8_t* added);
lux_status lux_text_track_add_bitmap_cue(lux_track_handle track,
                                         const lux_bitmap_cue* cue,
                                         const uint8_t* rgba, size_t rgba_size,
                                         uint64_t* id, uint8_t* added);
lux_status lux_text_track_remove_cue(lux_track_handle track, uint64_t id);
lux_status lux_player_audio_track_count(lux_handle player, size_t* count);
lux_status lux_player_audio_track_at(lux_handle player, size_t index,
                                     lux_audio_track* track, char* strings,
                                     size_t* strings_size);
lux_status lux_player_select_audio_track(lux_handle player, const char* id,
                                         size_t id_size, uint8_t* selected);
lux_status lux_player_video_track_count(lux_handle player, size_t* count);
lux_status lux_player_video_track_at(lux_handle player, size_t index,
                                     lux_video_track* track, char* strings,
                                     size_t* strings_size);
lux_status lux_player_select_video_track(lux_handle player, const char* id,
                                         size_t id_size, uint8_t* selected);
lux_status lux_player_clear_video_track_selection(lux_handle player,
                                                  uint8_t* cleared);
lux_status lux_ui_create(lux_handle player, const lux_ui_config* config,
                         lux_ui_handle* ui);
lux_status lux_ui_destroy(lux_ui_handle ui);
lux_status lux_ui_dispatch(lux_ui_handle ui, const lux_ui_intent* intent);
lux_status lux_ui_dispatch_key(lux_ui_handle ui, const char* key,
                               size_t key_size, uint8_t* handled);
lux_status lux_ui_notify_presentation(lux_ui_handle ui, uint32_t presentation);
lux_status lux_ui_report_presentation_available(lux_ui_handle ui,
                                                uint32_t presentation,
                                                uint32_t available);
lux_status lux_ui_report_gamut(lux_ui_handle ui, uint32_t gamut);
lux_status lux_ui_report_contexts(lux_ui_handle ui,
                                  const lux_ui_contexts* contexts);

lux_status lux_ui_report_ad_event(lux_ui_handle ui,
                                  const lux_ui_ad_event* event);
lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame);
lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json,
                               size_t* json_size);
lux_status lux_ui_poll_effect(lux_ui_handle ui, lux_ui_effect* effect,
                              char* text, size_t* text_size,
                              uint8_t* available);
lux_status lux_ui_get_time(lux_ui_handle ui, int64_t* now_us);
lux_status lux_ui_register_control(lux_ui_handle ui, const char* name,
                                   size_t name_size, const char* label_key,
                                   size_t label_key_size,
                                   const char* icon_token,
                                   size_t icon_token_size, uint32_t slot,
                                   uint32_t* control_id);
lux_status lux_ui_update_control(lux_ui_handle ui, const char* name,
                                 size_t name_size, uint32_t visible,
                                 uint32_t enabled, uint32_t pressed);
lux_status lux_theme_register(lux_handle player,
                              const lux_theme_registration* registration,
                              uint8_t* registered);
lux_status lux_theme_read_report(lux_handle player, char* json,
                                 size_t* json_size);
lux_status lux_player_take_caption_frame(lux_handle player,
                                         lux_caption_frame* frame);
lux_status lux_player_read_caption_frame(lux_handle player, char* json,
                                         size_t* json_size);

#ifdef __cplusplus
}
#endif

#endif
