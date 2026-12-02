# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)

project(dclcpp VERSION 1.0.0 LANGUAGES CXX)

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)
include(CTest)

find_package(dmw 1.0.0 CONFIG REQUIRED)
find_package(rcl_interfaces CONFIG REQUIRED)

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
)

target_compile_options(dclcpp PRIVATE -Wall -Wextra -Wpedantic -Werror)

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
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp
)

if(BUILD_TESTING)
    add_executable(dclcpp_core_test tests/core_test.cpp)
    target_link_libraries(dclcpp_core_test PRIVATE dclcpp::dclcpp)
    set_target_properties(dclcpp_core_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_compile_options(dclcpp_core_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME dclcpp.core COMMAND dclcpp_core_test)
    set_tests_properties(dclcpp.core PROPERTIES
        ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
        LABELS "unit;s3-01" TIMEOUT 30)

    add_executable(dclcpp_future_executor_test tests/future_executor_test.cpp)
    target_link_libraries(dclcpp_future_executor_test PRIVATE dclcpp::dclcpp)
    set_target_properties(dclcpp_future_executor_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_compile_options(dclcpp_future_executor_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_test(NAME dclcpp.future_executor COMMAND dclcpp_future_executor_test)
    set_tests_properties(dclcpp.future_executor PROPERTIES
        ENVIRONMENT "FASTDDS_BUILTIN_TRANSPORTS=UDPv4"
        LABELS "unit;s3-02" TIMEOUT 30)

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
endif()
