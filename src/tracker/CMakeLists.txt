project(tracker)

add_library(${PROJECT_NAME}
    object_detection.cpp
)
target_link_libraries(${PROJECT_NAME} PUBLIC capturer common detector)

if(USE_DEEPSTREAM)
    find_package(yaml-cpp REQUIRED)
    target_sources(${PROJECT_NAME} PRIVATE nv_mot_tracker.cpp)
    target_link_libraries(${PROJECT_NAME} PUBLIC yaml-cpp)

    # Opened at run time, so only the headers.
    target_include_directories(${PROJECT_NAME} PRIVATE
        ${DEEPSTREAM_DIR}/sources/includes
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        NVMOT_LIBRARY="${DEEPSTREAM_DIR}/lib/libnvds_nvmultiobjecttracker.so"
    )
endif()
