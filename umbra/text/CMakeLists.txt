add_library(umbra_caption_layout STATIC caption_avoidance.cc caption_layout.cc)
add_library(umbra::caption_layout ALIAS umbra_caption_layout)
set_target_properties(umbra_caption_layout PROPERTIES
  EXPORT_NAME "umbra::caption_layout")
target_include_directories(umbra_caption_layout PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
lux_target_options(umbra_caption_layout)
lux_disable_exceptions(umbra_caption_layout)
install(TARGETS umbra_caption_layout EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

add_library(umbra_caption_preferences STATIC caption_preferences.cc)
add_library(umbra::caption_preferences ALIAS umbra_caption_preferences)
set_target_properties(umbra_caption_preferences PROPERTIES
  EXPORT_NAME "umbra::caption_preferences")
target_include_directories(umbra_caption_preferences PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_caption_preferences PRIVATE
  umbra::settings penumbra::interface)
lux_target_options(umbra_caption_preferences)
lux_disable_exceptions(umbra_caption_preferences)
install(TARGETS umbra_caption_preferences EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

add_library(umbra_text_analysis STATIC
  layout.cc
  vertical_orientation.cc
  vertical_orientation_table.cc)
add_library(umbra::text_analysis ALIAS umbra_text_analysis)
set_target_properties(umbra_text_analysis PROPERTIES
  EXPORT_NAME "umbra::text_analysis")
target_include_directories(umbra_text_analysis PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_text_analysis PRIVATE
  SheenBidi::SheenBidi
  libunibreak::libunibreak)
lux_target_options(umbra_text_analysis)
lux_disable_exceptions(umbra_text_analysis)
install(TARGETS umbra_text_analysis EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_lux_png_sources png_default_none.cc)
else()
  set(_lux_png_sources png_decoder.cc png_default_native.cc)
endif()
add_library(umbra_text STATIC ${_lux_png_sources} ttml_parser.cc
  ttml_sample.cc)
add_library(umbra::text ALIAS umbra_text)
target_include_directories(umbra_text PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_text PUBLIC
  umbra::text_analysis
  umbra::caption_layout
  umbra::player
  umbra::settings
  penumbra::interface
  PRIVATE
  umbra::caption_preferences
  umbra::base)
lux_target_options(umbra_text)
lux_disable_exceptions(umbra_text)
