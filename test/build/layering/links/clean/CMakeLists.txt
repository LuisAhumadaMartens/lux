cmake_minimum_required(VERSION 3.28)
project(LuxLayeringClean LANGUAGES NONE)
include("${CMAKE_CURRENT_LIST_DIR}/../common.cmake")

add_library(Threads::Threads INTERFACE IMPORTED)
set_target_properties(Threads::Threads PROPERTIES
  INTERFACE_LINK_LIBRARIES "-pthread")
add_library(absl::time INTERFACE IMPORTED)
set_target_properties(absl::time PROPERTIES
  INTERFACE_LINK_LIBRARIES "-framework CoreFoundation")
add_library(SDL3::SDL3 INTERFACE IMPORTED)

layering_fixture_library(umbra_helper umbra::helper)
target_link_libraries(umbra_helper INTERFACE
  penumbra::interface absl::time Threads::Threads "-framework CoreFoundation"
  "-Wl,-framework,Security" -pthread -lpthread -lpthreads pthread
  m -lm libm dl -ldl libdl rt -lrt
  librt advapi32 bcrypt cfgmgr32 comdlg32 crypt32 d3d11 d3d12 dxgi dxguid gdi32
  imm32 mfuuid ncrypt ole32 oleaut32 psapi rpcrt4 secur32 setupapi shell32
  shlwapi strmiids user32 usp10 uuid version vfw32 winmm windowscodecs ws2_32
  WindowsApp wsock32 "@cmake_cxx_std")
layering_fixture_library(umbra_engine umbra::engine)
target_link_libraries(umbra_engine INTERFACE umbra::helper)
target_link_libraries(penumbra_desktop INTERFACE
  SDL3::SDL3 "-framework CoreFoundation")

lux_write_link_graph("${CMAKE_BINARY_DIR}/link-graph.tsv")
