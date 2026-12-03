# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.16)

project(dclcpp_package_consumer LANGUAGES CXX)

find_package(dclcpp 1.0.0 CONFIG REQUIRED)

add_executable(dclcpp_package_consumer main.cpp)
set_target_properties(dclcpp_package_consumer PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)
target_link_libraries(dclcpp_package_consumer PRIVATE
    dclcpp::dclcpp
    dclcpp::std_msgs_dcl
    dclcpp::example_interfaces_dcl
    dclcpp::rcl_interfaces_dcl
)
