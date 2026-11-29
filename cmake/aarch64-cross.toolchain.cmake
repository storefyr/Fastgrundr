# ============================================================================
#  Generisk cross-toolchain til Debian/Ubuntu-baserede maskiner og CI
#  (f.eks. GitHub Actions) — IKKE Sailfish SDK.
#
#  Forudsætninger (Debian/Ubuntu):
#    sudo dpkg --add-architecture arm64
#    sudo apt-get install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
#                         libsdl2-dev:arm64
#
#  Brug:
#    RPM_BUILD_CMAKE_ARGS="-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/aarch64-cross.toolchain.cmake" \
#      ./tools/build_rpm.sh
# ============================================================================
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu /usr)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# arm64 SDL2 ligger i /usr/lib/aarch64-linux-gnu (Debian/Ubuntu multiarch)
set(ENV{PKG_CONFIG_LIBDIR} "/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig")

# libSDL2.so har DT_NEEDED på X11/Wayland/Pulse m.fl., som først findes på
# mål-enheden (Jolla). Tillad derfor ubesatte symboler i libSDL2.so ved link.
set(CMAKE_EXE_LINKER_FLAGS "-Wl,--allow-shlib-undefined")
set(CMAKE_SHARED_LINKER_FLAGS "-Wl,--allow-shlib-undefined")
