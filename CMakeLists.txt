cmake_minimum_required(VERSION 3.18)

# Set compilers natively
set(CMAKE_C_COMPILER "clang")
set(CMAKE_CXX_COMPILER "clang++")

project(pi-webrtc)

# General Project Configuration
set(CMAKE_CXX_STANDARD 20)
find_package(Threads REQUIRED)
set(THREADS_PREFER_PTHREAD_FLAG ON)
option(BUILD_TESTS "Build the programs in test/" OFF)

# Global Compiler and Linker Options
add_compile_options(-pipe)

# Clang-specific options (C/C++ only, not CUDA)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-rtlib=compiler-rt>)
    add_link_options(-fuse-ld=lld -rtlib=compiler-rt)
endif()

add_compile_definitions(
    NDEBUG
    WEBRTC_POSIX
    WEBRTC_LINUX
    WEBRTC_USE_H264
    OPENSSL_IS_BORINGSSL
)

# Build Type Configuration
string(TOLOWER "${CMAKE_BUILD_TYPE}" BUILD_TYPE_LOWER)
if(NOT BUILD_TYPE_LOWER OR BUILD_TYPE_LOWER STREQUAL "debug")
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Choose the type of build (Debug or Release)" FORCE)
    add_compile_options(-g)
    add_compile_definitions(DEBUG_MODE)
else()
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-O2>)
endif()

# Detect Platform
if(NOT DEFINED PLATFORM)
    if(EXISTS "/etc/nv_tegra_release")
        set(PLATFORM "jetson")
    elseif(EXISTS "/usr/bin/raspi-config")
        set(PLATFORM "raspberrypi")
    endif()
endif()
message(STATUS "Target platform: ${PLATFORM}")

if(${PLATFORM} STREQUAL "jetson")
    set(JETSON_PLATFORM ON)
    set(USE_LIBARGUS_CAPTURE ON)
    set(USE_JETSON_HW_ENCODER ON)
    add_definitions(
        -DJETSON_PLATFORM
        -DUSE_LIBARGUS_CAPTURE
        -DUSE_JETSON_HW_ENCODER
    )
    find_program(CMAKE_CUDA_COMPILER nvcc HINTS /usr/local/cuda/bin REQUIRED)
    set(CMAKE_CUDA_ARCHITECTURES 87) # Orin
    enable_language(CUDA)
    find_package(CUDAToolkit REQUIRED)
elseif(${PLATFORM} STREQUAL "raspberrypi")
    set(RPI_PLATFORM ON)
    set(USE_LIBCAMERA_CAPTURE ON)
    set(USE_RPI_HW_ENCODER ON)
    add_definitions(
        -DRPI_PLATFORM
        -DUSE_LIBCAMERA_CAPTURE
        -DUSE_RPI_HW_ENCODER
    )
else()
    message(FATAL_ERROR "Unknown PLATFORM: ${PLATFORM}")
endif()

# Object detection needs TensorRT.
if(JETSON_PLATFORM)
    set(USE_TENSORRT OFF)
    set(USE_DEEPSTREAM OFF)
    find_path(TENSORRT_INCLUDE_DIR NvInfer.h)
    if(TENSORRT_INCLUDE_DIR)
        set(USE_TENSORRT ON)
        add_compile_definitions(USE_TENSORRT)

        # Other DeepStream versions do not work.
        set(DEEPSTREAM_DIR /opt/nvidia/deepstream/deepstream-7.1)
        if(EXISTS ${DEEPSTREAM_DIR}/sources/includes/nvdstracker.h)
            set(USE_DEEPSTREAM ON)
            add_compile_definitions(USE_DEEPSTREAM)
        endif()
    endif()
    message(STATUS "Object detection: ${USE_TENSORRT}, tracking: ${USE_DEEPSTREAM}")
endif()

# Dependencies Validation
set(WEBRTC_INCLUDE_DIR /usr/local/include/webrtc)
find_library(WEBRTC_LIBRARY_PATH webrtc PATHS /usr/local/lib REQUIRED)

# Create an IMPORTED target for WebRTC
add_library(WebRTC::WebRTC STATIC IMPORTED)
set_target_properties(WebRTC::WebRTC PROPERTIES
    IMPORTED_LOCATION "${WEBRTC_LIBRARY_PATH}"
)

# Mark WebRTC includes as SYSTEM to suppress internal warnings
target_include_directories(WebRTC::WebRTC SYSTEM INTERFACE
    "${WEBRTC_INCLUDE_DIR}"
    "${WEBRTC_INCLUDE_DIR}/third_party/abseil-cpp"
    "${WEBRTC_INCLUDE_DIR}/third_party/libyuv/include"
    "${WEBRTC_INCLUDE_DIR}/third_party/protobuf/src"
    "${WEBRTC_INCLUDE_DIR}/third_party/boringssl/src/include"
)
set(WEBRTC_LIBRARY WebRTC::WebRTC)

message(STATUS "BUILD_TESTS: ${BUILD_TESTS}")
message(STATUS "WEBRTC_INCLUDE_DIR: ${WEBRTC_INCLUDE_DIR}")
message(STATUS "WEBRTC_LIBRARY: ${WEBRTC_LIBRARY_PATH}")

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

add_subdirectory(proto)
add_subdirectory(src/capturer)
add_subdirectory(src/codecs)
add_subdirectory(src/common)
add_subdirectory(src/detector)
add_subdirectory(src/tracker)
add_subdirectory(src/overlay)
add_subdirectory(src/recorder)
add_subdirectory(src/rtc)
add_subdirectory(src/ipc)
add_subdirectory(src/player)
add_subdirectory(src/signaling)
add_subdirectory(src/track)

add_subdirectory(src)
add_executable(${PROJECT_NAME} src/main.cpp)
target_link_libraries(${PROJECT_NAME}
    src
)

if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
