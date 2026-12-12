lux_add_fuzz_target(
  NAME ass_parser_fuzzer
  SOURCES ass_parser_fuzzer/ass_parser_fuzzer.cc
  CORPUS ass_parser_fuzzer/corpus
  DICT ass_parser_fuzzer/ass_parser_fuzzer.dict
  LIBRARIES umbra::player)

lux_add_fuzz_target(
  NAME byte_reader_fuzzer
  SOURCES byte_reader_fuzzer/byte_reader_fuzzer.cc
  CORPUS byte_reader_fuzzer/corpus byte_reader_fuzzer/regressions
  DICT byte_reader_fuzzer/byte_reader_fuzzer.dict
  LIBRARIES umbra::base)

lux_add_fuzz_target(
  NAME codec_config_fuzzer
  SOURCES codec_config_fuzzer/codec_config_fuzzer.cc
  CORPUS codec_config_fuzzer/corpus
  DICT codec_config_fuzzer/codec_config_fuzzer.dict
  LIBRARIES umbra::codec)

if(TARGET lux_cli_scenario)
  lux_add_fuzz_target(
    NAME scenario_fuzzer
    SOURCES scenario_fuzzer/scenario_fuzzer.cc
    CORPUS scenario_fuzzer/corpus
    DICT scenario_fuzzer/scenario_fuzzer.dict
    LIBRARIES lux_cli_scenario)
endif()

if(TARGET lux::desktop_ui)
  lux_add_fuzz_target(
    NAME caption_font_fuzzer
    SOURCES caption_font_fuzzer/caption_font_fuzzer.cc
    CORPUS caption_font_fuzzer/corpus
    LIBRARIES lux::desktop_ui)
endif()

if(TARGET penumbra::desktop_http_range)
  lux_add_fuzz_target(
    NAME http_content_range_fuzzer
    SOURCES http_content_range_fuzzer/http_content_range_fuzzer.cc
    CORPUS http_content_range_fuzzer/corpus
    LIBRARIES penumbra::desktop_http_range)
endif()

if(LUX_FUZZING)
  lux_add_fuzz_target(
    NAME ffmpeg_decoder_fuzzer
    SOURCES ffmpeg_decoder_fuzzer/ffmpeg_decoder_fuzzer.cc
    CORPUS ffmpeg_decoder_fuzzer/corpus
    LIBRARIES penumbra_ffmpeg_fuzz_decode)
endif()

lux_add_fuzz_target(
  NAME hdr_sei_fuzzer
  SOURCES hdr_sei_fuzzer/hdr_sei_fuzzer.cc
  CORPUS hdr_sei_fuzzer/corpus
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME cea_decoder_fuzzer
  SOURCES cea_decoder_fuzzer/cea_decoder_fuzzer.cc
  CORPUS cea_decoder_fuzzer/corpus
  LIBRARIES umbra::text)

lux_add_fuzz_target(
  NAME error_detail_fuzzer
  SOURCES error_detail_fuzzer/error_detail_fuzzer.cc
  CORPUS error_detail_fuzzer/corpus
  DICT error_detail_fuzzer/error_detail_fuzzer.dict
  LIBRARIES umbra::base absl::cord)

lux_add_fuzz_target(
  NAME steering_manifest_fuzzer
  SOURCES steering_manifest_fuzzer/steering_manifest_fuzzer.cc
  CORPUS steering_manifest_fuzzer/corpus
  LIBRARIES umbra::fetch)

lux_add_fuzz_target(
  NAME mp4_demuxer_fuzzer
  SOURCES mp4_demuxer_fuzzer/mp4_demuxer_fuzzer.cc
  CORPUS mp4_demuxer_fuzzer/corpus
  DICT mp4_demuxer_fuzzer/mp4_demuxer_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME packed_audio_demuxer_fuzzer
  SOURCES packed_audio_demuxer_fuzzer/packed_audio_demuxer_fuzzer.cc
  CORPUS packed_audio_demuxer_fuzzer/corpus
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME fmp4_fragment_fuzzer
  SOURCES fmp4_fragment_fuzzer/fmp4_fragment_fuzzer.cc
  CORPUS fmp4_fragment_fuzzer/corpus
  DICT fmp4_fragment_fuzzer/fmp4_fragment_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME ts_demuxer_fuzzer
  SOURCES ts_demuxer_fuzzer/ts_demuxer_fuzzer.cc
  CORPUS ts_demuxer_fuzzer/corpus
  DICT ts_demuxer_fuzzer/ts_demuxer_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME ts_psi_fuzzer
  SOURCES ts_psi_fuzzer/ts_psi_fuzzer.cc
  CORPUS ts_psi_fuzzer/corpus
  DICT ts_psi_fuzzer/ts_psi_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME ebml_fuzzer
  SOURCES ebml_fuzzer/ebml_fuzzer.cc
  CORPUS ebml_fuzzer/corpus
  DICT ebml_fuzzer/ebml_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME mkv_demuxer_fuzzer
  SOURCES mkv_demuxer_fuzzer/mkv_demuxer_fuzzer.cc
  CORPUS mkv_demuxer_fuzzer/corpus
  DICT mkv_demuxer_fuzzer/mkv_demuxer_fuzzer.dict
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME manifest_fuzzer
  SOURCES manifest_fuzzer/manifest_fuzzer.cc
  CORPUS manifest_fuzzer/corpus
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME dash_mpd_fuzzer
  SOURCES dash_mpd_fuzzer/dash_mpd_fuzzer.cc
  CORPUS dash_mpd_fuzzer/corpus
  DICT dash_mpd_fuzzer/dash_mpd_fuzzer.dict
  LIBRARIES umbra::manifest)
target_include_directories(dash_mpd_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(dash_mpd_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
endif()

lux_add_fuzz_target(
  NAME dash_duration_fuzzer
  SOURCES dash_duration_fuzzer/dash_duration_fuzzer.cc
  CORPUS dash_duration_fuzzer/corpus
  LIBRARIES umbra::manifest)
target_include_directories(dash_duration_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(dash_duration_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
endif()

lux_add_fuzz_target(
  NAME dash_template_fuzzer
  SOURCES dash_template_fuzzer/dash_template_fuzzer.cc
  CORPUS dash_template_fuzzer/corpus
  DICT dash_template_fuzzer/dash_template_fuzzer.dict
  LIBRARIES umbra::manifest)
target_include_directories(dash_template_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(dash_template_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
endif()

lux_add_fuzz_target(
  NAME dash_index_resolver_fuzzer
  SOURCES dash_index_resolver_fuzzer/dash_index_resolver_fuzzer.cc
  CORPUS fmp4_fragment_fuzzer/corpus
  LIBRARIES umbra::pipeline)

lux_add_fuzz_target(
  NAME dash_mpd_update_fuzzer
  SOURCES dash_mpd_update_fuzzer/dash_mpd_update_fuzzer.cc
  CORPUS dash_mpd_update_fuzzer/corpus
  DICT dash_mpd_update_fuzzer/dash_mpd_update_fuzzer.dict
  LIBRARIES umbra::manifest)
target_include_directories(dash_mpd_update_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(dash_mpd_update_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
endif()

lux_add_fuzz_target(
  NAME hls_playlist_fuzzer
  SOURCES hls_playlist_fuzzer/hls_playlist_fuzzer.cc
  CORPUS hls_playlist_fuzzer/corpus
  DICT hls_playlist_fuzzer/hls_playlist_fuzzer.dict
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME hls_attribute_list_fuzzer
  SOURCES hls_attribute_list_fuzzer/hls_attribute_list_fuzzer.cc
  CORPUS hls_attribute_list_fuzzer/corpus
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME hls_variable_substitution_fuzzer
  SOURCES hls_variable_substitution_fuzzer/hls_variable_substitution_fuzzer.cc
  CORPUS hls_variable_substitution_fuzzer/corpus
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME hls_packed_audio_id3_fuzzer
  SOURCES hls_packed_audio_id3_fuzzer/hls_packed_audio_id3_fuzzer.cc
  CORPUS hls_packed_audio_id3_fuzzer/corpus
  LIBRARIES umbra::demux)

lux_add_fuzz_target(
  NAME hls_aes128_decrypt_fuzzer
  SOURCES hls_aes128_decrypt_fuzzer/hls_aes128_decrypt_fuzzer.cc
  CORPUS hls_aes128_decrypt_fuzzer/corpus
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME hls_playlist_update_fuzzer
  SOURCES hls_playlist_update_fuzzer/hls_playlist_update_fuzzer.cc
  CORPUS hls_playlist_update_fuzzer/corpus
  LIBRARIES umbra::manifest)

lux_add_fuzz_target(
  NAME vast_parser_fuzzer
  SOURCES vast_parser_fuzzer/vast_parser_fuzzer.cc
  CORPUS vast_parser_fuzzer/corpus
  DICT vast_parser_fuzzer/vast_parser_fuzzer.dict
  LIBRARIES umbra::ads)
target_include_directories(vast_parser_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
if(LUX_FUZZING)
  target_include_directories(vast_parser_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
endif()

lux_add_fuzz_target(
  NAME vast_macro_fuzzer
  SOURCES vast_macro_fuzzer/vast_macro_fuzzer.cc
  CORPUS vast_macro_fuzzer/corpus
  DICT vast_macro_fuzzer/vast_macro_fuzzer.dict
  LIBRARIES umbra::ads)
target_include_directories(vast_macro_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
if(LUX_FUZZING)
  target_include_directories(vast_macro_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
endif()

lux_add_fuzz_target(
  NAME vmap_parser_fuzzer
  SOURCES vmap_parser_fuzzer/vmap_parser_fuzzer.cc
  CORPUS vmap_parser_fuzzer/corpus
  DICT vmap_parser_fuzzer/vmap_parser_fuzzer.dict
  LIBRARIES umbra::ads)
target_include_directories(vmap_parser_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
if(LUX_FUZZING)
  target_include_directories(vmap_parser_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
endif()

lux_add_fuzz_target(
  NAME settings_value_parser_fuzzer
  SOURCES settings_value_parser_fuzzer/settings_value_parser_fuzzer.cc
  CORPUS settings_value_parser_fuzzer/corpus
  DICT settings_value_parser_fuzzer/settings_value_parser_fuzzer.dict
  LIBRARIES umbra::settings)

lux_add_fuzz_target(
  NAME url_parser_fuzzer
  SOURCES url_parser_fuzzer/url_parser_fuzzer.cc
  CORPUS url_parser_fuzzer/corpus
  DICT url_parser_fuzzer/url_parser_fuzzer.dict
  LIBRARIES umbra::source)

lux_add_fuzz_target(
  NAME cmsd_parser_fuzzer
  SOURCES cmsd_parser_fuzzer/cmsd_parser_fuzzer.cc
  CORPUS cmsd_parser_fuzzer/corpus
  DICT cmsd_parser_fuzzer/cmsd_parser_fuzzer.dict
  LIBRARIES umbra::source)

lux_add_fuzz_target(
  NAME ttml_parser_fuzzer
  SOURCES ttml_parser_fuzzer/ttml_parser_fuzzer.cc
  CORPUS ttml_parser_fuzzer/corpus
  DICT ttml_parser_fuzzer/ttml_parser_fuzzer.dict
  LIBRARIES umbra::text)

lux_add_fuzz_target(
  NAME source_sniffer_fuzzer
  SOURCES source_sniffer_fuzzer/source_sniffer_fuzzer.cc
  CORPUS source_sniffer_fuzzer/corpus
  LIBRARIES umbra::source)

lux_add_fuzz_target(
  NAME abr_trace_fuzzer
  SOURCES abr_trace_fuzzer/abr_trace_fuzzer.cc
    ../umbra/abr/simulator.cc
  CORPUS abr_trace_fuzzer/corpus
  LIBRARIES umbra::abr umbra::base_test_support)

lux_add_fuzz_target(
  NAME srt_parser_fuzzer
  SOURCES srt_parser_fuzzer/srt_parser_fuzzer.cc
  CORPUS srt_parser_fuzzer/corpus
  DICT srt_parser_fuzzer/srt_parser_fuzzer.dict
  LIBRARIES umbra::player)

lux_add_fuzz_target(
  NAME webvtt_fuzzer
  SOURCES webvtt_fuzzer/webvtt_fuzzer.cc
  CORPUS webvtt_fuzzer/corpus
  DICT webvtt_fuzzer/webvtt_fuzzer.dict
  LIBRARIES umbra::player)

if(LUX_FUZZ_CANARIES)
  foreach(_kind IN ITEMS crash leak oom timeout)
    lux_add_fuzz_canary(${_kind}
      SOURCES canary/${_kind}_canary.cc
      CORPUS canary/corpus)
  endforeach()
endif()

if(TARGET penumbra::web_mse)
  lux_add_fuzz_target(
    NAME mp4_fragment_muxer_fuzzer
    SOURCES mp4_fragment_muxer_fuzzer/mp4_fragment_muxer_fuzzer.cc
    CORPUS mp4_fragment_muxer_fuzzer/corpus
    LIBRARIES penumbra::web_mse)
endif()
