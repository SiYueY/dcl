function(add_dclcpp_cpp_test name source)
    add_executable(${name}
        "${source}"
        "${CMAKE_CURRENT_SOURCE_DIR}/support/test_message.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/support/alt_test_message.cpp")
    target_include_directories(${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_compile_features(${name} PRIVATE cxx_std_17)
    set_target_properties(${name} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(${name} PRIVATE dclcpp::dclcpp)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_dclcpp_cpp_test(dclcpp_runtime_test unit/runtime_test.cpp)
add_dclcpp_cpp_test(dclcpp_qos_topic_test unit/qos_topic_test.cpp)
add_dclcpp_cpp_test(dclcpp_service_test unit/service_test.cpp)
add_dclcpp_cpp_test(dclcpp_executor_lifecycle_test unit/executor_lifecycle_test.cpp)
add_dclcpp_cpp_test(dclcpp_concurrency_test unit/concurrency_test.cpp)

add_test(NAME dclcpp_quality_checks
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DGENERATED_INCLUDE_DIR=${PROJECT_BINARY_DIR}/include"
        "-DCOMPILER=${CMAKE_CXX_COMPILER}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/quality"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/check_quality.cmake")

if(DCLCPP_BUILD_PYTHON)
    add_executable(dclcpp_interop_helper
        integration/interop_helper.cpp
        support/test_message.cpp)
    target_include_directories(dclcpp_interop_helper PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_compile_features(dclcpp_interop_helper PRIVATE cxx_std_17)
    set_target_properties(dclcpp_interop_helper PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(dclcpp_interop_helper PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(dclcpp_interop_helper PRIVATE dclcpp::dclcpp)

    pybind11_add_module(_dclpy_test_types MODULE
        support/dclpy_test_types.cpp
        support/test_message.cpp)
    target_include_directories(_dclpy_test_types PRIVATE
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/python/bindings"
        "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_compile_features(_dclpy_test_types PRIVATE cxx_std_17)
    target_compile_options(_dclpy_test_types PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_libraries(_dclpy_test_types PRIVATE dclcpp::fastrtps dclcpp::fastcdr)
    set_target_properties(_dclpy_test_types PROPERTIES
        CXX_EXTENSIONS OFF
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/python")

    foreach(py_test IN ITEMS
            python_topic_test
            python_service_test
            python_executor_lifecycle_test
            python_concurrency_test)
        add_test(NAME dclpy_${py_test}
            COMMAND "${Python3_EXECUTABLE}" -m unittest -v ${py_test})
        set_tests_properties(dclpy_${py_test} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/unit"
            ENVIRONMENT
                "PYTHONPATH=${PROJECT_BINARY_DIR}/python;PYTHONDONTWRITEBYTECODE=1")
    endforeach()
    add_test(NAME dclpy_cpp_interop_test
        COMMAND "${Python3_EXECUTABLE}" -m unittest -v python_cpp_interop_test)
    set_tests_properties(dclpy_cpp_interop_test PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/integration"
        ENVIRONMENT
            "PYTHONPATH=${PROJECT_BINARY_DIR}/python;DCL_INTEROP_HELPER=$<TARGET_FILE:dclcpp_interop_helper>;PYTHONDONTWRITEBYTECODE=1")
endif()
