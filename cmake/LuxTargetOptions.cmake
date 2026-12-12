function(lux_target_options target)
  target_compile_features(${target} PUBLIC cxx_std_20)
  if(CMAKE_CXX_COMPILER_ID MATCHES "^(AppleClang|Clang|GNU)$")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
      target_compile_options(${target} PRIVATE
        /clang:-Wall /clang:-Wextra /clang:-Wpedantic /clang:-Wthread-safety)
    else()
      target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
      if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
        target_compile_options(${target} PRIVATE
          -Wno-counter-extension "$<$<CONFIG:Release>:-gline-tables-only>")
      endif()
      if(CMAKE_CXX_COMPILER_ID MATCHES "Clang$")
        target_compile_options(${target} PRIVATE
          -Wthread-safety -Wmissing-designated-field-initializers
          -Wunused-member-function)
      endif()
    endif()
    if(LUX_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
    if(LUX_SANITIZER STREQUAL "address")
      set(_sanitizer -fsanitize=address,undefined)
    elseif(LUX_SANITIZER STREQUAL "thread")
      set(_sanitizer -fsanitize=thread)
    endif()
    if(DEFINED _sanitizer)
      target_compile_options(${target} PRIVATE
        ${_sanitizer} -fno-omit-frame-pointer)
      if(LUX_SANITIZER STREQUAL "address")
        target_compile_options(${target} PRIVATE
          -fno-sanitize-recover=undefined)
      endif()
      target_link_options(${target} PUBLIC ${_sanitizer})
    endif()
    if(LUX_FUZZING)
      target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
    endif()
  elseif(LUX_WARNINGS_AS_ERRORS OR NOT LUX_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Warnings-as-errors and sanitizers require Clang or GCC.")
  endif()
endfunction()

function(lux_disable_exceptions target)
  if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(${target} PRIVATE
      "$<$<COMPILE_LANGUAGE:CXX>:/EHs-c->")
    target_compile_definitions(${target} PRIVATE
      "$<$<COMPILE_LANGUAGE:CXX>:_HAS_EXCEPTIONS=0>")
  else()
    target_compile_options(${target} PRIVATE
      "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>")
  endif()
endfunction()
