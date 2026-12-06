set(LUX_LOG_FLOOR "" CACHE STRING
  "Build-time log floor: verbose, debug, info, warning, error or off. Empty selects verbose for Debug builds and info otherwise.")
set_property(CACHE LUX_LOG_FLOOR PROPERTY STRINGS
  "" verbose debug info warning error off)
option(LUX_TRACE "Compile trace instrumentation into the artifact" ON)

set(_lux_log_floor "${LUX_LOG_FLOOR}")
if(_lux_log_floor STREQUAL "")
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_lux_log_floor verbose)
  else()
    set(_lux_log_floor info)
  endif()
endif()
set(_lux_log_floors verbose debug info warning error off)
list(FIND _lux_log_floors "${_lux_log_floor}" _lux_log_floor_level)
if(_lux_log_floor_level EQUAL -1)
  message(FATAL_ERROR "Unsupported LUX_LOG_FLOOR: ${LUX_LOG_FLOOR}")
endif()
if(LUX_TRACE)
  set(_lux_trace_enabled 1)
else()
  set(_lux_trace_enabled 0)
endif()

add_library(umbra_observability STATIC
  category.cc
  log.cc
  metrics.cc
  statistics_model.cc
  port_sink.cc
  trace.cc)
add_library(umbra::observability ALIAS umbra_observability)
set_target_properties(umbra_observability PROPERTIES
  EXPORT_NAME "umbra::observability")
target_include_directories(umbra_observability PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>"
  "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/umbra/player/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_definitions(umbra_observability PUBLIC
  LUX_LOG_FLOOR_LEVEL=${_lux_log_floor_level}
  LUX_TRACE_ENABLED=${_lux_trace_enabled})
target_link_libraries(umbra_observability
  PUBLIC umbra::base penumbra::interface Threads::Threads)
lux_target_options(umbra_observability)
target_compile_options(umbra_observability PRIVATE -fno-exceptions)
install(TARGETS umbra_observability EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

add_library(umbra_observability_settings STATIC settings_binding.cc)
add_library(umbra::observability_settings ALIAS umbra_observability_settings)
set_target_properties(umbra_observability_settings PROPERTIES
  EXPORT_NAME "umbra::observability_settings")
target_link_libraries(umbra_observability_settings
  PUBLIC umbra::observability umbra::settings)
lux_target_options(umbra_observability_settings)
target_compile_options(umbra_observability_settings PRIVATE -fno-exceptions)
