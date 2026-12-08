add_library(umbra_player_ui STATIC player_ui_adapter.cc caption_frame.cc)
add_library(umbra::player_ui ALIAS umbra_player_ui)
set_target_properties(umbra_player_ui PROPERTIES
  EXPORT_NAME "umbra::player_ui")
target_include_directories(umbra_player_ui PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_include_directories(umbra_player_ui PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../player/internal_include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../observability/internal_include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../pipeline/internal_include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../settings/internal_include")
target_link_libraries(umbra_player_ui
  PUBLIC
    umbra::player
    umbra::ui
  PRIVATE
    umbra::settings
    umbra::caption_preferences
    penumbra::interface
    absl::time)
lux_target_options(umbra_player_ui)
lux_disable_exceptions(umbra_player_ui)
install(TARGETS umbra_player_ui EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
