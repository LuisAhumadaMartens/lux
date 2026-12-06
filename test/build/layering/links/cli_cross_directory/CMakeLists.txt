cmake_minimum_required(VERSION 3.28)
project(LuxLayeringCliCrossDirectory LANGUAGES NONE)
include("${CMAKE_CURRENT_LIST_DIR}/../cli_common.cmake")

add_subdirectory(child)
lux_write_link_graph("${CMAKE_BINARY_DIR}/link-graph.tsv")
