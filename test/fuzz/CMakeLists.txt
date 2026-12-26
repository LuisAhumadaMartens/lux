lux_add_fuzz_target(
  NAME ass_parser_fuzzer
  SOURCES ass_parser_fuzzer/ass_parser_fuzzer.cc
  CORPUS ass_parser_fuzzer/corpus ass_parser_fuzzer/regressions
  DICT ass_parser_fuzzer/ass_parser_fuzzer.dict
  LIBRARIES umbra::player)

lux_add_fuzz_target(
  NAME byte_reader_fuzzer
  SOURCES byte_reader_fuzzer/byte_reader_fuzzer.cc
  CORPUS byte_reader_fuzzer/corpus byte_reader_fuzzer/regressions
  DICT byte_reader_fuzzer/byte_reader_fuzzer.dict
  LIBRARIES umbra::base)

lux_add_fuzz_target(
  NAME der_reader_fuzzer
  SOURCES der_reader_fuzzer/der_reader_fuzzer.cc
  CORPUS der_reader_fuzzer/corpus
  LIBRARIES umbra::base)

lux_add_fuzz_target(
  NAME x509_certificate_fuzzer
  SOURCES x509_certificate_fuzzer/x509_certificate_fuzzer.cc
  CORPUS x509_certificate_fuzzer/corpus
  LIBRARIES umbra::base)

lux_add_fuzz_target(
  NAME timestamp_token_fuzzer
  SOURCES timestamp_token_fuzzer/timestamp_token_fuzzer.cc
  CORPUS timestamp_token_fuzzer/corpus
  LIBRARIES umbra::base)

lux_add_fuzz_target(
  NAME clear_key_fuzzer
  SOURCES clear_key_fuzzer/clear_key_fuzzer.cc
  CORPUS clear_key_fuzzer/corpus
  LIBRARIES umbra::drm_license)

lux_add_fuzz_target(
  NAME license_response_fuzzer
  SOURCES license_response_fuzzer/license_response_fuzzer.cc
  CORPUS license_response_fuzzer/corpus
  LIBRARIES umbra::drm_license umbra::fetch)

lux_add_fuzz_target(
  NAME codec_config_fuzzer
  SOURCES codec_config_fuzzer/codec_config_fuzzer.cc
  CORPUS codec_config_fuzzer/corpus
  DICT codec_config_fuzzer/codec_config_fuzzer.dict
  LIBRARIES umbra::codec)

lux_add_fuzz_target(
  NAME picture_guard_fuzzer
  SOURCES picture_guard_fuzzer/picture_guard_fuzzer.cc
  CORPUS picture_guard_fuzzer/corpus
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
    CORPUS ffmpeg_decoder_fuzzer/corpus ffmpeg_decoder_fuzzer/regressions
    LIBRARIES penumbra_ffmpeg_fuzz_decode)
endif()

if(TARGET penumbra::desktop_crypto)
  lux_add_fuzz_target(
    NAME crypto_signature_fuzzer
    SOURCES crypto_signature_fuzzer/crypto_signature_fuzzer.cc
    CORPUS crypto_signature_fuzzer/corpus
    LIBRARIES penumbra::desktop_crypto)
endif()

if(TARGET penumbra::desktop_udp)
  lux_add_fuzz_target(
    NAME udp_rtp_fuzzer
    SOURCES udp_rtp_fuzzer/udp_rtp_fuzzer.cc
    CORPUS udp_rtp_fuzzer/corpus
    LIBRARIES penumbra::desktop_udp)
endif()

if(TARGET penumbra::desktop_srt)
  lux_add_fuzz_target(
    NAME srt_url_fuzzer
    SOURCES srt_url_fuzzer/srt_url_fuzzer.cc
    CORPUS srt_url_fuzzer/corpus
    LIBRARIES penumbra::desktop_srt)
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
  NAME rtp_packet_fuzzer
  SOURCES rtp_packet_fuzzer/rtp_packet_fuzzer.cc
  CORPUS rtp_packet_fuzzer/corpus
  LIBRARIES penumbra::protocol)

lux_add_fuzz_target(
  NAME rtmp_stream_fuzzer
  SOURCES rtmp_stream_fuzzer/rtmp_stream_fuzzer.cc
  CORPUS rtmp_stream_fuzzer/corpus rtmp_stream_fuzzer/regressions
  LIBRARIES penumbra::protocol)

lux_add_fuzz_target(
  NAME rtp_depacketiser_fuzzer
  SOURCES rtp_depacketiser_fuzzer/rtp_depacketiser_fuzzer.cc
  CORPUS rtp_depacketiser_fuzzer/corpus
  LIBRARIES penumbra::protocol)

lux_add_fuzz_target(
  NAME rtsp_message_fuzzer
  SOURCES rtsp_message_fuzzer/rtsp_message_fuzzer.cc
  CORPUS rtsp_message_fuzzer/corpus
  LIBRARIES penumbra::protocol)

lux_add_fuzz_target(
  NAME steering_manifest_fuzzer
  SOURCES steering_manifest_fuzzer/steering_manifest_fuzzer.cc
  CORPUS steering_manifest_fuzzer/corpus
  LIBRARIES umbra::fetch)

set(_theme_index "${PROJECT_SOURCE_DIR}/themes/index.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${_theme_index}")
file(READ "${_theme_index}" _theme_index_json)
string(JSON _theme_count LENGTH "${_theme_index_json}" themes)
math(EXPR _theme_last "${_theme_count} - 1")
set(_official_themes "")
set(_official_theme_names "")
set(_official_theme_art "")
set(_official_theme_files "")
set(_theme_seeds "")
set(_theme_seed_directory "${CMAKE_CURRENT_BINARY_DIR}/theme_bundle_seeds")
file(MAKE_DIRECTORY "${_theme_seed_directory}")
foreach(_index RANGE ${_theme_last})
  string(JSON _path GET "${_theme_index_json}" themes ${_index} path)
  set(_theme "${PROJECT_SOURCE_DIR}/themes/${_path}")
  list(APPEND _official_themes "${_theme}")
  list(APPEND _official_theme_names "${_path}")
  foreach(_art IN ITEMS icons decorations)
    if(IS_DIRECTORY "${_theme}/${_art}")
      list(APPEND _official_theme_art "${_theme}/${_art}")
    endif()
  endforeach()
  file(GLOB_RECURSE _files CONFIGURE_DEPENDS "${_theme}/*")
  list(APPEND _official_theme_files ${_files})
  list(APPEND _theme_seeds "${_theme_seed_directory}/${_path}.seed")
endforeach()

add_executable(theme_bundle_seed_packer theme_bundle_fuzzer/pack_seeds.cc)
target_link_libraries(theme_bundle_seed_packer PRIVATE umbra::theme)
target_include_directories(theme_bundle_seed_packer PRIVATE
  "${PROJECT_SOURCE_DIR}")
lux_target_options(theme_bundle_seed_packer)
add_custom_command(
  OUTPUT ${_theme_seeds}
  COMMAND theme_bundle_seed_packer "${PROJECT_SOURCE_DIR}/themes"
    ${_official_theme_names}
  WORKING_DIRECTORY "${_theme_seed_directory}"
  DEPENDS theme_bundle_seed_packer ${_official_theme_files}
  VERBATIM)
add_custom_target(theme_bundle_seeds DEPENDS ${_theme_seeds})

lux_add_fuzz_target(
  NAME theme_bundle_fuzzer
  SOURCES theme_bundle_fuzzer/theme_bundle_fuzzer.cc
  CORPUS theme_bundle_fuzzer/corpus "${_theme_seed_directory}"
  LIBRARIES umbra::theme)
foreach(_target IN ITEMS theme_bundle_fuzzer theme_bundle_fuzzer_replay)
  if(TARGET ${_target})
    add_dependencies(${_target} theme_bundle_seeds)
  endif()
endforeach()

if(TARGET lux_theme_tool)
  lux_add_fuzz_target(
    NAME lottie_import_fuzzer
    SOURCES lottie_import_fuzzer/lottie_import_fuzzer.cc
    CORPUS lottie_import_fuzzer/corpus
    LIBRARIES lux_theme_tool umbra::theme)
endif()

lux_add_fuzz_target(
  NAME theme_colour_fuzzer
  SOURCES theme_colour_fuzzer/theme_colour_fuzzer.cc
  CORPUS theme_colour_fuzzer/corpus
  LIBRARIES umbra::theme)

if(TARGET umbra::theme_font_sanitiser)
  lux_add_fuzz_target(
    NAME theme_font_fuzzer
    SOURCES theme_font_fuzzer/theme_font_fuzzer.cc
    CORPUS theme_font_fuzzer/corpus
    LIBRARIES umbra::theme_font_sanitiser)
endif()

lux_add_fuzz_target(
  NAME theme_compiled_fuzzer
  SOURCES theme_compiled_fuzzer/theme_compiled_fuzzer.cc
  CORPUS theme_compiled_fuzzer/corpus
  LIBRARIES umbra::theme_runtime)

lux_add_fuzz_target(
  NAME theme_manifest_fuzzer
  SOURCES theme_manifest_fuzzer/theme_manifest_fuzzer.cc
  CORPUS theme_manifest_fuzzer/corpus ${_official_themes}
    ../../design/contract/corpus
  LIBRARIES umbra::theme)

lux_add_fuzz_target(
  NAME theme_svg_fuzzer
  SOURCES theme_svg_fuzzer/theme_svg_fuzzer.cc
  CORPUS theme_svg_fuzzer/corpus ${_official_theme_art}
  LIBRARIES umbra::theme)

lux_add_fuzz_target(
  NAME theme_resolver_fuzzer
  SOURCES theme_resolver_fuzzer/theme_resolver_fuzzer.cc
  CORPUS theme_resolver_fuzzer/corpus ${_official_themes}
    ../../design/contract/corpus
  LIBRARIES umbra::theme)
if(LUX_FUZZING)
  foreach(_target IN ITEMS umbra_base umbra_theme
      umbra_theme_icons umbra_theme_runtime)
    target_compile_options(${_target} PRIVATE -O1)
  endforeach()
endif()
foreach(_target IN ITEMS theme_resolver_fuzzer theme_resolver_fuzzer_replay)
  if(TARGET ${_target})
    target_compile_definitions(${_target} PRIVATE
      LUX_FUZZ_OFFICIAL_THEMES="${PROJECT_SOURCE_DIR}/themes"
      LUX_FUZZ_CORPUS_THEME="${PROJECT_SOURCE_DIR}/design/contract/corpus/base")
  endif()
endforeach()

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
  NAME flv_demuxer_fuzzer
  SOURCES flv_demuxer_fuzzer/flv_demuxer_fuzzer.cc
  CORPUS flv_demuxer_fuzzer/corpus
  DICT flv_demuxer_fuzzer/flv_demuxer_fuzzer.dict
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
  NAME scte35_fuzzer
  SOURCES scte35_fuzzer/scte35_fuzzer.cc
  CORPUS scte35_fuzzer/corpus
  DICT scte35_fuzzer/scte35_fuzzer.dict
  LIBRARIES umbra::manifest)
target_include_directories(scte35_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(scte35_fuzzer PRIVATE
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
  NAME mp4_protection_fuzzer
  SOURCES mp4_protection_fuzzer/mp4_protection_fuzzer.cc
  CORPUS mp4_protection_fuzzer/corpus
  LIBRARIES umbra::demux umbra::manifest)
target_include_directories(mp4_protection_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
if(LUX_FUZZING)
  target_include_directories(mp4_protection_fuzzer PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/manifest/internal_include")
endif()

lux_add_fuzz_target(
  NAME hls_sample_aes_fuzzer
  SOURCES hls_sample_aes_fuzzer/hls_sample_aes_fuzzer.cc
  CORPUS hls_sample_aes_fuzzer/corpus
  LIBRARIES umbra::drm_license umbra::demux)

lux_add_fuzz_target(
  NAME hls_delta_playlist_fuzzer
  SOURCES hls_delta_playlist_fuzzer/hls_delta_playlist_fuzzer.cc
  CORPUS hls_delta_playlist_fuzzer/corpus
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
  NAME interstitial_asset_list_fuzzer
  SOURCES interstitial_asset_list_fuzzer/interstitial_asset_list_fuzzer.cc
  CORPUS interstitial_asset_list_fuzzer/corpus
  DICT interstitial_asset_list_fuzzer/interstitial_asset_list_fuzzer.dict
  LIBRARIES umbra::ads umbra::manifest umbra::settings)
target_include_directories(interstitial_asset_list_fuzzer_replay PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
if(LUX_FUZZING)
  target_include_directories(interstitial_asset_list_fuzzer PRIVATE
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
  NAME png_decoder_fuzzer
  SOURCES png_decoder_fuzzer/png_decoder_fuzzer.cc
  CORPUS png_decoder_fuzzer/corpus
  DICT png_decoder_fuzzer/png_decoder_fuzzer.dict
  LIBRARIES umbra::text)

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
  LIBRARIES umbra::player penumbra::subtitle_charset)

lux_add_fuzz_target(
  NAME vertical_orientation_fuzzer
  SOURCES vertical_orientation_fuzzer/vertical_orientation_fuzzer.cc
  CORPUS vertical_orientation_fuzzer/corpus
  LIBRARIES umbra::text)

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
