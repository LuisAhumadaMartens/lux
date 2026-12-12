add_library(penumbra_web_webcodecs STATIC
  canvas_video_sink.cc
  codec_configuration.cc
  frame_output.cc
  output_path.cc
  web_audio_sink.cc
  webcodecs_decoder.cc)
add_library(penumbra::web_webcodecs ALIAS penumbra_web_webcodecs)
target_include_directories(penumbra_web_webcodecs PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(penumbra_web_webcodecs
  PUBLIC penumbra::interface absl::status absl::statusor
  PRIVATE absl::strings)
lux_target_options(penumbra_web_webcodecs)
