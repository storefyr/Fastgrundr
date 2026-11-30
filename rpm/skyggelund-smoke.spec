# ============================================================================
# RPM-spec til "Dual-Path røgtest" (Skyggelund Saga på Fastgrundr)
#
# Bygges med Sailfish SDK (mb2/sfdk) til aarch64 — Jolla Phone 2026 / Wayland.
# Kilde-tarball (Source0) laves af tools/build_rpm.sh via `git archive`.
# ============================================================================

%define debug_package %{nil}

Name:           skyggelund-smoke
Version:        1.4.1
Release:        1
Summary:        Dual-Path røgtest + sensor-lag (accelerometer + magnetometer) for Skyggelund Saga på Fastgrundr
License:        GPL-3.0-or-later
URL:            https://github.com/storefyr/Fastgrundr
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  cmake >= 3.16
BuildRequires:  make
BuildRequires:  gcc-c++
BuildRequires:  pkgconfig(sdl2)

%description
Dual-Path røgtest (smoke test) for Fastgrundr-platformen. Sonderer først
hardware-renderer (OpenGL/EGL) i en isoleret child-proces, så et ustabilt
GPU-driver-crash aldrig kan crashe selve testen. Kører derefter altid på den
stabile software-sti (SDL_Surface + SDL_UpdateWindowSurface — wl_shm på
Wayland) med et portrætvindue, dyb jordbrun baggrund og en bevægelig
prototype-karakter ved stabilt 60 FPS.

Indeholder også sensor-laget (sensors/) og CLI'en skyggelund-sensor-check:
accelerometer-data (i g) og rå magnetometer-data (kompas) fra sensord
(system-D-Bus, i isoleret child-proces), IIO/sysfs eller evdev, med generiske
afledte mål (hældning, ryk, puls, rolighed, feltstyrke, forstyrrelser, heading)
plus --selftest uden hardware (--mag vælger magnetometer).

%prep
%setup -q -n %{name}-%{version}

%build
# Inden i Sailfish SDK peger CC/CXX og PKG_CONFIG_PATH allerede på
# aarch64-målet, så SDL2 (sdl2.pc) linkes korrekt uden ekstra toolchain-fil.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

%install
DESTDIR=%{buildroot} cmake --install build --prefix /usr
# Launcher-indgang (Jolla-launcheren) + ikon, så røgtesten kan startes uden
# terminal eller manuel navigation i mapper.
install -D -m 0644 packaging/skyggelund-smoke.desktop \
    %{buildroot}%{_datadir}/applications/skyggelund-smoke.desktop
install -D -m 0644 packaging/skyggelund-smoke.svg \
    %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/skyggelund-smoke.svg

%files
%license LICENSE
%{_bindir}/dual_path_smoke
%{_bindir}/skyggelund-sensor-check
%{_datadir}/applications/skyggelund-smoke.desktop
%{_datadir}/icons/hicolor/scalable/apps/skyggelund-smoke.svg
