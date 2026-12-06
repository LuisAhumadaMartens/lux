cmake_minimum_required(VERSION 3.28)
project(LuxLayeringCliAbsent LANGUAGES NONE)
include("${CMAKE_CURRENT_LIST_DIR}/../common.cmake")

lux_write_link_graph("${CMAKE_BINARY_DIR}/link-graph.tsv")
