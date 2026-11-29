#!/bin/sh
# ============================================================================
# build_rpm.sh — byg en aarch64-RPM af "Dual-Path røgtesten" med Sailfish SDK.
#
# Kør fra repo-roden:
#   ./tools/build_rpm.sh [VERSION] [TARGET]
#
#   VERSION   pakkeversion, standard: værdien "Version:" i rpm/skyggelund-smoke.spec
#   TARGET    Sailfish-mål, standard: SailfishOS-latest-aarch64
#
# Hvad scriptet gør (uden manuel indgriben):
#   1. Laver et kildetræ af HEAD som Source0-tarball (git archive).
#   2. Bygger RPM'en med første tilgængelige bygger:
#        - mb2      hvis den findes (Sailfish SDK byggemotor), ellers
#        - sfdk     hvis den findes (Sailfish SDK host-værktøj), ellers
#        - rpmbuild hvis den findes (generisk Linux/CI: kræver at
#                   aarch64-cross-værktøjskæden og arm64 SDL2 allerede er
#                   installeret, f.eks. `apt install gcc-aarch64-linux-gnu
#                   g++-aarch64-linux-gnu rpm libsdl2-dev:arm64`).
#   3. Kopierer den færdige aarch64-RPM til build/.
#
# Miljøvariabler:
#   RPM_BUILD_CMAKE_ARGS   ekstra cmake-argumenter til spec'ens %build,
#                          f.eks. "-DCMAKE_TOOLCHAIN_FILE=/sti/toolchain.cmake"
#                          ved cross-build uden for Sailfish SDK.
#
# Bemærk: kun committede ændringer pakkes (git archive HEAD).
# ============================================================================

set -eu

REPO_ROOT=$(git rev-parse --show-toplevel)
cd "$REPO_ROOT"

SPEC="rpm/skyggelund-smoke.spec"
TARGET="${2:-SailfishOS-latest-aarch64}"
SPEC_VERSION=$(sed -n 's/^Version:[[:space:]]*//p' "$SPEC" | head -n 1)
VERSION="${1:-$SPEC_VERSION}"
TARBALL="skyggelund-smoke-$VERSION.tar.gz"

log() { printf '[build-rpm][%s] %s\n' "$1" "$2"; }

[ -f "$SPEC" ] || { log FATAL "Mangler $SPEC — kør scriptet fra repo-roden."; exit 1; }
command -v git >/dev/null 2>&1 || { log FATAL "git blev ikke fundet."; exit 1; }

log INFO "Version: $VERSION   Target: $TARGET"

# --- 1. Kildetræ som Source0-tarball ----------------------------------------
log INFO "Laver kildetræ: $TARBALL (git archive HEAD)"
git archive --format=tar.gz --prefix="skyggelund-smoke-$VERSION/" -o "$TARBALL" HEAD

mkdir -p build

# --- 2. Byg RPM'en ------------------------------------------------------------
RPM=""
if command -v mb2 >/dev/null 2>&1; then
    # Byg i et midlertidigt arbejdsrum, så repo-roden ikke fyldes med rpmbuild/
    WORK=$(mktemp -d)
    cp "$SPEC" "$TARBALL" "$WORK/"
    sed -i "s/^Version:.*/Version:        $VERSION/" "$WORK/$(basename "$SPEC")"
    log INFO "Bygger med mb2 (target: $TARGET) ..."
    (cd "$WORK" && mb2 -t "$TARGET" -s "$(basename "$SPEC")")
    RPM=$(find "$WORK/rpmbuild/RPMS" -name 'skyggelund-smoke-*.aarch64.rpm' 2>/dev/null | sort | tail -n 1 || true)
elif command -v sfdk >/dev/null 2>&1; then
    # sfdk kører i repo-roden og bruger rpm/*.spec + Source0-tarball i roden.
    # Bemærk: ved sfdk hentes versionen fra spec-filen (ikke fra argument 1).
    if [ "$VERSION" != "$SPEC_VERSION" ]; then
        log WARN "sfdk bruger versionen i spec-filen ($SPEC_VERSION); argumentet '$VERSION' ignoreres."
    fi
    log INFO "Bygger med sfdk (target: $TARGET) ..."
    sfdk build -t "$TARGET"
    RPM=$(find "$REPO_ROOT/rpmbuild" "$HOME/rpmbuild" -name 'skyggelund-smoke-*.aarch64.rpm' 2>/dev/null | sort | tail -n 1 || true)
elif command -v rpmbuild >/dev/null 2>&1; then
    # Generisk fallback: almindelig rpmbuild (f.eks. CI eller en hvilken som
    # helst Linux-maskine med cross-værktøjskæden installeret). Afhængigheder
    # håndteres uden på rpm-databasen (--nodeps), og arkitekturen sættes til
    # aarch64 så pakken får korrekt navn (RPMS/aarch64/...).
    WORK=$(mktemp -d)
    mkdir -p "$WORK/BUILD" "$WORK/RPMS" "$WORK/SOURCES" "$WORK/SPECS" "$WORK/SRPMS"
    cp "$TARBALL" "$WORK/SOURCES/"
    SPEC_COPY="$WORK/SPECS/$(basename "$SPEC")"
    cp "$SPEC" "$SPEC_COPY"
    sed -i "s/^Version:.*/Version:        $VERSION/" "$SPEC_COPY"
    if [ -n "${RPM_BUILD_CMAKE_ARGS:-}" ]; then
        sed -i "s|cmake -S smoke/dual-path -B build -DCMAKE_BUILD_TYPE=Release|cmake -S smoke/dual-path -B build -DCMAKE_BUILD_TYPE=Release $RPM_BUILD_CMAKE_ARGS|" "$SPEC_COPY"
    fi
    log INFO "Bygger med rpmbuild (topdir: $WORK) ..."
    rpmbuild -bb --nodeps --target aarch64-linux \
        --define "_topdir $WORK" \
        --define "_arch aarch64" \
        --define "__os_install_post %{nil}" \
        "$SPEC_COPY"
    RPM=$(find "$WORK/RPMS" -name 'skyggelund-smoke-*.aarch64.rpm' 2>/dev/null | sort | tail -n 1 || true)
else
    log FATAL "Hverken mb2, sfdk eller rpmbuild blev fundet — installer Sailfish SDK eller cross-værktøjskæden (gcc-aarch64-linux-gnu, rpm)."
    rm -f "$TARBALL"
    exit 1
fi

if [ -z "$RPM" ]; then
    log FATAL "Ingen aarch64-RPM blev produceret — se byggeloggen ovenfor."
    rm -rf "${WORK:-}" "$TARBALL"
    exit 1
fi

# --- 3. Kopier resultatet til build/ -----------------------------------------
cp "$RPM" build/
rm -rf "${WORK:-}"
rm -f "$TARBALL"
log OK "RPM klar: build/$(basename "$RPM")"
log INFO "Deploy med: JOLLA_HOST=<vært> ./tools/deploy_and_test.sh"
