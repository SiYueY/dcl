cmake_minimum_required(VERSION 3.20)
project(dclpy VERSION 1.0.0 LANGUAGES CXX)

find_package(Python 3.10 COMPONENTS Interpreter Development.Module REQUIRED)
if(Python_VERSION VERSION_GREATER_EQUAL 3.14)
    message(FATAL_ERROR "DCLPY V1 supports CPython 3.10 through 3.13")
endif()
find_package(pybind11 2.9 CONFIG REQUIRED)
find_package(dmw 1.0 CONFIG REQUIRED)
find_package(fastrtps CONFIG REQUIRED)
find_package(fastcdr CONFIG REQUIRED)
set(DCLPY_ROS_PROFILE "humble" CACHE STRING "Frozen ROS interface compatibility profile")
option(DCLPY_ENABLE_DDS_TESTS "Run DCLPY native tests requiring local DDS networking" OFF)
option(DCLPY_BUILD_TESTS "Build DCLPY native contract tests" OFF)
option(DCLPY_BUILD_MFR3DUO_INTERFACES
       "Generate and install mfr3duo_msgs_dclpy and its ROSIDL provider dependencies" OFF)
option(DCLPY_BUILD_STANDARD_INTERFACES
       "Generate and install standard ROSIDL interface providers (std_msgs, std_srvs, example_interfaces, rcl_interfaces)" OFF)
set(DCLPY_INTERFACE_GENERATOR_PYTHON "${Python_EXECUTABLE}" CACHE FILEPATH
    "Python interpreter with rosidl_parser for interface provider generation")
set(DCLPY_MFR3DUO_INTERFACE_PREFIX "" CACHE PATH
    "Install prefix containing share/mfr3duo_msgs; required for DCLPY_BUILD_MFR3DUO_INTERFACES")
set(DCLPY_ROS_INTERFACE_PREFIX "/opt/ros/${DCLPY_ROS_PROFILE}" CACHE PATH
    "ROS 2 prefix containing standard ROSIDL packages for provider generation")

pybind11_add_module(_dclpy NO_EXTRAS src/module.cpp src/error.cpp src/parameter.cpp src/type_support.cpp
    src/context.cpp src/qos.cpp src/entity.cpp src/build_info.cpp
    src/publisher.cpp src/subscription.cpp src/wait_set.cpp src/wait_set_bind.cpp src/native_io.cpp src/native_io_bind.cpp src/service_bind.cpp src/timer.cpp src/graph.cpp src/action.cpp src/extensions.cpp)
target_link_libraries(_dclpy PRIVATE dmw::dmw dmw::fastdds_binding)
target_include_directories(_dclpy PRIVATE include src)
target_compile_features(_dclpy PRIVATE cxx_std_17)
target_compile_options(_dclpy PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_compile_definitions(_dclpy PRIVATE
    DCLPY_VERSION="${PROJECT_VERSION}"
    DCLPY_ROS_PROFILE="${DCLPY_ROS_PROFILE}"
    DCLPY_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    DCLPY_FASTDDS_VERSION="${fastrtps_VERSION}"
    DCLPY_FASTCDR_VERSION="${fastcdr_VERSION}")
set_target_properties(_dclpy PROPERTIES
    INSTALL_RPATH "$<TARGET_FILE_DIR:dmw::dmw>"
    INSTALL_RPATH_USE_LINK_PATH TRUE)
install(TARGETS _dclpy LIBRARY DESTINATION dclpy)
install(DIRECTORY dclpy/ DESTINATION dclpy FILES_MATCHING PATTERN "*.py" PATTERN "*.pyi" PATTERN "py.typed")
install(DIRECTORY include/ DESTINATION include)

set(_dclpy_provider_packages "")
set(_dclpy_provider_prefixes --prefix "${DCLPY_ROS_INTERFACE_PREFIX}")
if(DCLPY_BUILD_MFR3DUO_INTERFACES)
    if(NOT EXISTS "${DCLPY_MFR3DUO_INTERFACE_PREFIX}/share/mfr3duo_msgs")
        message(FATAL_ERROR "DCLPY_MFR3DUO_INTERFACE_PREFIX must contain share/mfr3duo_msgs")
    endif()
    list(APPEND _dclpy_provider_packages mfr3duo_msgs nav_msgs sensor_msgs diagnostic_msgs)
    list(PREPEND _dclpy_provider_prefixes --prefix "${DCLPY_MFR3DUO_INTERFACE_PREFIX}")
endif()
if(DCLPY_BUILD_STANDARD_INTERFACES)
    list(APPEND _dclpy_provider_packages std_msgs std_srvs example_interfaces rcl_interfaces)
endif()
if(_dclpy_provider_packages)
    if(NOT EXISTS "${DCLPY_INTERFACE_GENERATOR_PYTHON}")
        message(FATAL_ERROR "DCLPY_INTERFACE_GENERATOR_PYTHON does not exist")
    endif()
    set(_dclpy_package_args "")
    foreach(_package IN LISTS _dclpy_provider_packages)
        list(APPEND _dclpy_package_args --package "${_package}")
    endforeach()
    # One generation pass owns each canonical package, including common
    # dependencies. Standard and custom options must not duplicate bindings.
    set(DCLPY_GENERATED_INTERFACES_DIR "${CMAKE_CURRENT_BINARY_DIR}/interfaces")
    set(DCLPY_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include" CACHE PATH "DCLPY public binding headers")
    execute_process(
        COMMAND "${DCLPY_INTERFACE_GENERATOR_PYTHON}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/interface_generator/generate.py"
                ${_dclpy_package_args} ${_dclpy_provider_prefixes}
                --output "${DCLPY_GENERATED_INTERFACES_DIR}"
        RESULT_VARIABLE _dclpy_generation_result
        OUTPUT_VARIABLE _dclpy_generation_output
        ERROR_VARIABLE _dclpy_generation_error)
    if(NOT _dclpy_generation_result EQUAL 0)
        message(FATAL_ERROR "DCLPY Provider generation failed:\n${_dclpy_generation_output}${_dclpy_generation_error}")
    endif()
    file(READ "${DCLPY_GENERATED_INTERFACES_DIR}/manifest.json" _dclpy_manifest)
    string(JSON _dclpy_package_count LENGTH "${_dclpy_manifest}" packages)
    math(EXPR _dclpy_last_package "${_dclpy_package_count} - 1")
    foreach(_index RANGE 0 ${_dclpy_last_package})
        string(JSON _package GET "${_dclpy_manifest}" packages ${_index})
        file(GLOB_RECURSE _dclpy_idl CONFIGURE_DEPENDS
             "${DCLPY_ROS_INTERFACE_PREFIX}/share/${_package}/*/*.idl"
             "${DCLPY_MFR3DUO_INTERFACE_PREFIX}/share/${_package}/*/*.idl")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_dclpy_idl})
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/tools/interface_generator/generate.py")
    add_subdirectory("${DCLPY_GENERATED_INTERFACES_DIR}"
                     "${CMAKE_CURRENT_BINARY_DIR}/generated_interfaces")
endif()

if(DCLPY_BUILD_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)
    add_executable(dclpy_operation_budget_test tests/unit/operation_budget_test.cpp)
    target_include_directories(dclpy_operation_budget_test PRIVATE src)
    target_link_libraries(dclpy_operation_budget_test PRIVATE dmw::dmw Threads::Threads)
    target_compile_features(dclpy_operation_budget_test PRIVATE cxx_std_17)
    target_compile_options(dclpy_operation_budget_test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
    add_test(NAME dclpy.operation_budget COMMAND dclpy_operation_budget_test)
    set_tests_properties(dclpy.operation_budget PROPERTIES TIMEOUT 20)
    add_executable(dclpy_owned_sample_budget_test tests/unit/owned_sample_budget_test.cpp)
    target_include_directories(dclpy_owned_sample_budget_test PRIVATE src)
    target_link_libraries(dclpy_owned_sample_budget_test PRIVATE dmw::dmw Threads::Threads)
    target_compile_features(dclpy_owned_sample_budget_test PRIVATE cxx_std_17)
    target_compile_options(dclpy_owned_sample_budget_test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
    add_test(NAME dclpy.owned_sample_budget COMMAND dclpy_owned_sample_budget_test)
    set_tests_properties(dclpy.owned_sample_budget PROPERTIES TIMEOUT 20)
    add_executable(dclpy_entity_test tests/unit/entity_test.cpp)
    target_include_directories(dclpy_entity_test PRIVATE src)
    target_link_libraries(dclpy_entity_test PRIVATE dmw::dmw Threads::Threads)
    target_compile_features(dclpy_entity_test PRIVATE cxx_std_17)
    target_compile_options(dclpy_entity_test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
    add_test(NAME dclpy.entity COMMAND dclpy_entity_test)
    set_tests_properties(dclpy.entity PROPERTIES TIMEOUT 20)
    if(DCLPY_ENABLE_DDS_TESTS)
        add_executable(dclpy_native_io_test tests/unit/native_io_test.cpp
            src/native_io.cpp src/wait_set.cpp src/entity.cpp)
        target_include_directories(dclpy_native_io_test PRIVATE src include ${Python_INCLUDE_DIRS})
        target_link_libraries(dclpy_native_io_test PRIVATE dmw::dmw Threads::Threads)
        set_target_properties(dclpy_native_io_test PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN TRUE)
        target_compile_features(dclpy_native_io_test PRIVATE cxx_std_17)
        target_compile_options(dclpy_native_io_test PRIVATE -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
        add_test(NAME dclpy.native_io COMMAND dclpy_native_io_test)
        set_tests_properties(dclpy.native_io PROPERTIES TIMEOUT 20)
    endif()
endif()
