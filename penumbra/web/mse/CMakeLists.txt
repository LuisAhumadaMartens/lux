add_library(penumbra_web_mse STATIC mse_player.cc mp4_fragment_muxer.cc)
add_library(penumbra::web_mse ALIAS penumbra_web_mse)
target_include_directories(penumbra_web_mse PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(penumbra_web_mse
  PUBLIC penumbra::interface absl::status absl::statusor absl::time)
lux_target_options(penumbra_web_mse)
