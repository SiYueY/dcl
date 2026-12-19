# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)

project(dclcpp VERSION 1.0.0 LANGUAGES CXX)

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)
include(CTest)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(_dclcpp_is_top_level ON)
else()
    set(_dclcpp_is_top_level OFF)
endif()

option(DCLCPP_BUILD_TESTS "Build DCLCPP tests" ${_dclcpp_is_top_level})
option(DCLCPP_INSTALL "Generate install rules for DCLCPP" ${_dclcpp_is_top_level})
set(DCLCPP_EXTRA_PROVIDER_PACKAGES "" CACHE STRING
    "Additional ROSIDL packages to generate C++ DCL providers for")

if(NOT TARGET dmw::dmw)
    find_package(dmw 1.0.0 CONFIG REQUIRED)
endif()
find_package(rcl_interfaces CONFIG REQUIRED)

set(DCLCPP_PROVIDER_GENERATOR "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_cpp_providers.py"
    CACHE FILEPATH "Path to DCLCPP C++ ROSIDL provider generator script" FORCE)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/DclcppProviders.cmake")

add_library(dclcpp SHARED
    src/entity.cpp
    src/context.cpp
    src/node.cpp
    src/logger.cpp
    src/application.cpp
    src/future.cpp
    src/executor.cpp
    src/runtime_entities.cpp
)
add_library(dclcpp::dclcpp ALIAS dclcpp)

set_target_properties(dclcpp PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_compile_definitions(dclcpp PRIVATE DCLCPP_BUILDING_LIBRARY)

target_include_directories(dclcpp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(dclcpp
    PUBLIC
        dmw::dmw
        rcl_interfaces::rcl_interfaces__rosidl_generator_cpp
    PRIVATE
        ${CMAKE_DL_LIBS}
)

target_compile_options(dclcpp PRIVATE -Wall -Wextra -Wpedantic -Werror)

option(DCLCPP_BUILD_STANDARD_PROVIDERS "Generate and build official C++ ROSIDL type-support providers" ON)
set(DCLCPP_HAS_STANDARD_PROVIDERS FALSE)
if(DCLCPP_BUILD_STANDARD_PROVIDERS)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(_dclcpp_ros_prefixes "")
    if(DEFINED ENV{AMENT_PREFIX_PATH} AND NOT "$ENV{AMENT_PREFIX_PATH}" STREQUAL "")
        string(REPLACE ":" ";" _ament_list "$ENV{AMENT_PREFIX_PATH}")
        list(APPEND _dclcpp_ros_prefixes ${_ament_list})
    endif()
    list(APPEND _dclcpp_ros_prefixes ${CMAKE_PREFIX_PATH})
    if(DEFINED ENV{ROS_DISTRO} AND EXISTS "/opt/ros/$ENV{ROS_DISTRO}")
        list(APPEND _dclcpp_ros_prefixes "/opt/ros/$ENV{ROS_DISTRO}")
    endif()
    list(REMOVE_DUPLICATES _dclcpp_ros_prefixes)
    set(_dclcpp_prefix_args "")
    foreach(_p IN LISTS _dclcpp_ros_prefixes)
        if(EXISTS "${_p}/share")
            list(APPEND _dclcpp_prefix_args "--prefix" "${_p}")
        endif()
    endforeach()
    set(_dclcpp_extra_pkg_args "")
    foreach(_pkg IN LISTS DCLCPP_EXTRA_PROVIDER_PACKAGES)
        list(APPEND _dclcpp_extra_pkg_args "--package" "${_pkg}")
    endforeach()
    set(_dclcpp_no_install_arg "")
    if(NOT DCLCPP_INSTALL)
        set(_dclcpp_no_install_arg "--no-install")
    endif()
    set(_dclcpp_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/generated_providers")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_cpp_providers.py"
            --package builtin_interfaces
            --package unique_identifier_msgs
            --package action_msgs
            --package std_msgs
            --package std_srvs
            --package example_interfaces
            --package rcl_interfaces
            ${_dclcpp_extra_pkg_args}
            ${_dclcpp_prefix_args}
            ${_dclcpp_no_install_arg}
            --output "${_dclcpp_gen_dir}"
        RESULT_VARIABLE _dclcpp_gen_rc
    )
    if(NOT _dclcpp_gen_rc EQUAL 0)
        message(FATAL_ERROR "Failed to generate DCLCPP standard C++ ROSIDL providers (rc=${_dclcpp_gen_rc})")
    endif()
    add_subdirectory("${_dclcpp_gen_dir}" "${_dclcpp_gen_dir}")
    set(DCLCPP_HAS_STANDARD_PROVIDERS TRUE)
endif()

if(DCLCPP_INSTALL)
    install(TARGETS dclcpp
        EXPORT dclcppTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    install(DIRECTORY include/dclcpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    install(EXPORT dclcppTargets
        FILE dclcppTargets.cmake
        NAMESPACE dclcpp::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp
    )

    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/dclcppConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/dclcppConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp
    )

    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/dclcppConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/dclcppConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/dclcppConfigVersion.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/DclcppProviders.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_cpp_providers.py
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp
    )
endif()

if(DCLCPP_BUILD_TESTS AND BUILD_TESTING)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-UNDEBUG)
    endif()
    add_executable(dclcpp_admission_ledger_test tests/admission_ledger_test.cpp)
    target_include_directories(dclcpp_admission_ledger_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(dclcpp_admission_ledger_test PRIVATE dclcpp::dclcpp)
    set_target_properties(dclcpp_admission_ledger_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_compile_options(dclcpp_admission_ledger_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME dclcpp.admission_ledger COMMAND dclcpp_admission_ledger_test)
    set_tests_properties(dclcpp.admission_ledger PROPERTIES LABELS "unit;resource" TIMEOUT 30)

    add_executable(dclcpp_core_test tests/core_test.cpp)
    target_link_libraries(dclcpp_core_test PRIVATE dclcpp::dclcpp)
    if(DCLCPP_HAS_STANDARD_PROVIDERS)
        add_dependencies(dclcpp_core_test dclcpp_rcl_interfaces_dcl)
    endif()
    set_target_properties(dclcpp_core_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_compile_options(dclcpp_core_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME dclcpp.core COMMAND dclcpp_core_test)
    set_tests_properties(dclcpp.core PROPERTIES
        ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
        LABELS "unit;s3-01" TIMEOUT 30)

    add_executable(dclcpp_future_executor_test tests/future_executor_test.cpp)
    target_link_libraries(dclcpp_future_executor_test PRIVATE dclcpp::dclcpp)
    if(DCLCPP_HAS_STANDARD_PROVIDERS)
        add_dependencies(dclcpp_future_executor_test dclcpp_rcl_interfaces_dcl)
    endif()
    set_target_properties(dclcpp_future_executor_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_compile_options(dclcpp_future_executor_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME dclcpp.future_executor COMMAND dclcpp_future_executor_test)
    set_tests_properties(dclcpp.future_executor PROPERTIES
        ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
        LABELS "unit;s3-02" TIMEOUT 30)

    # S3-03 typed Topic/Service/Action/Clock/Graph tests (provider linked in test target only)
    find_package(std_msgs CONFIG QUIET)
    find_package(example_interfaces CONFIG QUIET)
    find_package(action_msgs CONFIG QUIET)
    if(std_msgs_FOUND AND example_interfaces_FOUND AND action_msgs_FOUND)
        add_executable(dclcpp_typed_comm_test tests/typed_comm_test.cpp)
        target_link_libraries(dclcpp_typed_comm_test PRIVATE
            dclcpp::dclcpp
            dmw::fastdds_binding
            std_msgs::std_msgs__rosidl_generator_cpp
            example_interfaces::example_interfaces__rosidl_generator_cpp
            action_msgs::action_msgs__rosidl_generator_cpp
        )
        set_target_properties(dclcpp_typed_comm_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
        target_compile_options(dclcpp_typed_comm_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME dclcpp.typed_comm COMMAND dclcpp_typed_comm_test)
        set_tests_properties(dclcpp.typed_comm PROPERTIES
            ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
            LABELS "integration;s3-03" TIMEOUT 45)

        find_package(OpenSSL REQUIRED)
        add_executable(dclcpp_extensions_test tests/extensions_test.cpp)
        target_link_libraries(dclcpp_extensions_test PRIVATE
            dclcpp::dclcpp
            dmw::fastdds_binding
            OpenSSL::Crypto
            std_msgs::std_msgs__rosidl_generator_cpp
            example_interfaces::example_interfaces__rosidl_generator_cpp
            action_msgs::action_msgs__rosidl_generator_cpp
        )
        set_target_properties(dclcpp_extensions_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
        target_compile_options(dclcpp_extensions_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME dclcpp.extensions COMMAND dclcpp_extensions_test)
        set_tests_properties(dclcpp.extensions PROPERTIES
            ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
            LABELS "integration;s3-04" TIMEOUT 45)

        find_package(rclcpp CONFIG QUIET)
        if(rclcpp_FOUND)
            add_executable(dclcpp_ros2_peer_smoke_test tests/ros2_peer_smoke_test.cpp)
            target_link_libraries(dclcpp_ros2_peer_smoke_test PRIVATE
                dclcpp::dclcpp
                dmw::fastdds_binding
                rclcpp::rclcpp
                std_msgs::std_msgs__rosidl_generator_cpp
                std_msgs::std_msgs__rosidl_typesupport_cpp
                example_interfaces::example_interfaces__rosidl_generator_cpp
                example_interfaces::example_interfaces__rosidl_typesupport_cpp
                action_msgs::action_msgs__rosidl_generator_cpp
            )
            set_target_properties(dclcpp_ros2_peer_smoke_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
            target_compile_options(dclcpp_ros2_peer_smoke_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
            add_test(NAME dclcpp.ros2_peer_smoke COMMAND dclcpp_ros2_peer_smoke_test)
            set_tests_properties(dclcpp.ros2_peer_smoke PROPERTIES
                ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4;RMW_IMPLEMENTATION=rmw_fastrtps_cpp;ROS_LOG_DIR=/tmp/dcl_ros_log;ROS_DOMAIN_ID=211"
                LABELS "interop;s3-03" TIMEOUT 45)
        endif()
    endif()

    # Unsupported trait compile-negative check (must fail to compile!)
    add_test(NAME dclcpp.unsupported_trait_negative
        COMMAND ${CMAKE_COMMAND}
            -DCXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DDCLCPP_INCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
            -DDMW_INCLUDE_DIR=$<TARGET_PROPERTY:dmw::dmw,INTERFACE_INCLUDE_DIRECTORIES>
            -DRCL_INTERFACES_INCLUDE_DIR=$<TARGET_PROPERTY:rcl_interfaces::rcl_interfaces__rosidl_generator_cpp,INTERFACE_INCLUDE_DIRECTORIES>
            -DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/tests/compile_negative/unsupported_trait.cpp
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_compile_negative.cmake
    )
    set_tests_properties(dclcpp.unsupported_trait_negative PROPERTIES LABELS "compile-negative;s3-01")

    # Standalone installed package consumer conformance test
    string(REPLACE ";" "|" _dclcpp_prefix_path_encoded "${CMAKE_PREFIX_PATH}")
    add_test(NAME dclcpp.install_consumer
        COMMAND ${CMAKE_COMMAND}
            -DDCLCPP_BUILD_DIR=${CMAKE_BINARY_DIR}
            -DDCLCPP_CONSUMER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_consumer
            -DDCLCPP_CONSUMER_BINARY_DIR=${CMAKE_BINARY_DIR}/package_consumer
            -DDMW_DIR=${dmw_DIR}
            -DRCL_INTERFACES_DIR=${rcl_interfaces_DIR}
            -DDCLCPP_PREFIX_PATH_ENCODED=${_dclcpp_prefix_path_encoded}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_install_consumer.cmake
    )
    set_tests_properties(dclcpp.install_consumer PROPERTIES
        ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
        LABELS "package;s3-01" TIMEOUT 60)

    if(DCLCPP_HAS_STANDARD_PROVIDERS)
        add_executable(dclcpp_contract_closure_test tests/contract_closure_test.cpp)
        target_link_libraries(dclcpp_contract_closure_test PRIVATE
            dclcpp::dclcpp
            dclcpp::std_msgs_dcl
            dclcpp::std_srvs_dcl
            dclcpp::example_interfaces_dcl
            dclcpp::rcl_interfaces_dcl
        )
        set_target_properties(dclcpp_contract_closure_test PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
        target_compile_options(dclcpp_contract_closure_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME dclcpp.contract_closure COMMAND dclcpp_contract_closure_test)
        set_tests_properties(dclcpp.contract_closure PROPERTIES
            ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
            LABELS "integration;contract-closure;c2" TIMEOUT 60)

        add_executable(dclcpp_action_lifetime_test tests/action_lifetime_test.cpp)
        target_link_libraries(dclcpp_action_lifetime_test PRIVATE
            dclcpp::dclcpp
            dclcpp::example_interfaces_dcl
        )
        set_target_properties(dclcpp_action_lifetime_test PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
        target_compile_options(dclcpp_action_lifetime_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME dclcpp.action_lifetime COMMAND dclcpp_action_lifetime_test)
        set_tests_properties(dclcpp.action_lifetime PROPERTIES
            ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
            LABELS "integration;lifetime;action" TIMEOUT 60)

        add_executable(dclcpp_service_topic_resource_test tests/service_topic_resource_test.cpp)
        target_link_libraries(dclcpp_service_topic_resource_test PRIVATE
            dclcpp::dclcpp
            dclcpp::std_msgs_dcl
            dclcpp::example_interfaces_dcl
        )
        set_target_properties(dclcpp_service_topic_resource_test PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
        target_compile_options(dclcpp_service_topic_resource_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
        add_test(NAME dclcpp.service_topic_resource COMMAND dclcpp_service_topic_resource_test)
        set_tests_properties(dclcpp.service_topic_resource PROPERTIES
            ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
            LABELS "integration;resource;lifetime" TIMEOUT 60)
    endif()
endif()
