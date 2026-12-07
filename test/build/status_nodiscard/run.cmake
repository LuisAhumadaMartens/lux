foreach(_ignore IN ITEMS OFF ON)
  set(_build "${LUX_TEST_DIR}/${_ignore}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" --fresh -G "${LUX_GENERATOR}"
      -C "${LUX_CONSUMER_CACHE}"
      "-DLUX_SOURCE=${LUX_SOURCE}" "-DLUX_IGNORE_STATUS=${_ignore}"
      -S "${LUX_SOURCE}/test/build/status_nodiscard" -B "${_build}"
    RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "Status fixture configure failed: ${_output}${_error}")
  endif()
  execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_build}"
    RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _error)
  if(_ignore)
    if(_result EQUAL 0 OR NOT "${_output}${_error}" MATCHES
        "ignoring return value|nodiscard")
      message(FATAL_ERROR "Expected unused-result diagnostic: ${_output}${_error}")
    endif()
  elseif(NOT _result EQUAL 0)
    message(FATAL_ERROR "Used-status fixture failed: ${_output}${_error}")
  endif()
endforeach()
