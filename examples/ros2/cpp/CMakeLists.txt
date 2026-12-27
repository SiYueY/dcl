cmake_minimum_required(VERSION 3.22)
project(dcl_ros2_examples LANGUAGES CXX)

find_package(dclcpp CONFIG REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(DCL_ROS_PREFIX "$ENV{DCL_ROS_PREFIX}" CACHE PATH "Target ROS 2 Humble prefix")
if(NOT DCL_ROS_PREFIX)
  set(DCL_ROS_PREFIX "/opt/ros/humble")
endif()

set(DCL_ROSIDL "$ENV{DCL_ROSIDL}" CACHE FILEPATH "rosidl executable")
if(NOT DCL_ROSIDL)
  set(DCL_ROSIDL "${DCL_ROS_PREFIX}/bin/rosidl")
endif()

set(DCL_FASTDDSGEN_JAR "$ENV{DCL_FASTDDSGEN_JAR}" CACHE FILEPATH "Fast DDS-Gen jar")
if(NOT EXISTS "${DCL_ROSIDL}")
  message(FATAL_ERROR "rosidl not found at ${DCL_ROSIDL}; source /opt/ros/humble/setup.bash or set -DDCL_ROSIDL=...")
endif()
if(NOT EXISTS "${DCL_FASTDDSGEN_JAR}")
  message(FATAL_ERROR "fastddsgen.jar not found; set -DDCL_FASTDDSGEN_JAR=/path/to/fastddsgen.jar")
endif()

get_filename_component(DCL_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(DCL_CONVERT_SCRIPT "${DCL_REPO_ROOT}/tools/ros2/convert_ros.py")
set(DCL_EXAMPLE_INTERFACES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../interfaces")

set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(GENERATED_IDL_DIR "${GENERATED_DIR}/idl")
set(GENERATED_CPP_DIR "${GENERATED_DIR}/cpp")

set(GENERATED_FILES
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorld.h"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorld.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorldPubSubTypes.h"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorldPubSubTypes.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoInts.h"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoInts.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoIntsPubSubTypes.h"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoIntsPubSubTypes.cxx")

add_custom_command(
  OUTPUT ${GENERATED_FILES}
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${GENERATED_DIR}"
  COMMAND "${Python3_EXECUTABLE}" "${DCL_CONVERT_SCRIPT}"
    --include-dir "${DCL_EXAMPLE_INTERFACES_DIR}"
    --msg dcl_example_interfaces/msg/HelloWorld.msg
    --srv dcl_example_interfaces/srv/AddTwoInts.srv
    --idl-out "${GENERATED_IDL_DIR}"
    --cpp-out "${GENERATED_CPP_DIR}"
    --rosidl "${DCL_ROSIDL}"
    --fastddsgen-jar "${DCL_FASTDDSGEN_JAR}"
  DEPENDS
    "${DCL_CONVERT_SCRIPT}"
    "${DCL_EXAMPLE_INTERFACES_DIR}/dcl_example_interfaces/msg/HelloWorld.msg"
    "${DCL_EXAMPLE_INTERFACES_DIR}/dcl_example_interfaces/srv/AddTwoInts.srv"
  COMMENT "Generating ROS 2 example types via rosidl translate and fastddsgen -typeros2"
  VERBATIM)

add_custom_target(generate_dcl_example_types DEPENDS ${GENERATED_FILES})

set(GENERATED_SOURCES
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorld.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/msg/HelloWorldPubSubTypes.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoInts.cxx"
  "${GENERATED_CPP_DIR}/dcl_example_interfaces/srv/AddTwoIntsPubSubTypes.cxx")

add_library(dcl_example_generated STATIC ${GENERATED_SOURCES})
add_dependencies(dcl_example_generated generate_dcl_example_types)
set_target_properties(dcl_example_generated PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(dcl_example_generated PUBLIC cxx_std_17)
target_include_directories(dcl_example_generated PUBLIC "${GENERATED_CPP_DIR}")
target_link_libraries(dcl_example_generated PUBLIC dclcpp::dclcpp)

function(add_dcl_ros2_example name source)
  add_executable(${name} "${source}")
  add_dependencies(${name} generate_dcl_example_types)
  target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_link_libraries(${name} PRIVATE dclcpp::dclcpp dcl_example_generated)
endfunction()

add_dcl_ros2_example(talker talker.cpp)
add_dcl_ros2_example(listener listener.cpp)
add_dcl_ros2_example(add_two_ints_server add_two_ints_server.cpp)
add_dcl_ros2_example(add_two_ints_client add_two_ints_client.cpp)
