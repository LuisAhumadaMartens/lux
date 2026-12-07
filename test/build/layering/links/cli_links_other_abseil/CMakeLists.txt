cmake_minimum_required(VERSION 3.28)
project(LuxLayeringCliLinksOtherAbseil LANGUAGES NONE)
include("${CMAKE_CURRENT_LIST_DIR}/../cli_common.cmake")

layering_fixture_library(absl_strings absl::strings)
target_link_libraries(lux_cli INTERFACE absl::strings)
lux_write_link_graph("${CMAKE_BINARY_DIR}/link-graph.tsv")
