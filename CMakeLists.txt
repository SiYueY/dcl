cmake_minimum_required(VERSION 3.22)
project(DCL VERSION 0.1.0 LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(FastDDS)
include(GNUInstallDirs)

if(PROJECT_IS_TOP_LEVEL)
    set(_dclcpp_default_tests ON)
    set(_dclcpp_default_python ON)
    set(_dclcpp_default_install ON)
else()
    set(_dclcpp_default_tests OFF)
    set(_dclcpp_default_python OFF)
    set(_dclcpp_default_install OFF)
endif()
option(DCLCPP_BUILD_TESTS "Build DCL tests" ${_dclcpp_default_tests})
option(DCLCPP_BUILD_PYTHON "Build dclpy Python bindings" ${_dclcpp_default_python})
option(DCLCPP_INSTALL "Enable dclcpp install/export rules" ${_dclcpp_default_install})

dclcpp_find_fastdds()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dclcppVersion.hpp.in"
    "${PROJECT_BINARY_DIR}/include/dclcpp/version.hpp"
    @ONLY)

add_library(dclcpp SHARED
    src/context.cpp
    src/node.cpp
    src/type.cpp
    src/topic.cpp
    src/publisher.cpp
    src/subscriber.cpp
    src/client.cpp
    src/server.cpp
    src/response.cpp
    src/request.cpp
    src/executor.cpp
    src/logger.cpp
    src/qos_profile.cpp
    src/dds/context.cpp
    src/dds/node.cpp
    src/dds/executor.cpp
    src/dds/publisher.cpp
    src/dds/subscriber.cpp
    src/dds/client.cpp
    src/dds/server.cpp
    src/dds/response_future.cpp)
add_library(dclcpp::dclcpp ALIAS dclcpp)

set_target_properties(dclcpp PROPERTIES
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}"
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    INSTALL_RPATH "$ORIGIN/dclcpp/thirdparty")
target_compile_features(dclcpp PUBLIC cxx_std_17)
target_compile_options(dclcpp PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_include_directories(dclcpp PUBLIC
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_options(dclcpp PRIVATE "LINKER:--no-as-needed")
target_link_libraries(dclcpp PUBLIC dclcpp::fastrtps dclcpp::fastcdr)
if(DCLCPP_TINYXML2_LIBRARY)
    target_link_libraries(dclcpp PRIVATE "${DCLCPP_TINYXML2_LIBRARY}")
endif()

if(DCLCPP_BUILD_PYTHON)
    find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)
    if(NOT (Python3_VERSION_MAJOR EQUAL 3 AND
            (Python3_VERSION_MINOR EQUAL 10 OR Python3_VERSION_MINOR EQUAL 12)))
        message(FATAL_ERROR
            "dclpy supports only Python 3.10 and Python 3.12 (found ${Python3_VERSION})")
    endif()
    set(PYBIND11_FINDPYTHON ON)
    find_package(pybind11 CONFIG REQUIRED)
    if(Python3_VERSION_MINOR EQUAL 12 AND pybind11_VERSION VERSION_LESS "2.11")
        message(FATAL_ERROR
            "Python 3.12 requires pybind11 >= 2.11 (found ${pybind11_VERSION}); pass -Dpybind11_DIR=...")
    endif()
    add_subdirectory(python)
endif()

if(DCLCPP_INSTALL)
    include(dclcppInstall)
endif()

if(DCLCPP_BUILD_TESTS)
    include(CTest)
    add_subdirectory(tests)
endif()

if(PROJECT_IS_TOP_LEVEL AND DCLCPP_INSTALL)
    set(CPACK_PACKAGE_NAME "dclcpp")
    set(CPACK_PACKAGE_VENDOR "DCL")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "DCL C++ and Python DDS client library")
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
    set(CPACK_PACKAGE_CONTACT "DCL maintainers")
    set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
    set(CPACK_RESOURCE_FILE_README "${PROJECT_SOURCE_DIR}/README.md")
    set(CPACK_GENERATOR "TGZ;ZIP")
    set(CPACK_PACKAGE_DIRECTORY "${PROJECT_BINARY_DIR}/packages")
    set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
    set(CPACK_ARCHIVE_COMPONENT_INSTALL OFF)

    set(_dclcpp_package_name
        "dclcpp-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
    if(DCLCPP_BUILD_PYTHON)
        string(APPEND _dclcpp_package_name "-py${Python3_VERSION_MAJOR}${Python3_VERSION_MINOR}")
    endif()
    set(CPACK_PACKAGE_FILE_NAME "${_dclcpp_package_name}")

    include(CPack)
    add_custom_target(dclcpp_package_checksums
        COMMAND "${CMAKE_COMMAND}"
            "-DPACKAGE_DIR=${CPACK_PACKAGE_DIRECTORY}"
            -P "${PROJECT_SOURCE_DIR}/cmake/dclcppChecksums.cmake")
endif()
