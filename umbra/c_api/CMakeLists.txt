add_library(umbra_c_api STATIC c_api.cc)
add_library(umbra::c_api ALIAS umbra_c_api)
set_target_properties(umbra_c_api PROPERTIES EXPORT_NAME "umbra::c_api")
target_include_directories(umbra_c_api PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_include_directories(umbra_c_api PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/internal_include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../settings/internal_include")
target_link_libraries(umbra_c_api PRIVATE umbra::player umbra::settings)
if(TARGET umbra::player_ui)
  target_sources(umbra_c_api PRIVATE ui_c_api.cc caption_c_api.cc)
  target_link_libraries(umbra_c_api PRIVATE umbra::player_ui umbra::ui)
else()
  target_sources(umbra_c_api PRIVATE ui_c_api_unsupported.cc)
endif()
lux_target_options(umbra_c_api)
lux_disable_exceptions(umbra_c_api)
install(TARGETS umbra_c_api EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
