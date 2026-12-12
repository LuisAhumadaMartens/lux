cmake_minimum_required(VERSION 4.4)

option(LUX_BUILD_TESTS "Build Lux tests" ON)
option(LUX_FFMPEG_PATENT_DECODERS
  "Build FFmpeg patent-pool-covered software decoders" ON)
option(LUX_FUZZING
  "Build libFuzzer executables and fuzz smoke tests (upstream Clang)" OFF)
set(LUX_PORT desktop CACHE STRING
  "Selected Penumbra port: desktop, apple, or none for the portable core only")
set_property(CACHE LUX_PORT PROPERTY STRINGS desktop apple none)
option(LUX_BUILD_APPLE_XCFRAMEWORK
  "Build Apple XCFramework slices from the portable engine" OFF)
set(LUX_APPLE_SLICES
  "ios-arm64;ios-simulator-arm64;tvos-arm64;tvos-simulator-arm64"
  CACHE STRING "Apple XCFramework slices to build")
option(LUX_APPLE_CATALYST "Include the Mac Catalyst slice" OFF)
if(LUX_BUILD_TESTS)
  list(APPEND VCPKG_MANIFEST_FEATURES tests)
  if(LUX_FUZZING)
    list(APPEND VCPKG_MANIFEST_FEATURES decoder-fuzz)
  endif()
endif()
if(LUX_PORT STREQUAL "desktop")
  list(APPEND VCPKG_MANIFEST_FEATURES desktop)
  if(NOT LUX_FFMPEG_PATENT_DECODERS)
    list(APPEND VCPKG_MANIFEST_FEATURES patent-free-ffmpeg)
  endif()
endif()

project(Lux VERSION 0.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(_lux_ci OFF)
if(DEFINED ENV{CI} AND NOT "$ENV{CI}" STREQUAL ""
    AND NOT "$ENV{CI}" STREQUAL "false" AND NOT "$ENV{CI}" STREQUAL "0")
  set(_lux_ci ON)
endif()
option(LUX_WARNINGS_AS_ERRORS "Treat Lux warnings as errors" ${_lux_ci})
option(LUX_BUILD_UI "Build the opt-in headless UI module skeleton" OFF)
option(LUX_BUILD_ADS "Build the opt-in ad scheduling module" OFF)
set(LUX_SANITIZER none CACHE STRING "Sanitizer: none, address (with UBSan), or thread")
set_property(CACHE LUX_SANITIZER PROPERTY STRINGS none address thread)
option(LUX_SANITIZER_CANARIES
  "Build deliberate sanitizer-failure canaries for CI validation" OFF)
option(LUX_CONFORMANCE_ASSETS
  "Run the conformance asset checks, which fetch or generate media on demand" OFF)
option(LUX_CONFORMANCE_LONG_TESTS
  "Run the ten-minute playback evidence tests with conformance assets enabled" OFF)
option(LUX_FUZZ_CANARIES
  "Build deliberate fuzzing-failure canaries for CI validation" OFF)
set(LUX_FUZZ_RUNS 100000 CACHE STRING
  "libFuzzer -runs budget of each fuzz smoke test")
set(LUX_FUZZ_SEED 1 CACHE STRING
  "libFuzzer -seed of each fuzz smoke test")
set(LUX_FUZZ_RSS_LIMIT_MB 2048 CACHE STRING
  "libFuzzer -rss_limit_mb of each fuzz smoke test")
set(LUX_FUZZ_TIMEOUT 10 CACHE STRING
  "libFuzzer -timeout in seconds of each fuzz smoke test")
set(LUX_FUZZ_MAX_TOTAL_TIME 300 CACHE STRING
  "libFuzzer -max_total_time in seconds of each fuzz smoke test")

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux|iOS|tvOS|Emscripten|Windows)$")
  message(FATAL_ERROR "Unsupported CMake system: ${CMAKE_SYSTEM_NAME}.")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  if(LUX_PORT STREQUAL "desktop")
    message(FATAL_ERROR
      "Windows builds the engine only: configure with LUX_PORT=none "
      "(ADR-0031 has no Windows port yet).")
  endif()
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
      OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    message(FATAL_ERROR
      "Windows builds use clang-cl with the MSVC STL (ADR-0031), not "
      "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER}.")
  endif()
  if(NOT LUX_SANITIZER STREQUAL "none")
    message(FATAL_ERROR
      "Sanitizers are not wired for Windows builds yet; ADR-0031 allows at "
      "most AddressSanitizer there.")
  endif()
endif()
if(NOT LUX_PORT MATCHES "^(desktop|apple|none)$")
  message(FATAL_ERROR "Only LUX_PORT=desktop, apple, or none is supported.")
endif()
if(LUX_PORT STREQUAL "apple" AND NOT APPLE)
  message(FATAL_ERROR "LUX_PORT=apple requires an Apple platform.")
endif()
if(NOT LUX_SANITIZER MATCHES "^(none|address|thread)$")
  message(FATAL_ERROR "Unsupported LUX_SANITIZER: ${LUX_SANITIZER}")
endif()
if(LUX_SANITIZER_CANARIES AND NOT LUX_BUILD_TESTS)
  message(FATAL_ERROR "LUX_SANITIZER_CANARIES requires LUX_BUILD_TESTS=ON.")
endif()
if(LUX_CONFORMANCE_ASSETS AND NOT LUX_BUILD_TESTS)
  message(FATAL_ERROR "LUX_CONFORMANCE_ASSETS requires LUX_BUILD_TESTS=ON.")
endif()
if(LUX_SANITIZER_CANARIES AND LUX_SANITIZER STREQUAL "none")
  message(FATAL_ERROR
    "LUX_SANITIZER_CANARIES requires LUX_SANITIZER=address or thread.")
endif()
if(LUX_FUZZING AND NOT LUX_BUILD_TESTS)
  message(FATAL_ERROR "LUX_FUZZING requires LUX_BUILD_TESTS=ON.")
endif()
if(LUX_FUZZING AND NOT LUX_SANITIZER STREQUAL "address")
  message(FATAL_ERROR "LUX_FUZZING requires LUX_SANITIZER=address.")
endif()
if(LUX_FUZZ_CANARIES AND NOT LUX_FUZZING)
  message(FATAL_ERROR "LUX_FUZZ_CANARIES requires LUX_FUZZING=ON.")
endif()

include(cmake/LuxToolchain.cmake)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/emsdk-version.txt"
  LUX_EMSDK_VERSION LIMIT_COUNT 1)
lux_check_toolchain()

find_package(absl CONFIG REQUIRED)
find_package(SheenBidi CONFIG REQUIRED)
find_package(libunibreak CONFIG REQUIRED)
if(NOT DEFINED absl_VERSION OR absl_VERSION STREQUAL "")
  message(FATAL_ERROR
    "The Abseil package must report its version so Lux can export an exact ABI dependency.")
endif()
set(LUX_ABSL_VERSION "${absl_VERSION}")
if(LUX_PORT STREQUAL "desktop")
  set(LUX_PORT_DESKTOP ON)
else()
  set(LUX_PORT_DESKTOP OFF)
endif()
find_package(Threads REQUIRED)

if(LUX_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  find_package(benchmark CONFIG REQUIRED)
  include(GoogleTest)
endif()

include(cmake/LuxTargetOptions.cmake)
include(cmake/LuxFuzz.cmake)
if(LUX_BUILD_TESTS)
  include(cmake/LuxTesting.cmake)
  lux_setup_fuzzing()
endif()
add_subdirectory(penumbra/interface)
add_subdirectory(penumbra/reference_player)
add_subdirectory(penumbra/web/mse)
add_subdirectory(penumbra/web/port)
add_subdirectory(penumbra/web/webcodecs)
if(LUX_PORT STREQUAL "desktop")
  add_subdirectory(penumbra/desktop)
elseif(LUX_PORT STREQUAL "apple")
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 23)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
  set(CMAKE_OBJCXX_EXTENSIONS OFF)
  add_subdirectory(penumbra/apple)
endif()
add_subdirectory(umbra/base)
add_subdirectory(umbra/drm)
add_subdirectory(umbra/settings)
add_subdirectory(umbra/pipeline)
add_subdirectory(umbra/source)
add_subdirectory(umbra/codec)
if(LUX_FUZZING)
  add_subdirectory(penumbra/desktop/decoder_fuzz)
endif()
add_subdirectory(umbra/text)
add_subdirectory(umbra/demux)
add_subdirectory(umbra/manifest)
add_subdirectory(umbra/fetch)
add_subdirectory(umbra/observability)
add_subdirectory(umbra/abr)
add_subdirectory(umbra/player)
if(LUX_BUILD_UI)
  add_subdirectory(umbra/ui)
  add_subdirectory(umbra/player_ui)
endif()
add_subdirectory(umbra/c_api)
if(LUX_APPLE_ARCHIVE_PROBE)
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/lux_apple_archive_probe.c"
    CONTENT "int main(void) { return 0; }\n")
  add_executable(lux_apple_archive_probe EXCLUDE_FROM_ALL
    "${CMAKE_BINARY_DIR}/lux_apple_archive_probe.c")
  target_link_libraries(lux_apple_archive_probe PRIVATE umbra::c_api)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  add_subdirectory(penumbra/web)
  add_subdirectory(web)
endif()
if(LUX_BUILD_ADS OR LUX_BUILD_TESTS)
  add_subdirectory(umbra/ads)
endif()
add_subdirectory(antumbra/design_tokens)
if(LUX_PORT STREQUAL "desktop")
  add_library(lux_player INTERFACE)
  add_library(lux::player ALIAS lux_player)
  set_target_properties(lux_player PROPERTIES EXPORT_NAME "lux::player")
  target_link_libraries(lux_player INTERFACE
    umbra::player penumbra::desktop_port)
  install(TARGETS lux_player EXPORT LuxTargets)
endif()
if(LUX_BUILD_UI AND LUX_PORT STREQUAL "desktop")
  add_subdirectory(antumbra/desktop_ui)
endif()
if(LUX_PORT STREQUAL "desktop")
  add_subdirectory(antumbra/apps/lux-cli)
endif()

if(LUX_BUILD_APPLE_XCFRAMEWORK)
  if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "Apple XCFramework assembly requires a macOS host.")
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_custom_target(lux_apple_xcframework
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/tools/apple/build_xcframework.py"
      --source "${CMAKE_SOURCE_DIR}"
      --build-root "${CMAKE_SOURCE_DIR}/build/apple"
      --vcpkg-root "$ENV{VCPKG_ROOT}"
      --slices "${LUX_APPLE_SLICES}"
      --catalyst "$<BOOL:${LUX_APPLE_CATALYST}>"
    USES_TERMINAL
    VERBATIM)
  enable_testing()
  add_test(NAME apple_xcframework_slices
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/tools/apple/verify_xcframework.py"
      "${CMAKE_SOURCE_DIR}/build/apple/Lux.xcframework"
      "--slices=${LUX_APPLE_SLICES}")
  add_test(NAME apple_icon_bundles
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/tools/apple/icon_bundle.py"
      "${CMAKE_SOURCE_DIR}/build/apple/ui" ${LUX_APPLE_SLICES})
endif()

set(_lux_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/Lux")
configure_package_config_file(cmake/LuxConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/LuxConfig.cmake"
  INSTALL_DESTINATION "${_lux_package_dir}")
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/LuxConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY ExactVersion)
install(EXPORT LuxTargets FILE LuxTargets.cmake
  DESTINATION "${_lux_package_dir}")
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/LuxConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/LuxConfigVersion.cmake"
  DESTINATION "${_lux_package_dir}")

if(LUX_BUILD_TESTS)
  if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
    add_subdirectory(test/wasm)
  else()
    add_subdirectory(test)
  endif()
endif()
