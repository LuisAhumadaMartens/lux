add_executable(lux_web_bindings bindings_entry.cc)
target_link_libraries(lux_web_bindings PRIVATE
  umbra::c_api penumbra::web_default penumbra::web_http)
target_compile_options(lux_web_bindings PRIVATE -fno-exceptions)
lux_target_options(lux_web_bindings)
set_target_properties(lux_web_bindings PROPERTIES SUFFIX ".mjs")
set(_lux_web_exports
  "['_main','_malloc','_free','_mallinfo','_lux_c_api_version','_lux_negotiate_version','_lux_player_create','_lux_player_destroy','_lux_http_request_respond','_lux_http_request_receive','_lux_http_request_finish','_lux_http_request_fail','_lux_player_get_source','_lux_player_set_source','_lux_player_load','_lux_player_play','_lux_player_play_with_id','_lux_player_pause','_lux_player_fast_seek','_lux_player_can_play_type','_lux_player_get_paused','_lux_player_get_ended','_lux_player_get_autoplay','_lux_player_set_autoplay','_lux_player_get_loop','_lux_player_set_loop','_lux_player_get_duration','_lux_player_seek_to_live','_lux_player_is_at_live_edge','_lux_player_get_live_latency','_lux_player_get_target_latency','_lux_player_get_content_time','_lux_player_seek_to_content_time','_lux_player_set_stitched_ad_breaks','_lux_player_set_server_guided_ad_breaks','_lux_player_set_client_side_ad_breaks','_lux_player_report_client_side_ad_break','_lux_player_end_client_side_ad_break','_lux_player_set_ad_time_mapping','_lux_player_set_timed_metadata_enabled','_lux_player_poll_timed_metadata','_lux_player_ad_break_count','_lux_player_ad_break_at','_lux_player_get_current_ad_break','_lux_player_get_current_ad_break_time','_lux_player_can_skip_ad_break','_lux_player_skip_ad_break','_lux_player_set_ad_restrictions_enabled','_lux_player_poll_ad_restriction','_lux_player_get_start_date','_lux_player_date_at','_lux_player_get_preload','_lux_player_set_preload','_lux_player_get_default_playback_rate','_lux_player_set_default_playback_rate','_lux_player_get_preserves_pitch','_lux_player_set_preserves_pitch','_lux_player_get_time_ranges','_lux_player_get_time_range','_lux_player_get_current_time','_lux_player_set_current_time','_lux_player_get_seeking','_lux_player_get_volume','_lux_player_set_volume','_lux_player_get_muted','_lux_player_set_muted','_lux_player_set_video_output','_lux_player_get_playback_rate','_lux_player_set_playback_rate','_lux_player_get_ready_state','_lux_player_get_network_state','_lux_player_get_statistics','_lux_player_get_error','_lux_player_poll_event','_lux_player_poll_entry','_lux_player_poll_entry_with_detail','_lux_settings_get','_lux_settings_set','_lux_settings_set_app','_lux_settings_reset_user','_lux_player_text_track_count','_lux_player_text_track_at','_lux_player_add_text_track','_lux_player_add_text_track_from_url','_lux_text_track_release','_lux_text_track_get_kind','_lux_text_track_get_mode','_lux_text_track_set_mode','_lux_text_track_get_id','_lux_text_track_get_label','_lux_text_track_get_language','_lux_text_track_active_cue_count','_lux_text_track_active_cue_at','_lux_text_track_cue_count','_lux_text_track_cue_at','_lux_text_track_add_cue','_lux_text_track_add_bitmap_cue','_lux_text_track_remove_cue','_lux_player_audio_track_count','_lux_player_audio_track_at','_lux_player_select_audio_track','_lux_player_video_track_count','_lux_player_video_track_at','_lux_player_select_video_track','_lux_player_clear_video_track_selection','_lux_ui_create','_lux_ui_destroy','_lux_ui_dispatch','_lux_ui_dispatch_key','_lux_ui_notify_presentation','_lux_ui_report_gamut','_lux_ui_report_presentation_available','_lux_ui_report_ad_event','_lux_ui_report_contexts','_lux_ui_take_frame','_lux_ui_read_section','_lux_ui_poll_effect','_lux_ui_get_time','_lux_ui_register_control','_lux_ui_update_control','_lux_theme_register','_lux_theme_read_report','_lux_player_take_caption_frame','_lux_player_read_caption_frame']")
target_link_options(lux_web_bindings PRIVATE
  -fignore-exceptions
  "$<$<CONFIG:Release>:--emit-symbol-map>"
  "$<$<CONFIG:Release>:-sBINARYEN_EXTRA_PASSES=--converge>"
  "-sEXPORTED_FUNCTIONS=${_lux_web_exports}"
  "-sEXPORTED_RUNTIME_METHODS=['addFunction','removeFunction','UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8','HEAPU32','HEAPU64','HEAPF64']"
  -sALLOW_TABLE_GROWTH=1
  -sMODULARIZE
  -sEXPORT_ES6
  -sNO_EXIT_RUNTIME=1)

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  find_program(LUX_NODE_EXECUTABLE NAMES node REQUIRED)
  set(_lux_terser "$ENV{EMSDK}/upstream/emscripten/node_modules/terser/bin/terser")
  target_link_options(lux_web_bindings PRIVATE -gsource-map)
  set(_lux_source_map "${CMAKE_CURRENT_BINARY_DIR}/lux_web_bindings.wasm.map")
  set(_lux_prepare_source_map "${PROJECT_SOURCE_DIR}/tools/web/prepare-source-map.mjs")
  set_property(TARGET lux_web_bindings APPEND PROPERTY LINK_DEPENDS
    "${_lux_prepare_source_map}" "${_lux_terser}")
  add_custom_command(TARGET lux_web_bindings POST_BUILD
    BYPRODUCTS "${_lux_source_map}"
    COMMAND "${LUX_NODE_EXECUTABLE}" "${_lux_terser}" "$<TARGET_FILE:lux_web_bindings>"
      --module --mangle --keep-fnames --keep-classnames --output "$<TARGET_FILE:lux_web_bindings>"
    COMMAND "${LUX_NODE_EXECUTABLE}" "${_lux_prepare_source_map}" "${_lux_source_map}"
    VERBATIM)
endif()

set(_icon_source "${CMAKE_CURRENT_SOURCE_DIR}/generated/icons")
set(_icon_output "${CMAKE_CURRENT_BINARY_DIR}/ui/icons")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_icon_source}/tokens.json")
file(READ "${_icon_source}/tokens.json" _icon_tokens)
configure_file(icon-url.mjs.in "${CMAKE_CURRENT_BINARY_DIR}/ui/icon-url.mjs" @ONLY)
string(JSON _token_count LENGTH "${_icon_tokens}")
math(EXPR _last_token "${_token_count} - 1")
set(_icon_files tokens.json)
foreach(_index RANGE ${_last_token})
  string(JSON _token MEMBER "${_icon_tokens}" ${_index})
  string(JSON _file GET "${_icon_tokens}" "${_token}")
  list(APPEND _icon_files "${_file}")
endforeach()
list(REMOVE_DUPLICATES _icon_files)
list(TRANSFORM _icon_files PREPEND "${_icon_source}/" OUTPUT_VARIABLE _icon_inputs)
list(TRANSFORM _icon_files PREPEND "${_icon_output}/" OUTPUT_VARIABLE _icon_outputs)
add_custom_command(OUTPUT ${_icon_outputs}
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_icon_output}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_icon_output}"
  COMMAND "${CMAKE_COMMAND}" -E copy ${_icon_inputs} "${_icon_output}"
  DEPENDS ${_icon_inputs}
  VERBATIM)
add_custom_target(lux_web_ui_icons ALL DEPENDS ${_icon_outputs})
add_dependencies(lux_web_bindings lux_web_ui_icons)

add_executable(lux_theme_check theme_check_entry.cc)
target_link_libraries(lux_theme_check PRIVATE umbra::theme)
target_compile_options(lux_theme_check PRIVATE -fno-exceptions)
lux_target_options(lux_theme_check)
set_target_properties(lux_theme_check PROPERTIES SUFFIX ".mjs")
target_link_options(lux_theme_check PRIVATE
  --no-entry
  "-sEXPORTED_FUNCTIONS=['_lux_theme_check']"
  "-sEXPORTED_RUNTIME_METHODS=['ccall','FS']"
  -sFORCE_FILESYSTEM=1
  -sMODULARIZE
  -sEXPORT_ES6)
