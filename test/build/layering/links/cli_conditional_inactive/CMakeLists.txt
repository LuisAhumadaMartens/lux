cmake_minimum_required(VERSION 3.28)
project(LuxLayeringCliConditionalInactive LANGUAGES NONE)
include("${CMAKE_CURRENT_LIST_DIR}/../cli_common.cmake")

target_link_libraries(lux_cli INTERFACE
  "$<$<CONFIG:Release>:umbra::player>")
lux_write_link_graph("${CMAKE_BINARY_DIR}/link-graph.tsv")
