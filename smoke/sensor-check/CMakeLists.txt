# ============================================================================
#  Skyggelund Saga / Fastgrundr — skyggelund-sensor-check (CLI for sensor-laget)
#
#  Native:  cmake -S smoke/sensor-check -B build-sensor && cmake --build build-sensor
#  (bygger også ../.. /sensors selv, hvis den ikke allerede er med via roden)
# ============================================================================
cmake_minimum_required(VERSION 3.16)
project(skyggelund_sensor_check LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(NOT TARGET skyggelund_sensors)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../sensors ${CMAKE_BINARY_DIR}/sensors)
endif()

add_executable(skyggelund-sensor-check main.cpp)
target_link_libraries(skyggelund-sensor-check PRIVATE skyggelund_sensors)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(skyggelund-sensor-check PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS skyggelund-sensor-check RUNTIME DESTINATION bin)
