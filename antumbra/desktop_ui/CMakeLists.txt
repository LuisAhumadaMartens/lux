find_package(SDL3 CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/LuxEmbedBlob.cmake")

set(_font_source "${CMAKE_CURRENT_BINARY_DIR}/embedded_font.cc")
lux_embed_blob("${_font_source}" "lux/desktop_ui/embedded_font.h"
  "lux::desktop_ui" EmbeddedFontData
  "${CMAKE_CURRENT_SOURCE_DIR}/fonts/Inter-Regular.ttf")

add_library(antumbra_desktop_ui STATIC
  accessibility_publisher.cc
  accessibility_tree.cc
  accessibility_update.cc
  animation.cc
  caption_fonts.cc
  compose.cc
  desktop_theme.cc
  desktop_ui.cc
  desktop_window.cc
  draw_list.cc
  font_face.cc
  font_memory.cc
  glyph_atlas.cc
  icons.cc
  input_translator.cc
  interface_fonts.cc
  layout.cc
  menu_layout.cc
  menu_paint.cc
  motion.cc
  overlay_builder.cc
  playback_pressure.cc
  strings.cc
  style.cc
  system_fallback.cc
  text_shaper.cc
  text_wrap.cc
  theme_animator.cc
  vector_pose.cc
  video_effects.cc
  window_sizing.cc
  "${_font_source}")
add_library(lux::desktop_ui ALIAS antumbra_desktop_ui)
set_target_properties(antumbra_desktop_ui PROPERTIES
  EXPORT_NAME "lux::desktop_ui")
target_include_directories(antumbra_desktop_ui PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(antumbra_desktop_ui
  PUBLIC
    lux::design_tokens
    umbra::player
    umbra::ui
    umbra::player_ui
    umbra::theme_icons
    umbra::theme_runtime
    penumbra::desktop_port
    SDL3::SDL3
    absl::status
    absl::statusor
  PRIVATE
    umbra::base
    umbra::caption_layout
    umbra::caption_preferences
    umbra::embedded_themes
    umbra::settings
    umbra::text_analysis
    umbra::observability
    Freetype::Freetype
    SheenBidi::SheenBidi
    harfbuzz::harfbuzz
    absl::strings)
if(LUX_THEME_RUNTIME_LOADER)
  target_sources(antumbra_desktop_ui PRIVATE runtime_window_theme_store.cc)
  target_link_libraries(antumbra_desktop_ui PRIVATE umbra::theme)
else()
  target_sources(antumbra_desktop_ui PRIVATE window_theme_store.cc)
endif()
if(LUX_BUILD_ADS)
  target_sources(antumbra_desktop_ui PRIVATE desktop_ad_session.cc)
  target_compile_definitions(antumbra_desktop_ui PRIVATE LUX_DESKTOP_ADS)
  target_include_directories(antumbra_desktop_ui PRIVATE
    "${PROJECT_SOURCE_DIR}/umbra/ads/internal_include")
  target_link_libraries(antumbra_desktop_ui PRIVATE umbra::ads_ui)
endif()
if(APPLE)
  target_sources(antumbra_desktop_ui PRIVATE accessibility_bridge_mac.mm
    motion_mac.mm window_sizing_mac.mm)
  set_source_files_properties(accessibility_bridge_mac.mm motion_mac.mm
    window_sizing_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(antumbra_desktop_ui PRIVATE "-framework AppKit")
endif()
lux_target_options(antumbra_desktop_ui)
install(TARGETS antumbra_desktop_ui EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
