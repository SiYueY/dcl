if(NOT DEFINED SOURCE_DIR OR NOT DEFINED COMPILER OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "SOURCE_DIR, COMPILER and WORK_DIR are required")
endif()

file(GLOB_RECURSE _public_headers "${SOURCE_DIR}/include/dclcpp/*.hpp")
if(DEFINED GENERATED_INCLUDE_DIR)
    file(GLOB_RECURSE _generated_headers "${GENERATED_INCLUDE_DIR}/dclcpp/*.hpp")
    list(APPEND _public_headers ${_generated_headers})
endif()
list(SORT _public_headers)
set(_sdk_hits)
foreach(_header IN LISTS _public_headers)
    file(STRINGS "${_header}" _lines)
    set(_line_number 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _line_number "${_line_number} + 1")
        foreach(_pattern IN ITEMS
                "#[ \t]*include[ \t]*[<\"]((fastdds|fastrtps|fastcdr|rclcpp|rcl|rmw|rosidl)/)"
                "eprosima[ \t]*::"
                "DomainParticipant"
                "DataWriter"
                "DataReader"
                "TopicDataType"
                "TypeSupport"
                "SerializedPayload_t")
            if(_line MATCHES "${_pattern}")
                list(APPEND _sdk_hits "${_header}:${_line_number}: ${_line}")
                break()
            endif()
        endforeach()
    endforeach()
endforeach()
if(_sdk_hits)
    string(REPLACE ";" "\n" _report "${_sdk_hits}")
    message(FATAL_ERROR "FAIL public header scan:\n${_report}")
endif()

set(_forbidden_patterns
    "_for_testing"
    "TestBarrier"
    "fault_state"
    "consume_fault"
    "DCLCPP_ENABLE_FAULT_INJECTION"
    "ENABLE_FAULT_INJECTION")
file(GLOB_RECURSE _source_files "${SOURCE_DIR}/src/*.hpp" "${SOURCE_DIR}/src/*.cpp")
list(SORT _source_files)
set(_hook_hits)
set(_boundary_hits)
foreach(_file IN LISTS _source_files)
    file(STRINGS "${_file}" _lines)
    set(_line_number 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _line_number "${_line_number} + 1")
        foreach(_pattern IN LISTS _forbidden_patterns)
            if(_line MATCHES "${_pattern}")
                list(APPEND _hook_hits "${_file}:${_line_number}: ${_line}")
            endif()
        endforeach()
        if(_line MATCHES "#[ \t]*include[ \t]*<dclcpp/([^>]+)>")
            if(NOT CMAKE_MATCH_1 STREQUAL "dds.hpp")
                list(APPEND _boundary_hits "${_file}:${_line_number}: ${_line}")
            endif()
        endif()
    endforeach()
endforeach()
if(_hook_hits)
    string(REPLACE ";" "\n" _report "${_hook_hits}")
    message(FATAL_ERROR "FAIL production test hooks:\n${_report}")
endif()
if(_boundary_hits)
    string(REPLACE ";" "\n" _report "${_boundary_hits}")
    message(FATAL_ERROR "FAIL src dependency boundary (only <dclcpp/dds.hpp> allowed):\n${_report}")
endif()

file(GLOB_RECURSE _headers "${SOURCE_DIR}/include/dclcpp/*.hpp")
list(SORT _headers)
file(MAKE_DIRECTORY "${WORK_DIR}")
set(_include_dirs "-I${SOURCE_DIR}/include")
if(DEFINED GENERATED_INCLUDE_DIR)
    list(APPEND _headers "${GENERATED_INCLUDE_DIR}/dclcpp/version.hpp")
    list(APPEND _include_dirs "-I${GENERATED_INCLUDE_DIR}")
endif()
list(SORT _headers)
set(_header_count 0)
foreach(_header IN LISTS _headers)
    if(_header MATCHES "${SOURCE_DIR}/include/")
        file(RELATIVE_PATH _relative "${SOURCE_DIR}/include" "${_header}")
    else()
        file(RELATIVE_PATH _relative "${GENERATED_INCLUDE_DIR}" "${_header}")
    endif()
    set(_test_file "${WORK_DIR}/header_check_${_header_count}.cpp")
    file(WRITE "${_test_file}" "#include <${_relative}>\nint main() { return 0; }\n")
    execute_process(
        COMMAND "${COMPILER}" -std=c++17 -Wall -Wextra -Wpedantic -Werror
            -fsyntax-only ${_include_dirs} "${_test_file}"
        RESULT_VARIABLE _result
        OUTPUT_VARIABLE _output
        ERROR_VARIABLE _error)
    file(REMOVE "${_test_file}")
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "FAIL header self-contained ${_relative}:\n${_error}")
    endif()
    math(EXPR _header_count "${_header_count} + 1")
endforeach()
message(STATUS
    "PASS quality checks: ${_header_count} headers self-contained, public headers have no SDK/ROS references, src has no test hooks, src only includes <dclcpp/dds.hpp> from public headers")
