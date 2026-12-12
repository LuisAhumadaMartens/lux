add_library(penumbra_web_port STATIC web_port.cc http_byte_stream_provider.cc)
add_library(penumbra::web_port ALIAS penumbra_web_port)
target_include_directories(penumbra_web_port PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(penumbra_web_port
  PUBLIC penumbra::interface penumbra::web_mse penumbra::web_webcodecs
  PRIVATE penumbra::reference_player absl::status absl::statusor absl::strings absl::time)
lux_target_options(penumbra_web_port)
