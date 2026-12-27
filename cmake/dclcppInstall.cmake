include_guard(GLOBAL)

function(dclcpp_bundle_shared_library library destination)
    if(NOT EXISTS "${library}")
        message(FATAL_ERROR "Cannot bundle missing shared library: ${library}")
    endif()
    get_filename_component(real "${library}" REALPATH)
    get_filename_component(real_name "${real}" NAME)
    get_filename_component(directory "${real}" DIRECTORY)
    string(REGEX REPLACE "^(.*\\.so).*$" "\\1" prefix "${real_name}")
    file(GLOB candidates "${directory}/${prefix}*")
    set(aliases)
    foreach(candidate IN LISTS candidates)
        get_filename_component(alias_name "${candidate}" NAME)
        if(NOT alias_name STREQUAL real_name)
            get_filename_component(resolved "${candidate}" REALPATH)
            if(resolved STREQUAL real)
                list(APPEND aliases "${alias_name}")
            endif()
        endif()
    endforeach()
    install(FILES "${real}" DESTINATION "${destination}")
    foreach(alias IN LISTS aliases)
        install(CODE "
            file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${destination}\")
            file(CREATE_LINK \"${real_name}\"
                \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${destination}/${alias}\" SYMBOLIC)
        ")
    endforeach()
endfunction()

install(TARGETS dclcpp EXPORT dclcppTargets
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/dclcpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.hpp")
install(FILES "${PROJECT_BINARY_DIR}/include/dclcpp/version.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/dclcpp")

set(DCLCPP_FASTDDS_INSTALL_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}/dclcpp/thirdparty")
install(DIRECTORY "${DCLCPP_FASTDDS_INCLUDE_DIR}/"
    DESTINATION "${DCLCPP_FASTDDS_INSTALL_INCLUDEDIR}/fastrtps"
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")
install(DIRECTORY "${DCLCPP_FASTCDR_INCLUDE_DIR}/"
    DESTINATION "${DCLCPP_FASTDDS_INSTALL_INCLUDEDIR}/fastcdr"
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

set(DCLCPP_FASTDDS_INSTALL_LIBDIR "${CMAKE_INSTALL_LIBDIR}/dclcpp/thirdparty")
foreach(dcl_bundle_library IN LISTS DCLCPP_DDS_BUNDLE_LIBRARIES)
    dclcpp_bundle_shared_library("${dcl_bundle_library}" "${DCLCPP_FASTDDS_INSTALL_LIBDIR}")
endforeach()

include(CMakePackageConfigHelpers)
write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/dclcppConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion)
configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/dclcppConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/dclcppConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp")
install(EXPORT dclcppTargets
    NAMESPACE dclcpp::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp")
install(FILES
    "${PROJECT_BINARY_DIR}/dclcppConfig.cmake"
    "${PROJECT_BINARY_DIR}/dclcppConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/dclcpp")

install(FILES
    "${PROJECT_SOURCE_DIR}/README.md"
    "${PROJECT_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/dclcpp")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/docs"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/dclcpp"
    FILES_MATCHING PATTERN "*.md")
