# ============================================================================
#  Fastgrundr (Skyggelund Saga "Skelettet") — rod-CMake.
#  Bygger sensor-laget (sensors/) samt smoke-værktøjerne.
#  Cross til aarch64: se cmake/aarch64-*.toolchain.cmake og tools/build_rpm.sh.
# ============================================================================
cmake_minimum_required(VERSION 3.16)
project(skyggelund_fastgrundr LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_subdirectory(sensors)
add_subdirectory(smoke/dual-path)
add_subdirectory(smoke/sensor-check)
