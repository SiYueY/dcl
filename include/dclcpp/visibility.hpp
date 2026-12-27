// Copyright 2015 Open Source Robotics Foundation, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

/* Adapted from ROS 2 rclcpp/visibility_control.hpp for DCLCPP.
 * This header must be included by all dclcpp headers which declare symbols
 * defined in the dclcpp library.
 */

#ifndef DCLCPP__VISIBILITY_CONTROL_HPP_
#define DCLCPP__VISIBILITY_CONTROL_HPP_

#if defined _WIN32 || defined __CYGWIN__
#ifdef __GNUC__
#define DCLCPP_EXPORT __attribute__((dllexport))
#define DCLCPP_IMPORT __attribute__((dllimport))
#else
#define DCLCPP_EXPORT __declspec(dllexport)
#define DCLCPP_IMPORT __declspec(dllimport)
#endif
#ifdef DCLCPP_BUILDING_LIBRARY
#define DCLCPP_PUBLIC DCLCPP_EXPORT
#else
#define DCLCPP_PUBLIC DCLCPP_IMPORT
#endif
#define DCLCPP_PUBLIC_TYPE DCLCPP_PUBLIC
#define DCLCPP_LOCAL
#else
#define DCLCPP_EXPORT __attribute__((visibility("default")))
#define DCLCPP_IMPORT
#if __GNUC__ >= 4
#define DCLCPP_PUBLIC __attribute__((visibility("default")))
#define DCLCPP_LOCAL __attribute__((visibility("hidden")))
#else
#define DCLCPP_PUBLIC
#define DCLCPP_LOCAL
#endif
#define DCLCPP_PUBLIC_TYPE
#endif

#endif  // DCLCPP__VISIBILITY_CONTROL_HPP_
