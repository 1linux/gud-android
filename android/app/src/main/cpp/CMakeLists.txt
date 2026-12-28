cmake_minimum_required(VERSION 3.21)
project(gud_display C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(root ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
add_subdirectory(${root}/protocol protocol)
add_library(lz4 STATIC ${root}/third_party/lz4/lz4.c)
target_include_directories(lz4 PUBLIC ${root}/third_party/lz4)
# Decoding must keep up with USB in debug builds as well.
target_compile_options(lz4 PRIVATE -O3)

add_library(gud_display SHARED device.cpp renderer.cpp jni.cpp)
target_compile_options(gud_display PRIVATE -Wall -Wextra -O2)
target_link_libraries(gud_display PRIVATE gud_tunnel lz4 android log EGL GLESv3)
