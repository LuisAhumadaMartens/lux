find_package(Python3 COMPONENTS Interpreter REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/LuxLayering.cmake")
cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}"
  CALL lux_write_link_graph
  "${PROJECT_BINARY_DIR}/layering/link-graph-$<CONFIG>.tsv")

set(_layering_check "${PROJECT_SOURCE_DIR}/tools/layering/check_layering.py")
add_test(NAME layering_include_test
  COMMAND "${Python3_EXECUTABLE}" "${_layering_check}"
    includes --root "${PROJECT_SOURCE_DIR}")
add_test(NAME layering_target_graph_test
  COMMAND "${Python3_EXECUTABLE}" "${_layering_check}"
    links --graph "${PROJECT_BINARY_DIR}/layering/link-graph-$<CONFIG>.tsv")
set_tests_properties(layering_include_test layering_target_graph_test
  PROPERTIES LABELS layering)

add_executable(umbra_wasm_smoke_test
  ../umbra_base_smoke_test.cc
  ../umbra/base/bit_reader_test.cc
  ../umbra/base/byte_reader_test.cc)
target_link_libraries(umbra_wasm_smoke_test PRIVATE
  umbra::base GTest::gtest_main)
lux_target_options(umbra_wasm_smoke_test)
target_compile_options(umbra_wasm_smoke_test PRIVATE -fno-exceptions)
lux_add_test(TARGET umbra_wasm_smoke_test
  TEST_PREFIX "umbra_wasm_smoke_test."
  LABELS unit)

find_program(LUX_NODE_EXECUTABLE NAMES node REQUIRED)
lux_add_test(NAME web_ui_icon_assets_test
  COMMAND "${LUX_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_web_icon_assets.mjs"
    "${PROJECT_SOURCE_DIR}/design/icons/icons.json"
    "${PROJECT_BINARY_DIR}/web/ui/icon-url.mjs"
  LABELS integration)
lux_add_test(NAME web_bindings_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/bindings.test.mjs"
  LABELS unit)
lux_add_test(NAME web_bindings_wasm_test
  COMMAND "${LUX_NODE_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/web/bindings.wasm.test.mjs"
    "$<TARGET_FILE:lux_web_bindings>"
  LABELS integration)
lux_add_test(NAME web_fetch_transport_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/fetch_transport.test.mjs"
  LABELS unit)
lux_add_test(NAME web_source_buffer_queue_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/source_buffer_queue.test.mjs"
  LABELS unit)
lux_add_test(NAME web_media_source_driver_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/media_source_driver.test.mjs"
  LABELS unit)
lux_add_test(NAME web_audio_output_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/audio_output.test.mjs"
  LABELS unit)
lux_add_test(NAME web_canvas_presenter_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/canvas_presenter.test.mjs"
    "${PROJECT_SOURCE_DIR}/web/webcodecs_decoder.test.mjs"
  LABELS unit)
add_executable(web_fetch_http_bridge fetch_http_bridge.cc)
target_link_libraries(web_fetch_http_bridge PRIVATE penumbra::web_http)
target_compile_options(web_fetch_http_bridge PRIVATE -fno-exceptions)
target_link_options(web_fetch_http_bridge PRIVATE
  "-sEXPORTED_FUNCTIONS=['_main','_malloc','_free']"
  "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8']"
  -sNO_EXIT_RUNTIME=1)
set_target_properties(web_fetch_http_bridge PROPERTIES SUFFIX ".mjs")
lux_target_options(web_fetch_http_bridge)
lux_add_test(NAME web_fetch_http_bridge_test
  COMMAND "${CMAKE_COMMAND}" -E env
    "LUX_FETCH_TEST_MODULE=$<TARGET_FILE:web_fetch_http_bridge>"
    "${LUX_NODE_EXECUTABLE}" --test
    "${CMAKE_CURRENT_SOURCE_DIR}/fetch_http_bridge.test.mjs"
  LABELS unit)

set(_conformance "${CMAKE_CURRENT_SOURCE_DIR}/../penumbra_conformance")
add_executable(web_fetch_transport_conformance EXCLUDE_FROM_ALL
  fetch_transport_conformance.cc
  "${_conformance}/conformance_fixture.cc"
  "${_conformance}/control_runner_adapter.cc"
  "${_conformance}/transport_suite.cc")
target_include_directories(web_fetch_transport_conformance PRIVATE
  "${_conformance}/include")
target_link_libraries(web_fetch_transport_conformance PRIVATE
  penumbra::web_http penumbra::web_port umbra::base_test_support GTest::gtest)
target_link_options(web_fetch_transport_conformance PRIVATE
  --no-entry
  -sASYNCIFY
  -sASYNCIFY_STACK_SIZE=65536
  "-sEXPORTED_FUNCTIONS=['_malloc','_free']"
  "-sEXPORTED_RUNTIME_METHODS=['ccall','stringToNewUTF8','UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8']"
  -sNO_EXIT_RUNTIME=1)
set_target_properties(web_fetch_transport_conformance PROPERTIES SUFFIX ".mjs")
lux_target_options(web_fetch_transport_conformance)

lux_add_test(NAME web_bindings_copy_benchmark
  COMMAND "${LUX_NODE_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/web/bindings.copy-benchmark.mjs"
  LABELS benchmark)
lux_add_test(NAME web_bindings_codegen_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/web/generate_bindings.py" --check
  LABELS unit)
