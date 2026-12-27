pybind11_add_module(_dclpy MODULE
    bindings/dclpy.cpp
    bindings/context.cpp
    bindings/node.cpp
    bindings/executor.cpp
    bindings/publisher.cpp
    bindings/subscriber.cpp
    bindings/client.cpp
    bindings/server.cpp
    bindings/response_future.cpp
    bindings/qos.cpp)
target_link_libraries(_dclpy PRIVATE dclcpp)
target_include_directories(_dclpy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/bindings")
target_compile_features(_dclpy PRIVATE cxx_std_17)
target_compile_definitions(_dclpy PRIVATE DCLCPP_VERSION="${PROJECT_VERSION}")
target_compile_options(_dclpy PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(_dclpy PROPERTIES
    CXX_EXTENSIONS OFF
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/python/dclpy"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    INSTALL_RPATH "$ORIGIN/../../..;$ORIGIN/../../../dclcpp/thirdparty")

add_custom_target(dclpy_python_package ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/dclpy"
        "${PROJECT_BINARY_DIR}/python/dclpy")
add_dependencies(_dclpy dclpy_python_package)

set(DCLCPY_INSTALL_DIR
    "lib/python${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}/site-packages/dclpy"
    CACHE PATH "Install directory for the dclpy Python package")
if(DCLCPP_INSTALL)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/dclpy/"
        DESTINATION "${DCLCPY_INSTALL_DIR}"
        FILES_MATCHING PATTERN "*.py")
    install(TARGETS _dclpy LIBRARY DESTINATION "${DCLCPY_INSTALL_DIR}")
endif()
