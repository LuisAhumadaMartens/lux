include("${LUX_SOURCE_DIR}/cmake/LuxLayering.cmake")
set(CMAKE_BUILD_TYPE Debug)

function(layering_fixture_library target name)
  add_library(${target} INTERFACE)
  add_library(${name} ALIAS ${target})
  set_target_properties(${target} PROPERTIES EXPORT_NAME "${name}")
endfunction()

layering_fixture_library(penumbra_interface penumbra::interface)
layering_fixture_library(penumbra_desktop penumbra::desktop)
target_link_libraries(penumbra_desktop INTERFACE penumbra::interface)

layering_fixture_library(umbra_player umbra::player)
target_link_libraries(umbra_player INTERFACE penumbra::interface)

layering_fixture_library(lux_player lux::player)
target_link_libraries(lux_player INTERFACE umbra::player penumbra::desktop)

layering_fixture_library(lux_desktop_ui lux::desktop_ui)
target_link_libraries(lux_desktop_ui INTERFACE umbra::player penumbra::desktop)

layering_fixture_library(absl_strings absl::strings)

add_library(lux_cli INTERFACE)
set_target_properties(lux_cli PROPERTIES EXPORT_NAME "lux-cli")
target_link_libraries(lux_cli INTERFACE lux::player lux::desktop_ui absl::strings)
