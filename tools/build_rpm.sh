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
#   2. Bygger RPM'en med Sailfish SDK:
#        - mb2  hvis den findes (byggemotoren inde i SDK'en), ellers
#        - sfdk hvis den findes (host-værktøjet, auto-detekterer rpm/*.spec).
#   3. Kopierer den færdige aarch64-RPM til build/.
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
    rm -rf "$WORK"
elif command -v sfdk >/dev/null 2>&1; then
    # sfdk kører i repo-roden og bruger rpm/*.spec + Source0-tarball i roden.
    # Bemærk: ved sfdk hentes versionen fra spec-filen (ikke fra argument 1).
    if [ "$VERSION" != "$SPEC_VERSION" ]; then
        log WARN "sfdk bruger versionen i spec-filen ($SPEC_VERSION); argumentet '$VERSION' ignoreres."
    fi
    log INFO "Bygger med sfdk (target: $TARGET) ..."
    sfdk build -t "$TARGET"
    RPM=$(find "$REPO_ROOT/rpmbuild" "$HOME/rpmbuild" -name 'skyggelund-smoke-*.aarch64.rpm' 2>/dev/null | sort | tail -n 1 || true)
else
    log FATAL "Hverken mb2 eller sfdk blev fundet — installer Sailfish SDK først."
    rm -f "$TARBALL"
    exit 1
fi

if [ -z "$RPM" ]; then
    log FATAL "Ingen aarch64-RPM blev produceret — se byggeloggen ovenfor."
    rm -f "$TARBALL"
    exit 1
fi

# --- 3. Kopier resultatet til build/ -----------------------------------------
cp "$RPM" build/
rm -f "$TARBALL"
log OK "RPM klar: build/$(basename "$RPM")"
log INFO "Deploy med: JOLLA_HOST=<vært> ./tools/deploy_and_test.sh"
