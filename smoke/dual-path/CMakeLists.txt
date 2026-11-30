# ============================================================================
#  Skyggelund Saga — Dual-Path røgtest (Fastgrundr)
#
#  Cross-compilation til Jolla Phone 2026 (aarch64-linux-gnu / Wayland):
#    cmake -S smoke/dual-path -B build-aarch64 \
#      -DCMAKE_TOOLCHAIN_FILE=../../cmake/aarch64-linux-gnu.toolchain.cmake \
#      -DCMAKE_BUILD_TYPE=Release
#    cmake --build build-aarch64 -j
#
#  Native build på udviklingsmaskine (kræver libsdl2-dev + pkg-config):
#    cmake -S smoke/dual-path -B build && cmake --build build
# ============================================================================
cmake_minimum_required(VERSION 3.16)
project(skyggelund_dual_path_smoke LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# SDL2 via pkg-config (sdl2.pc). Ved cross-build sætter toolchain-filen
# PKG_CONFIG_LIBDIR/PKG_CONFIG_SYSROOT_DIR, så den korrekte aarch64-SDL2 linkes.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

add_executable(dual_path_smoke main.cpp)
target_link_libraries(dual_path_smoke PRIVATE PkgConfig::SDL2)

# Sensor-lag (kompasnåle via SensorFusion) — findes når bygget fra repo-roden
# (add_subdirectory(sensors)); ved standalone-bygning af denne mappe slås nåle
# fra via preprocessor-guard i main.cpp.
if(TARGET skyggelund_sensors)
  target_link_libraries(dual_path_smoke PRIVATE skyggelund_sensors)
  target_compile_definitions(dual_path_smoke PRIVATE SKYGGELUND_HAS_SENSORS=1)
else()
  target_include_directories(dual_path_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../sensors/include)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(dual_path_smoke PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Installation (bruges af RPM-spec'ens %install: DESTDIR + --prefix /usr)
install(TARGETS dual_path_smoke RUNTIME DESTINATION bin)
