#pragma once
#if defined(_WIN32)
# if defined(DCLCPP_BUILDING_LIBRARY)
#  define DCLCPP_PUBLIC __declspec(dllexport)
# else
#  define DCLCPP_PUBLIC __declspec(dllimport)
# endif
#else
# define DCLCPP_PUBLIC __attribute__((visibility("default")))
#endif
