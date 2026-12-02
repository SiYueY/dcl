# SPDX-License-Identifier: Apache-2.0

set(dclcpp_install_prefix "${DCLCPP_BUILD_DIR}/install")

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${DCLCPP_BUILD_DIR}" --prefix "${dclcpp_install_prefix}"
    RESULT_VARIABLE install_res
)
if(NOT install_res EQUAL 0)
    message(FATAL_ERROR "Failed to install dclcpp into staging prefix")
endif()

if(DCLCPP_PREFIX_PATH_ENCODED)
    string(REPLACE "|" ";" _decoded_prefix_path "${DCLCPP_PREFIX_PATH_ENCODED}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            -S "${DCLCPP_CONSUMER_SOURCE_DIR}"
            -B "${DCLCPP_CONSUMER_BINARY_DIR}"
            "-DCMAKE_PREFIX_PATH=${_decoded_prefix_path}"
            "-Ddclcpp_DIR=${dclcpp_install_prefix}/lib/cmake/dclcpp"
            "-Ddmw_DIR=${DMW_DIR}"
            "-Drcl_interfaces_DIR=${RCL_INTERFACES_DIR}"
        RESULT_VARIABLE cfg_res
    )
else()
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            -S "${DCLCPP_CONSUMER_SOURCE_DIR}"
            -B "${DCLCPP_CONSUMER_BINARY_DIR}"
            "-Ddclcpp_DIR=${dclcpp_install_prefix}/lib/cmake/dclcpp"
            "-Ddmw_DIR=${DMW_DIR}"
            "-Drcl_interfaces_DIR=${RCL_INTERFACES_DIR}"
        RESULT_VARIABLE cfg_res
    )
endif()
if(NOT cfg_res EQUAL 0)
    message(FATAL_ERROR "Failed to configure installed dclcpp consumer")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${DCLCPP_CONSUMER_BINARY_DIR}"
    RESULT_VARIABLE build_res
)
if(NOT build_res EQUAL 0)
    message(FATAL_ERROR "Failed to build installed dclcpp consumer")
endif()

execute_process(
    COMMAND "${DCLCPP_CONSUMER_BINARY_DIR}/dclcpp_package_consumer"
    RESULT_VARIABLE run_res
)
if(NOT run_res EQUAL 0)
    message(FATAL_ERROR "Installed dclcpp consumer failed to run")
endif()
