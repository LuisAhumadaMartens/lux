add_library(umbra_drm STATIC drm.cc)
add_library(umbra::drm ALIAS umbra_drm)
set_target_properties(umbra_drm PROPERTIES EXPORT_NAME "umbra::drm")
target_include_directories(umbra_drm PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(umbra_drm PUBLIC umbra::base penumbra::interface)
lux_target_options(umbra_drm)
lux_disable_exceptions(umbra_drm)
install(TARGETS umbra_drm EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
