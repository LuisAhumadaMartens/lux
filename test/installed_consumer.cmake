file(REMOVE_RECURSE "${LUX_TEST_DIR}")

set(_prefix "${LUX_TEST_DIR}/prefix")
execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${LUX_BINARY_DIR}"
    --prefix "${_prefix}" --config "${LUX_CONFIG}"
  COMMAND_ERROR_IS_FATAL ANY)
if(DEFINED LUX_EXTRA_HEADERS)
  file(COPY "${LUX_EXTRA_HEADERS}/"
    DESTINATION "${_prefix}/${LUX_INCLUDEDIR}")
endif()
set(_configure
  "${CMAKE_COMMAND}"
  -S "${LUX_CONSUMER_SOURCE_DIR}" -B "${LUX_TEST_DIR}/build"
  -G "${LUX_GENERATOR}"
  -C "${LUX_CONSUMER_CACHE}"
  "-DCMAKE_BUILD_TYPE=${LUX_CONFIG}"
  "-DCMAKE_PREFIX_PATH=${_prefix}"
  "-DLUX_INSTALL_PREFIX=${_prefix}"
  "-DLUX_EXPECT_UI=${LUX_BUILD_UI}"
  "-DLUX_BUILD_ADS=${LUX_BUILD_ADS}"
  "-DLUX_EXPECT_PORT=${LUX_PORT}"
  "-DLUX_LAYERING_ALLOWLIST=${LUX_LAYERING_ALLOWLIST}"
  -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
  -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF)
set(_build
  "${CMAKE_COMMAND}" --build "${LUX_TEST_DIR}/build"
  --config "${LUX_CONFIG}")
if(DEFINED LUX_EXPECT_ABSL_VERSION)
  set(_mismatched "${LUX_TEST_DIR}/mismatched-absl")
  file(MAKE_DIRECTORY "${_mismatched}")
  file(WRITE "${_mismatched}/abslConfig.cmake"
    "message(FATAL_ERROR \"Mismatched Abseil configuration was loaded\")\n")
  include(CMakePackageConfigHelpers)
  write_basic_package_version_file("${_mismatched}/abslConfigVersion.cmake"
    VERSION 0.0.0 COMPATIBILITY ExactVersion)
  list(APPEND _configure
    "-Dabsl_DIR=${_mismatched}"
    "-DCMAKE_IGNORE_PATH=${LUX_PRODUCER_ABSL_DIR}"
    -DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF
    -DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF
    -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF)
  execute_process(COMMAND ${_configure}
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _output)
  message("${_output}")
  if(_result EQUAL 0)
    message(FATAL_ERROR "The installed consumer accepted mismatched Abseil.")
  endif()
  string(REGEX REPLACE "[ \t\r\n]+" " " _normalized_output "${_output}")
  foreach(_expected IN ITEMS "absl" "${LUX_EXPECT_ABSL_VERSION}" "0.0.0"
      "exactly matches requested version" "Set absl_DIR" "rebuild Lux")
    string(FIND "${_normalized_output}" "${_expected}" _diagnostic_at)
    if(_diagnostic_at EQUAL -1)
      message(FATAL_ERROR
        "The consumer did not reject the Abseil version during package lookup: ${_expected}")
    endif()
  endforeach()
  if(EXISTS "${LUX_TEST_DIR}/build/build.ninja")
    message(FATAL_ERROR "The mismatched consumer reached build generation.")
  endif()
  return()
endif()
if(DEFINED LUX_EXPECT_HEADER_FAILURE)
  execute_process(COMMAND ${_configure}
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _output)
  if(_result EQUAL 0)
    execute_process(COMMAND ${_build}
      RESULT_VARIABLE _result
      OUTPUT_VARIABLE _build_output
      ERROR_VARIABLE _build_output)
    string(APPEND _output "${_build_output}")
  endif()
  message("${_output}")
  if(_result EQUAL 0)
    message(FATAL_ERROR
      "The C++20 consumer accepted ${LUX_EXPECT_HEADER_FAILURE}.")
  endif()
  string(FIND "${_output}" "${LUX_EXPECT_HEADER_FAILURE}" _header_at)
  string(FIND "${_output}" "${LUX_EXPECT_DIAGNOSTIC}" _diagnostic_at)
  if(_header_at EQUAL -1 OR _diagnostic_at EQUAL -1)
    message(FATAL_ERROR
      "The C++20 consumer failed, but not on "
      "${LUX_EXPECT_HEADER_FAILURE}: ${LUX_EXPECT_DIAGNOSTIC}.")
  endif()
  return()
endif()
if(DEFINED LUX_REFERENCE_DOXYFILE)
  set(_header_globs "*.h" "*.hpp" "*.hh" "*.hxx")
  file(STRINGS "${LUX_REFERENCE_DOXYFILE}" _reference_inputs
    REGEX "^INPUT[ \t]*=")
  string(REGEX REPLACE "^INPUT[ \t]*=[ \t]*" "" _reference_inputs
    "${_reference_inputs}")
  separate_arguments(_reference_inputs UNIX_COMMAND "${_reference_inputs}")
  if(NOT LUX_BUILD_ADS)
    list(REMOVE_ITEM _reference_inputs umbra/ads/include)
  endif()
  set(_reference_headers "")
  foreach(_input IN LISTS _reference_inputs)
    set(_input_dir "${LUX_SOURCE_DIR}/${_input}")
    list(TRANSFORM _header_globs PREPEND "${_input_dir}/" OUTPUT_VARIABLE _globs)
    file(GLOB_RECURSE _headers RELATIVE "${_input_dir}" ${_globs})
    list(APPEND _reference_headers ${_headers})
  endforeach()
  set(_installed_dir "${_prefix}/${LUX_INCLUDEDIR}")
  list(TRANSFORM _header_globs PREPEND "${_installed_dir}/" OUTPUT_VARIABLE _globs)
  file(GLOB_RECURSE _installed_headers RELATIVE "${_installed_dir}" ${_globs})
  list(SORT _reference_headers)
  list(SORT _installed_headers)
  if(DEFINED LUX_EXPECT_REFERENCE_MISMATCH)
    if(NOT LUX_EXPECT_REFERENCE_MISMATCH IN_LIST _installed_headers
        OR LUX_EXPECT_REFERENCE_MISMATCH IN_LIST _reference_headers)
      message(FATAL_ERROR "The C++ API reference input check accepted "
        "${LUX_EXPECT_REFERENCE_MISMATCH}.")
    endif()
    return()
  endif()
  if(NOT _reference_headers STREQUAL _installed_headers)
    list(JOIN _installed_headers "\n    " _installed_list)
    list(JOIN _reference_headers "\n    " _reference_list)
    message(FATAL_ERROR
      "The C++ API reference must read exactly the installed public headers. "
      "Update INPUT in ${LUX_REFERENCE_DOXYFILE}.\n"
      "  Installed:\n    ${_installed_list}\n"
      "  Reference inputs:\n    ${_reference_list}")
  endif()
endif()
execute_process(COMMAND ${_configure} COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND ${_build} COMMAND_ERROR_IS_FATAL ANY)
execute_process(
  COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${LUX_TEST_DIR}/build"
    --build-config "${LUX_CONFIG}" --output-on-failure --no-tests=error
  COMMAND_ERROR_IS_FATAL ANY)
