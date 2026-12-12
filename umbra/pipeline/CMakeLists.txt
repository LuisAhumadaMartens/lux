add_library(umbra_pipeline STATIC
  buffer_manager.cc
  delivery_accounting.cc
  dash_index_resolver.cc
  event_queue.cc
  hls_index_resolver.cc
  memory_profile.cc
  media_events.cc
  adaptive_source.cc
  output_conditions_tracker.cc
  progressive_source.cc
  playback_state.cc
  playback_state_machine.cc
  sample_store.cc
  stream_configuration.cc
  track_switch.cc)
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set_property(SOURCE adaptive_source.cc APPEND PROPERTY
    COMPILE_OPTIONS "$<$<CONFIG:Release>:-Os>")
endif()
add_library(umbra::pipeline ALIAS umbra_pipeline)
set_target_properties(umbra_pipeline PROPERTIES EXPORT_NAME "umbra::pipeline")
target_include_directories(umbra_pipeline PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>"
  "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/umbra/player/include>")
target_link_libraries(umbra_pipeline
  PUBLIC
    umbra::base
    penumbra::interface
    umbra::demux
    umbra::source
    umbra::fetch
    umbra::manifest
    umbra::settings
    umbra::abr
    absl::status
    absl::statusor
    umbra::observability
  PRIVATE
    absl::strings)
lux_target_options(umbra_pipeline)
lux_disable_exceptions(umbra_pipeline)
install(TARGETS umbra_pipeline EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
