# SPDX-License-Identifier: Apache-2.0
#
# Reusable helper to generate, compile, and link C++ ROSIDL type-support
# providers for DCLCPP (works both from a source add_subdirectory() build and
# from an installed dclcpp package).
#
# Usage:
#   dclcpp_generate_providers(
#     PACKAGES <pkg1> [<pkg2> ...]
#     OUTPUT_DIR <dir>
#     [PREFIXES <prefix1> ...]
#     [PACKAGE_DIRS <name=dir> ...]
#     [NO_INSTALL]
#   )

function(dclcpp_generate_providers)
    set(options NO_INSTALL)
    set(oneValueArgs OUTPUT_DIR)
    set(multiValueArgs PACKAGES PREFIXES PACKAGE_DIRS)
    cmake_parse_arguments(DCL_GEN "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT DCL_GEN_PACKAGES)
        message(FATAL_ERROR "dclcpp_generate_providers: PACKAGES is required")
    endif()
    if(NOT DCL_GEN_OUTPUT_DIR)
        message(FATAL_ERROR "dclcpp_generate_providers: OUTPUT_DIR is required")
    endif()

    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    set(_generator "")
    if(DEFINED DCLCPP_PROVIDER_GENERATOR AND EXISTS "${DCLCPP_PROVIDER_GENERATOR}")
        set(_generator "${DCLCPP_PROVIDER_GENERATOR}")
    elseif(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/generate_cpp_providers.py")
        set(_generator "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/generate_cpp_providers.py")
    elseif(EXISTS "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/generate_cpp_providers.py")
        set(_generator "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/generate_cpp_providers.py")
    else()
        message(FATAL_ERROR "dclcpp_generate_providers: unable to locate generate_cpp_providers.py")
    endif()

    set(_prefixes ${DCL_GEN_PREFIXES})
    if(DEFINED ENV{AMENT_PREFIX_PATH} AND NOT "$ENV{AMENT_PREFIX_PATH}" STREQUAL "")
        string(REPLACE ":" ";" _ament_list "$ENV{AMENT_PREFIX_PATH}")
        list(APPEND _prefixes ${_ament_list})
    endif()
    list(APPEND _prefixes ${CMAKE_PREFIX_PATH})
    if(DEFINED ENV{ROS_DISTRO} AND EXISTS "/opt/ros/$ENV{ROS_DISTRO}")
        list(APPEND _prefixes "/opt/ros/$ENV{ROS_DISTRO}")
    endif()
    if(_prefixes)
        list(REMOVE_DUPLICATES _prefixes)
    endif()

    set(_args "")
    foreach(_pkg IN LISTS DCL_GEN_PACKAGES)
        list(APPEND _args "--package" "${_pkg}")
    endforeach()
    foreach(_p IN LISTS _prefixes)
        if(EXISTS "${_p}/share")
            list(APPEND _args "--prefix" "${_p}")
        endif()
    endforeach()
    foreach(_pd IN LISTS DCL_GEN_PACKAGE_DIRS)
        list(APPEND _args "--package-dir" "${_pd}")
    endforeach()
    if(DCL_GEN_NO_INSTALL)
        list(APPEND _args "--no-install")
    endif()

    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${_generator}"
            ${_args}
            --output "${DCL_GEN_OUTPUT_DIR}"
        RESULT_VARIABLE _dcl_gen_rc
    )
    if(NOT _dcl_gen_rc EQUAL 0)
        message(FATAL_ERROR
            "dclcpp_generate_providers failed for [${DCL_GEN_PACKAGES}] (rc=${_dcl_gen_rc})")
    endif()

    add_subdirectory("${DCL_GEN_OUTPUT_DIR}" "${DCL_GEN_OUTPUT_DIR}")
endfunction()
