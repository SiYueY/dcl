# SPDX-License-Identifier: Apache-2.0

set(include_flags "-I${DCLCPP_INCLUDE_DIR}")
foreach(dir IN LISTS DMW_INCLUDE_DIR)
    list(APPEND include_flags "-I${dir}")
endforeach()
foreach(dir IN LISTS RCL_INTERFACES_INCLUDE_DIR)
    list(APPEND include_flags "-I${dir}")
endforeach()

execute_process(
    COMMAND "${CXX_COMPILER}" -std=c++17 -fsyntax-only ${include_flags} "${SOURCE_FILE}"
    RESULT_VARIABLE compile_result
    OUTPUT_VARIABLE compile_stdout
    ERROR_VARIABLE compile_stderr
)

if(compile_result EQUAL 0)
    message(FATAL_ERROR "Compile-negative test unexpectedly succeeded: ${SOURCE_FILE}")
endif()

message(STATUS "Compile-negative test failed to compile as expected (exit ${compile_result})")
