# Fast DDS / Fast CDR dependency discovery for the target ROS 2 Humble SDK.
include_guard(GLOBAL)

set(DCLCPP_ROS_HUMBLE_PREFIX "/opt/ros/humble" CACHE PATH "Target ROS 2 Humble prefix")

function(dclcpp_find_fastdds)
    find_path(DCLCPP_FASTDDS_INCLUDE_DIR
        NAMES fastdds/dds/domain/DomainParticipantFactory.hpp
        HINTS "${DCLCPP_ROS_HUMBLE_PREFIX}/include/fastrtps"
        NO_DEFAULT_PATH)
    find_path(DCLCPP_FASTCDR_INCLUDE_DIR
        NAMES fastcdr/Cdr.h
        HINTS "${DCLCPP_ROS_HUMBLE_PREFIX}/include/fastcdr"
        NO_DEFAULT_PATH)
    find_library(DCLCPP_FASTRTPS_LIBRARY
        NAMES fastrtps
        HINTS "${DCLCPP_ROS_HUMBLE_PREFIX}/lib"
        NO_DEFAULT_PATH)
    find_library(DCLCPP_FASTCDR_LIBRARY
        NAMES fastcdr
        HINTS "${DCLCPP_ROS_HUMBLE_PREFIX}/lib"
        NO_DEFAULT_PATH)
    find_library(DCLCPP_TINYXML2_LIBRARY NAMES tinyxml2)

    if(NOT DCLCPP_FASTDDS_INCLUDE_DIR OR NOT DCLCPP_FASTCDR_INCLUDE_DIR OR
       NOT DCLCPP_FASTRTPS_LIBRARY OR NOT DCLCPP_FASTCDR_LIBRARY)
        message(FATAL_ERROR
            "Fast DDS/Fast CDR headers or libraries not found under ${DCLCPP_ROS_HUMBLE_PREFIX}")
    endif()

    set(DCLCPP_DDS_BUNDLE_LIBRARIES
        "${DCLCPP_FASTRTPS_LIBRARY};${DCLCPP_FASTCDR_LIBRARY}")
    if(DCLCPP_TINYXML2_LIBRARY)
        list(APPEND DCLCPP_DDS_BUNDLE_LIBRARIES "${DCLCPP_TINYXML2_LIBRARY}")
    endif()

    set(DCLCPP_FASTDDS_INCLUDE_DIR "${DCLCPP_FASTDDS_INCLUDE_DIR}" PARENT_SCOPE)
    set(DCLCPP_FASTCDR_INCLUDE_DIR "${DCLCPP_FASTCDR_INCLUDE_DIR}" PARENT_SCOPE)
    set(DCLCPP_FASTRTPS_LIBRARY "${DCLCPP_FASTRTPS_LIBRARY}" PARENT_SCOPE)
    set(DCLCPP_FASTCDR_LIBRARY "${DCLCPP_FASTCDR_LIBRARY}" PARENT_SCOPE)
    set(DCLCPP_TINYXML2_LIBRARY "${DCLCPP_TINYXML2_LIBRARY}" PARENT_SCOPE)
    set(DCLCPP_DDS_BUNDLE_LIBRARIES "${DCLCPP_DDS_BUNDLE_LIBRARIES}" PARENT_SCOPE)

    if(NOT TARGET dclcpp::fastrtps)
        add_library(dclcpp::fastrtps SHARED IMPORTED)
        set_target_properties(dclcpp::fastrtps PROPERTIES
            IMPORTED_LOCATION "${DCLCPP_FASTRTPS_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${DCLCPP_FASTDDS_INCLUDE_DIR}")
    endif()
    if(NOT TARGET dclcpp::fastcdr)
        add_library(dclcpp::fastcdr SHARED IMPORTED)
        set_target_properties(dclcpp::fastcdr PROPERTIES
            IMPORTED_LOCATION "${DCLCPP_FASTCDR_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${DCLCPP_FASTCDR_INCLUDE_DIR}")
    endif()
endfunction()
