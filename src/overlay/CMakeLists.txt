project(overlay)

add_library(${PROJECT_NAME}
    box_pixels.cpp
)
target_link_libraries(${PROJECT_NAME} PUBLIC common detector tracker)

if(USE_TENSORRT)
    target_sources(${PROJECT_NAME} PRIVATE
        box_painter.cpp
        set_pixels.cu
    )
endif()
