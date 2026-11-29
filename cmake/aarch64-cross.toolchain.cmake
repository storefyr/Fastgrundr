# ============================================================================
#  Generisk cross-toolchain til Debian/Ubuntu-baserede maskiner og CI
#  (f.eks. GitHub Actions) — IKKE Sailfish SDK.
#
#  Forudsætninger (amd64):
#    sudo apt-get install gcc-aarch64-linux-gnu g++-aarch64-linux-gnu
#  plus arm64 SDL2 udpakket til et sysroot (CROSS_SYSROOT), f.eks.:
#    apt-get download libsdl2-2.0-0:arm64 libsdl2-dev:arm64
#    for d in *.deb; do sudo dpkg -x "$d" /opt/arm64-sysroot; done
#
#  CROSS_SYSROOT kan sættes via miljøvariablen CROSS_SYSROOT (default
#  /opt/arm64-sysroot). PKG_CONFIG_SYSROOT_DIR sættes tilsvarende, så
#  pkg-config peger på -I/-L inde i sysroot'et.
#
#  Brug:
#    RPM_BUILD_CMAKE_ARGS="-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/aarch64-cross.toolchain.cmake" \
#      ./tools/build_rpm.sh
# ============================================================================
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

if(NOT DEFINED CROSS_SYSROOT)
  set(CROSS_SYSROOT "$ENV{CROSS_SYSROOT}")
endif()
if(NOT CROSS_SYSROOT)
  set(CROSS_SYSROOT "/opt/arm64-sysroot")
endif()

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu ${CROSS_SYSROOT}/usr /usr)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CROSS_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "${CROSS_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${CROSS_SYSROOT}/usr/share/pkgconfig:/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig")

# Debian/Ubuntu placerer arkitekturspecifikke SDL2-headers i
# <sysroot>/usr/include/aarch64-linux-gnu/SDL2 (SDL_config.h inkluderer
# SDL2/_real_SDL_config.h) — det ligger uden for cross-gcc's egne søgestier,
# så tilføj det eksplicit.
set(CMAKE_C_FLAGS "-I${CROSS_SYSROOT}/usr/include/aarch64-linux-gnu")
set(CMAKE_CXX_FLAGS "-I${CROSS_SYSROOT}/usr/include/aarch64-linux-gnu")

# libSDL2.so har DT_NEEDED på X11/Wayland/Pulse m.fl., som først findes på
# mål-enheden (Jolla). Tillad derfor ubesatte symboler i libSDL2.so ved link.
set(CMAKE_EXE_LINKER_FLAGS "-Wl,--allow-shlib-undefined")
set(CMAKE_SHARED_LINKER_FLAGS "-Wl,--allow-shlib-undefined")
