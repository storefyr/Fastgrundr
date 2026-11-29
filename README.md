# Fastgrundr

Fastgrundr er "Skelettet" til [Skyggelund Saga](../Skyggelund-Saga): en lille, stabil
C++17/SDL2-platform målrettet **Jolla Phone 2026** (aarch64, Sailfish OS, Wayland).
Filosofien er *stabilitet før acceleration*: GPU-drivere (EGL/OpenGL) på enheden er
kendt ustabile, så alt kører på en obligatorisk software-sti (`SDL_Surface` +
`SDL_UpdateWindowSurface`, dvs. wl_shm på Wayland) — hardware-rendereren *sonderes*
kun i en isoleret child-proces, så et driver-crash aldrig kan crashe spillet.

## Repository-struktur

- `smoke/dual-path/` — "Dual-Path røgtest": portrætvindue, jordbrun baggrund,
  bevægelig prototype-karakter ved berøring, 60 FPS, hardware-probe + software-fallback
- `rpm/` — RPM-spec (`skyggelund-smoke.spec`)
- `packaging/` — launcher-indgang (`.desktop` + SVG-ikon til app-rækken)
- `tools/build_rpm.sh` — bygger aarch64-RPM (Sailfish SDK `mb2`/`sfdk`, eller generisk `rpmbuild`)
- `tools/deploy_and_test.sh` — SSH-baseret deploy + rapport fra en ekstern maskine
- `scripts/install.sh` — **on-device** install/opdatering (én kommando i telefonens terminal)
- `scripts/on-device-check.sh` — **on-device** røgtest: install + kørsel + kopier-venlig PASS/FAIL-rapport
- `cmake/` — toolchain-filer til cross-build (Sailfish og generisk Debian/Ubuntu/CI)
- `build/` — seneste committede aarch64-RPM
- `.github/workflows/build-rpm.yml` — CI: bygger + validerer RPM ved hver push/PR til `main`
  og publicerer den på GitHub-releasen `latest`

## Build

```sh
# Native (udviklingsmaskine, kræver libsdl2-dev):
cmake -S smoke/dual-path -B build-native && cmake --build build-native

# Cross til aarch64 uden Sailfish SDK (Debian/Ubuntu/CI):
RPM_BUILD_CMAKE_ARGS="-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/aarch64-cross.toolchain.cmake" \
  ./tools/build_rpm.sh          # version læses fra rpm/skyggelund-smoke.spec

# Med Sailfish SDK:
./tools/build_rpm.sh 0.2.0 SailfishOS-latest-aarch64
```

CI gør det samme automatisk: hver push/PR til `main` bygger og validerer
(`Architecture: aarch64`, AArch64-ELF, launcher-filer), og push til `main`
publicerer også RPM'en på releasen `latest`.

## Installation på Jolla Phone 2026 (on-device)

**Én enkelt kommandolinje** i telefonens terminal — scriptet henter seneste
release-RPM og installerer (`devel-su` spørger om kodeord på terminalen, også
 når scriptet pipes ind):

```sh
curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/install.sh | sh
# eller en bestemt version, når releasen lige er pushet (venter hver 12. sekund):
curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/install.sh | sh -s -- 0.2.0
```

Bagefter ligger app'en **"Skyggelund Smoke"** i app-rækken (eller kør `dual_path_smoke` i terminalen).

## Røgtest på enheden (on-device)

Også én enkelt kommandolinje:

```sh
curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/on-device-check.sh | sh
```

Scriptet installerer seneste RPM, kører røgtesten 25 sekunder (SFOS har ingen `timeout`,
derfor baggrund + sleep + kill), analyserer loggen og udskriver en kopier-venlig rapport
mellem `=== KOPIÉR FRA HER ===` / `=== KOPIÉR TIL HER ===` med PASS/FAIL på: opstart,
software-rendering (wl_shm), SDL/GPU/EGL-fejl og SIGSEGV. Rapporten gemmes også på
enheden i `/tmp/skyggelund-rapport.txt`, fuld log i `/tmp/skyggelund-smoke-run.log`.

## Fra en ekstern maskine (SSH) — alternativ til on-device

```sh
JOLLA_HOST=nemo@10.42.42.42 ./tools/deploy_and_test.sh   # skriver rapport.txt lokalt
```

## Licens

GPLv3 — se [LICENSE](LICENSE).
