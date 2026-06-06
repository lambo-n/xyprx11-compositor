cmake_minimum_required(VERSION 3.16)
project(xyprx11_compositor LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(xyprx11-compositor src/main.cpp)

target_compile_options(xyprx11-compositor PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
)

if(WIN32)
    target_link_libraries(xyprx11-compositor PRIVATE user32 shell32)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XCB REQUIRED xcb xcb-render xcb-composite xcb-damage xcb-keysyms xcb-xfixes xcb-icccm)

    target_include_directories(xyprx11-compositor PRIVATE ${XCB_INCLUDE_DIRS})
    target_link_libraries(xyprx11-compositor PRIVATE ${XCB_LIBRARIES})
endif()
