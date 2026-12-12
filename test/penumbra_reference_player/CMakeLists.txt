add_library(frame_stamp_tool_core STATIC frame_stamp_tool.cc)
target_include_directories(frame_stamp_tool_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(frame_stamp_tool_core PUBLIC penumbra::reference_player)
lux_target_options(frame_stamp_tool_core)
add_executable(frame_stamp_tool frame_stamp_tool_main.cc)
target_link_libraries(frame_stamp_tool PRIVATE frame_stamp_tool_core)
lux_target_options(frame_stamp_tool)

add_executable(penumbra_reference_player_test
  audio_continuity_test.cc
  audio_ring_test.cc
  decoder_chain_test.cc
  decoder_selection_test.cc
  frame_stamp_test.cc
  frame_stamp_tool_test.cc
  media_clock_test.cc
  player_test.cc
  portable_audio_converter_test.cc
  presentation_controller_test.cc
  time_stretcher_test.cc
  video_cadence_test.cc
  video_frame_selector_test.cc
  scripted_decoder.cc)
target_include_directories(penumbra_reference_player_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/test")
target_link_libraries(penumbra_reference_player_test PRIVATE
  penumbra::reference_player
  frame_stamp_tool_core
  penumbra_fake_port
  umbra::base_test_support
  GTest::gtest_main)
target_compile_definitions(penumbra_reference_player_test PRIVATE
  "LUX_STAMPED_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/fixtures/web/stamped\"")
lux_target_options(penumbra_reference_player_test)
gtest_discover_tests(penumbra_reference_player_test
  TEST_PREFIX "penumbra_reference_player_test.")

function(lux_collect_link_closure target out)
  set(_pending "${target}")
  set(_seen "")
  while(_pending)
    list(POP_FRONT _pending _item)
    string(REGEX REPLACE "\\$<[A-Z_]+:([^>]*)>" "\\1" _item "${_item}")
    if(_item STREQUAL "" OR _item MATCHES "[$<>]" OR _item IN_LIST _seen)
      continue()
    endif()
    list(APPEND _seen "${_item}")
    if(TARGET "${_item}")
      get_target_property(_aliased "${_item}" ALIASED_TARGET)
      if(_aliased)
        list(APPEND _pending "${_aliased}")
      endif()
      get_target_property(_type "${_item}" TYPE)
      if(NOT _type STREQUAL "INTERFACE_LIBRARY")
        get_target_property(_linked "${_item}" LINK_LIBRARIES)
        if(_linked)
          list(APPEND _pending ${_linked})
        endif()
      endif()
      get_target_property(_interface "${_item}" INTERFACE_LINK_LIBRARIES)
      if(_interface)
        list(APPEND _pending ${_interface})
      endif()
    endif()
  endwhile()
  set(${out} "${_seen}" PARENT_SCOPE)
endfunction()

lux_collect_link_closure(penumbra_reference_player _reference_player_closure)
add_test(NAME penumbra_reference_player_links_no_ffmpeg
  COMMAND "${CMAKE_COMMAND}"
    "-DLIBRARIES=${_reference_player_closure}"
    "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}/penumbra/reference_player"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check_no_ffmpeg.cmake")
set_tests_properties(penumbra_reference_player_links_no_ffmpeg
  PROPERTIES LABELS "unit")
