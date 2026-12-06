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
lux_add_test(NAME web_bindings_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/bindings.test.mjs"
  LABELS unit)
lux_add_test(NAME web_fetch_transport_test
  COMMAND "${LUX_NODE_EXECUTABLE}" --test
    "${PROJECT_SOURCE_DIR}/web/fetch_transport.test.mjs"
  LABELS unit)
lux_add_test(NAME web_bindings_copy_benchmark
  COMMAND "${LUX_NODE_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/web/bindings.copy-benchmark.mjs"
  LABELS benchmark)
lux_add_test(NAME web_bindings_codegen_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/web/generate_bindings.py" --check
  LABELS unit)
