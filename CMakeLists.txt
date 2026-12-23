cmake_minimum_required(VERSION 3.24)
project(HomeMakeup VERSION 1.3.2 LANGUAGES C)

find_package(VISE 0.1 CONFIG REQUIRED)

add_library(home-makeup MODULE home_makeup.c)
target_link_libraries(home-makeup PRIVATE vise::sdk)
target_compile_features(home-makeup PRIVATE c_std_11)

set_target_properties(home-makeup PROPERTIES
    PREFIX ""
    OUTPUT_NAME "home-makeup-${PROJECT_VERSION}"
    SUFFIX ".asi"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/out"
)

if(MSVC)
    target_link_options(home-makeup PRIVATE $<$<CONFIG:Release>:/DEBUG:NONE>)
endif()
