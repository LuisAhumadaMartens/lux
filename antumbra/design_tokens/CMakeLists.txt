add_library(lux_design_tokens INTERFACE)
add_library(lux::design_tokens ALIAS lux_design_tokens)
set_target_properties(lux_design_tokens PROPERTIES
  EXPORT_NAME "lux::design_tokens")
target_include_directories(lux_design_tokens INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(lux_design_tokens INTERFACE cxx_std_20)
install(TARGETS lux_design_tokens EXPORT LuxTargets)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
