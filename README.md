# Fastgrundr

Fastgrundr er platformen til [Skyggelund Saga](../Skyggelund-Saga): en lille, stabil
C++17/SDL2-platform målrettet **Jolla Phone 2026** (aarch64, Sailfish OS, Wayland).
Den indeholder ingen spillogik — kun rendering, pakning, CI og sensor-laget, som spillet
linker.
Filosofien er *stabilitet før acceleration*: GPU-drivere (EGL/OpenGL) på enheden er
kendt ustabile, så alt kører på en obligatorisk software-sti (`SDL_Surface` +
`SDL_UpdateWindowSurface`, dvs. wl_shm på Wayland) — hardware-rendereren *sonderes*
kun i en isoleret child-proces, så et driver-crash aldrig kan crashe spillet.

## Repository-struktur

- `sensors/` — sensor-lag (accelerometer + magnetometer/kompas): kilder (sensord via
  system-D-Bus i isoleret child-proces, iio/sysfs, evdev, fil) + generisk analytik
  (hældning, ryk, puls, rolighed, feltstyrke, forstyrrelser, heading) + selftest.
  Statisk bibliotek `libskyggelund_sensors.a`, ingen eksterne afhængigheder (libdbus dlopen'es)
- `smoke/dual-path/` — "Dual-Path røgtest": portrætvindue, jordbrun baggrund,
  bevægelig prototype-karakter ved berøring, 60 FPS, hardware-probe + software-fallback
- `smoke/sensor-check/` — CLI `skyggelund-sensor-check` over sensor-laget (se nedenfor)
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
# Native (udviklingsmaskine, kræver libsdl2-dev) — bygger hele roden (sensors + begge smoke-mål):
cmake -S . -B build-native && cmake --build build-native
# Kun sensor-check (ingen SDL2 nødvendig):
cmake -S smoke/sensor-check -B build-sensor && cmake --build build-sensor
./build-sensor/skyggelund-sensor-check --selftest   # "[sensor-selftest] OK scenarier=17/17"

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
curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/install.sh | sh -s -- 0.5.0
```

Bagefter ligger app'en **"Skyggelund Smoke"** i app-rækken (eller kør `dual_path_smoke` i terminalen).

## Røgtest på enheden (on-device)

Også én enkelt kommandolinje:

```sh
curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/on-device-check.sh | sh
```

Scriptet installerer seneste RPM, kører røgtesten 25 sekunder (SFOS har ingen `timeout`,
derfor baggrund + sleep + kill), kører derefter sensor-selftest + 8 sekunders live
accelerometer-kørsel, analyserer loggene og udskriver en kopier-venlig rapport
mellem `=== KOPIÉR FRA HER ===` / `=== KOPIÉR TIL HER ===` med PASS/FAIL på: opstart,
software-rendering (wl_shm), SDL/GPU/EGL-fejl, SIGSEGV, loopback-sync, sensor-selftest
og live sensor-data fra hardware. Rapporten gemmes også på enheden i
`/tmp/skyggelund-rapport.txt`, fuld log i `/tmp/skyggelund-smoke-run.log`,
sensor-logs i `/tmp/skyggelund-sensor-*.log`.

## Sensor-lag (accelerometer) — data til alle spil-scenarier

`sensors/` leverer rå accelerometer-prøver i **g** (inkl. tyngdekraft) plus generiske,
game-agnostiske afledte mål — Skyggelund Saga bestemmer selv, hvad de betyder:

- **Verdensbalance** (rolig/præcis): `rollDeg`/`pitchDeg` (hældning fra tyngdekraft), `calm` (0..1 rolighed)
- **Ryst** (energi): `lin`/`shakePeak`/`shakeCount`/`jerk` (lineær bevægelse og ryk)
- **Tyngdekraft-puslespil** (kugle i labyrint): `gx/gy/gz` (tyngdekraftsvektor) eller `roll/pitch`
- **Hjertebanken** (rytmisk puls): `bpm`/`bpmConf` (dominerende puls 48–150 slag/min via autokorrelation)

Kilder (auto-rækkefølge): **sensord** (Sailfish sensor framework over system-D-Bus —
service og sensor-node opdages ved `ListNames`/`Introspect`, i en isoleret child-proces,
crash-sikkert), så **iio** (`/sys/bus/iio/devices`, `in_accel_*_raw`+`in_accel_scale`),
så **evdev** (`/dev/input/event*`), plus **file** til replay. libdbus dlopen'es ved
køretid, så der er ingen ekstra link-afhængighed; alle prøver normaliseres til g ved
autokalibrering (m/s²/g/mg detekteres automatisk). Alle kilder åbnes totalt isoleret:
sensord i forked child, og iio/evdev/file via `detail::openGuarded`/`runGuarded`
(fd overføres med SCM_RIGHTS; timeout → SIGKILL+høst), så et kernel-hang aldrig fryser
programmet. Puls-beregningen læser ringbufferne direkte (ingen kopier/allokeringer).

```sh
# På enheden eller i CI (qemu) — syntetiske scenarier uden hardware:
skyggelund-sensor-check --selftest          # logger "[sensor-selftest] OK scenarier=17/17"

# Live fra hardware, 10 sekunder, 10 linjer/s på stderr:
skyggelund-sensor-check --source auto --duration 10
# Eksplicit kilde eller replay:
skyggelund-sensor-check --source sensord --duration 30
skyggelund-sensor-check --source iio --duration 30
skyggelund-sensor-check --source evdev --device /dev/input/event3 --duration 30
skyggelund-sensor-check --source file:/tmp/optagelse.txt --loop --duration 60
```

I C++ (fra Skyggelund-Saga): link `libskyggelund_sensors.a`, inkluder
`<sensors/sensors.hpp>`, åbn en kilde med `makeAutoSource()`/`makeSensordSource()` og
kør hver prøve gennem `AccelAnalytics::push()` → `Frame`.

## Sensor-lag (magnetometer / kompas) — rå data, spillet bestemmer nord

`--mag` (CLI) eller `makeAutoMagSource()`/`makeSensordMagSource()` (C++) giver **rå**
magnetometer-prøver i kilde-enheder (sensord: typisk µT; iio: `in_mag_*_raw * in_mag_scale`)
— ingen retning fortolkes i fundamentet. Kilder: **sensord** (system-D-Bus, samme
isolerede child-proces + zombie-fri lukning som accelerometeret; properties prøves i
rækkefølgen `rawxyz`, `xyz`, …) så **iio**, plus **file** til replay.

`MagAnalytics::push()` → `MagFrame` giver samme slags generiske afledte mål:

- **Feltstyrke**: `mag` (|m|), `smooth` (EMA-udjævnet), `jerk` (|d mag/dt|)
- **Kompas/orientering**: `headingDeg` = nål-konvention `atan2(-x, y)` + `Config::headingOffsetDeg`, normaliseret til [0,360) — vinkel fra skærm-top med uret, så nålen peger op når toppen peger mod nord (forudsat sensor-akser følger skærmen). `headingTiltDeg` = tilt-kompenseret heading via `MagAnalytics::push(s, gx, gy, gz)` med tyngdekraftsvektoren fra `AccelAnalytics::Frame` — gyldig ved alle vinkler. `headingOffsetDeg` er den ENESTE enheds-afhængige konstant (rotation mellem sensor- og skærm-aksere om lodret). Kalibrér pr. enhed: peg toppen mod magnetisk nord, læs `heading`, sæt `offset = 360 - heading` — i røgtesten kan det sættes uden rebuild via `SKYGGELUND_HEADING_OFFSET`. Misvisning (magnetisk vs geografisk nord) og spillets greb-vinkel bestemmes af spillet selv
- **Forstyrrelser** (metal i nærheden): `distPeak`/`distCount` over et 0.6 s vindue
- **Rytmisk puls**: `bpm`/`bpmConf` (48–150 slag/min via autokorrelation, samme algoritme som accel)
- **Rolighed**: `calm` (0..1 ud fra relativ varians af feltstyrken)

```sh
skyggelund-sensor-check --selftest          # "[sensor-selftest] OK scenarier=17/17" (accel + mag)
skyggelund-sensor-check --mag --source auto --duration 10     # live kompas, rå værdier
skyggelund-sensor-check --mag --source file:/tmp/mag.txt --loop
```

I C++: `makeAutoMagSource()` / `makeFileMagSource(sti, loop)` → `IMagSource`, og
`MagAnalytics::push(MagSample)` → `MagFrame`.

## Sensor-fusion (accel + mag) — rå målinger OG stabil retning

`SensorFusion` (CLI: `--fusion [--source …] [--mag-source …]`) kombinerer de to kilder:
`pushAccel()`/`pushMag()` → `Fused` med **rå** `accelRaw`/`magRaw` + deres analytik
(`accel`/`mag`, inkl. rå `headingDeg`) OG den **stabiliserede** `headingDeg`:
tilt-kompenseret via tyngdekrafts-EMA fra accel + cirkulær (sin/cos) udjævning, så
retningen er korrekt og stabil uanset hvordan enheden holdes. Spillet vælger selv,
hvad det vil bruge. Selftest-scenarie: rullet 30° → stabil heading 53.1° mod rå 49.1°.

```sh
skyggelund-sensor-check --fusion --source auto --mag-source auto --duration 10
```

I C++: `SensorFusion fus; fus.pushAccel(a); fus.pushMag(m); fus.frame()` → `Fused`.

## Fra en ekstern maskine (SSH) — alternativ til on-device

```sh
JOLLA_HOST=nemo@10.42.42.42 ./tools/deploy_and_test.sh   # skriver rapport.txt lokalt
```

## Licens

GPLv3 — se [LICENSE](LICENSE).
