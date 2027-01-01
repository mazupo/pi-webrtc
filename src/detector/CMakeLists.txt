project(detector)

if(NOT USE_TENSORRT)
    add_library(${PROJECT_NAME} INTERFACE)
    return()
endif()

add_library(${PROJECT_NAME}
    detector_config.cpp
    jetson_detector.cpp
    model_input.cu
    output_reader.cpp
)

find_package(yaml-cpp REQUIRED)

# Opened at run time, so only the headers.
target_include_directories(${PROJECT_NAME} PUBLIC
    ${TENSORRT_INCLUDE_DIR}
)
target_link_libraries(${PROJECT_NAME} PUBLIC
    common
    yaml-cpp
)
