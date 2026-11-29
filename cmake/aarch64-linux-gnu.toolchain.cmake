# ============================================================================
#  Toolchain til cross-compilation mod Jolla Phone 2026
#  (aarch64, Sailfish OS / Wayland)
#
#  Forudsætninger på build-maskinen:
#    - g++-aarch64-linux-gnu (eller Sailfish SDK toolchain)
#    - SDL2 for aarch64 i sysroot'en (sdl2.pc + libSDL2.so)
#
#  Brug:
#    cmake -S smoke/dual-path -B build-aarch64 \
#      -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.toolchain.cmake
# ============================================================================
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Peg pkg-config på aarch64-sysroot'en, så sdl2.pc findes og den rigtige
# libSDL2.so linkes. Sailfish bruger typisk lib64 — tilpas efter SDK-layout.
set(ENV{PKG_CONFIG_SYSROOT_DIR} "/usr/aarch64-linux-gnu")
set(ENV{PKG_CONFIG_LIBDIR} "/usr/aarch64-linux-gnu/usr/lib64/pkgconfig:/usr/aarch64-linux-gnu/usr/lib/pkgconfig:/usr/aarch64-linux-gnu/usr/share/pkgconfig")
