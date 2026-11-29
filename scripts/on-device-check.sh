#!/bin/sh
# ============================================================================
# Skyggelund Saga / Fastgrundr — on-device røgtest på Jolla Phone 2026.
#
# Henter seneste release-RPM, installerer den, kører røgtesten RUN_SECS
# sekunder, analyserer loggen og udskriver en kopier-venlig PASS/FAIL-rapport.
# Rapport-punkter: opstart, software-rendering (wl_shm), SDL/GPU/EGL-fejl,
# SIGSEGV, loopback-sync (127.0.0.1) og to-spiller på samme skærm.
#
# ÉN kommandolinje i telefonens terminal (pipe-formen virker, fordi scriptet
# re-exec'er sig selv med stdin fra /dev/tty, så devel-su stadig kan spørge
# om kodeord):
#   curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/on-device-check.sh | sh
# Alternativt to trin (samme resultat):
#   curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/on-device-check.sh -o /tmp/skyggelund-check.sh && sh /tmp/skyggelund-check.sh
#
# Valgfrit argument = ønsket version (f.eks. "0.2.0") eller release-nr (f.eks. "1"):
#   curl -fsSL .../scripts/on-device-check.sh | sh -s -- 0.2.0
# RUN_SECS sættes via miljøvariabel (standard 25).
# ============================================================================
set -u

REPO="storefyr/Fastgrundr"
BRANCH="${SKYGGELUND_BRANCH:-main}"
API="https://api.github.com/repos/${REPO}/releases/latest"
PKG="skyggelund-smoke"
BIN="/usr/bin/dual_path_smoke"
TMP="${TMPDIR:-/tmp}/${PKG}-latest.aarch64.rpm"
RUN_LOG="/tmp/skyggelund-smoke-run.log"
RAPPORT="/tmp/skyggelund-rapport.txt"
RUN_SECS="${RUN_SECS:-25}"
SELF_URL="${SKYGGELUND_SELF_URL:-https://raw.githubusercontent.com/${REPO}/${BRANCH}/scripts/on-device-check.sh}"

fetch() {
    url="$1"
    out="${2:-}"
    if command -v curl >/dev/null 2>&1; then
        if [ -n "$out" ]; then curl -fsSL "$url" -o "$out"; else curl -fsSL "$url"; fi
    elif command -v wget >/dev/null 2>&1; then
        if [ -n "$out" ]; then wget -qO "$out" "$url"; else wget -qO- "$url"; fi
    else
        echo "Fejl: curl eller wget kræves" >&2
        return 1
    fi
}

# Bootstrap til én-linjes-kørsel (curl ... | sh): hvis stdin ikke er en terminal,
# hent scriptet til en fil og kør det igen med stdin fra /dev/tty, så devel-su
# stadig kan spørge om kodeord på terminalen.
if [ ! -t 0 ] && [ -z "${SKYGGELUND_REEXEC:-}" ]; then
    tmp="/tmp/$(basename "$SELF_URL")"
    ok=0
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$SELF_URL" -o "$tmp" && ok=1
    fi
    if [ "$ok" -eq 0 ] && command -v wget >/dev/null 2>&1; then
        wget -qO "$tmp" "$SELF_URL" && ok=1
    fi
    if [ "$ok" -eq 1 ] && [ -s "$tmp" ]; then
        SKYGGELUND_REEXEC=1
        if sh -c 'exec < /dev/tty' 2>/dev/null; then
            exec sh "$tmp" "$@" < /dev/tty
        else
            exec sh "$tmp" "$@"
        fi
    fi
    echo "Advarsel: kører uden terminal på stdin — devel-su kan muligvis ikke spørge om kodeord." >&2
    echo "Tip: brug to-trins-formen:  curl -fsSL $SELF_URL -o $tmp && sh $tmp" >&2
fi

WANT="${1:-}"
if [ -n "$WANT" ]; then
    WANT=$(printf '%s' "$WANT" | sed -E 's/^v//')
    echo "Ønsker version: ${WANT} (venter indtil den findes; prøver hver 12. sekund)"
fi

echo "[1/5] Henter release-info for ${REPO} ..."
attempt=0
URL=""
while :; do
    attempt=$((attempt + 1))
    URL=""
    if JSON=$(fetch "$API"); then
        if [ -n "$WANT" ]; then
            case "$WANT" in
                *.*) PAT="${PKG}-${WANT}-[0-9]*\\.aarch64\\.rpm$" ;;
                *)   PAT="[-]${WANT}\\.aarch64\\.rpm$" ;;
            esac
            URL=$(printf '%s\n' "$JSON" | grep -oE '"browser_download_url": *"[^"]*aarch64\.rpm"' \
                | sed -E 's/^.*"([^"]*)"$/\1/' | grep -E "$PAT" | sort -V | tail -n 1)
        else
            URL=$(printf '%s\n' "$JSON" | grep -oE '"browser_download_url": *"[^"]*aarch64\.rpm"' \
                | sed -E 's/^.*"([^"]*)"$/\1/' | sort -V | tail -n 1)
        fi
    fi
    if [ -n "$URL" ]; then
        break
    fi
    if [ "$attempt" -ge 100 ]; then
        echo "Fejl: fandt ikke ${WANT:+version $WANT }efter 100 forsøg (~20 min)." >&2
        exit 1
    fi
    echo "Ikke klar endnu (forsøg ${attempt}) — prøver igen om 12s ..."
    sleep 12
done
NAME=${URL##*/}
echo "Seneste RPM: ${NAME}"

echo "[2/5] Downloader ${NAME} ..."
if ! fetch "$URL" "$TMP"; then
    echo "Fejl: download fejlede." >&2
    exit 1
fi

echo "[3/5] Installerer/opdaterer ${PKG} ..."
if command -v devel-su >/dev/null 2>&1; then
    rc=1
    attempt=0
    while [ "$attempt" -lt 2 ]; do
        if devel-su pkcon install-local -y --allow-untrusted "$TMP"; then
            rc=0
            break
        fi
        rc=$?
        attempt=$((attempt + 1))
        if [ "$rc" -ne 1 ]; then
            break
        fi
        echo "devel-su fejlede (exit 1) — prøv igen og tast kodeordet." >&2
    done
    case "$rc" in
        0) echo "Installeret/opdateret: $(rpm -q "$PKG")" ;;
        5) echo "Allerede nyeste version — fortsætter." ;;
        *) echo "Advarsel: pkcon exit $rc — fortsætter med kørsel alligevel." >&2 ;;
    esac
else
    echo "Advarsel: devel-su ikke fundet — antager at pakken allerede er installeret." >&2
fi

echo "[4/5] Kører røgtesten ${RUN_SECS}s (NB: 'timeout' findes ikke på SFOS — baggrund + sleep + kill) ..."
"$BIN" > "$RUN_LOG" 2>&1 &
PID=$!
i=0
while [ "$i" -lt "$RUN_SECS" ] && kill -0 "$PID" 2>/dev/null; do
    sleep 1
    i=$((i + 1))
done
if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
fi
for p in $(ps | grep "[d]ual_path_smoke" | awk '{print $1}'); do
    kill "$p" 2>/dev/null
done
wait "$PID" 2>/dev/null
EXIT_KODE=$?

echo "[5/5] Analyserer log ..."
opstart=$(grep -c "Dual-Path røgtest starter" "$RUN_LOG" 2>/dev/null || true)
software=$(grep -Ec "software-renderer OK|software-fallback|software-sti" "$RUN_LOG" 2>/dev/null || true)
fatal=$(grep -c "FATAL" "$RUN_LOG" 2>/dev/null || true)
sigsegv=$(grep -ci "segmentation fault" "$RUN_LOG" 2>/dev/null || true)
loopback=$(grep -c "loopback-sync\] OK" "$RUN_LOG" 2>/dev/null || true)
twoplayer=$(grep -c "twoplayer\] OK" "$RUN_LOG" 2>/dev/null || true)
gpu_linjer=$(grep -Ein "EGL|OpenGL|opengl|GPU|ACCELERATED|render-driver" "$RUN_LOG" 2>/dev/null || true)

if [ "$opstart" -gt 0 ] && [ "$software" -gt 0 ] && [ "$fatal" -eq 0 ] && [ "$sigsegv" -eq 0 ] && [ "$EXIT_KODE" != "139" ] && [ "$loopback" -gt 0 ] && [ "$twoplayer" -gt 0 ]; then
    resultat="PASS"
else
    resultat="FAIL"
fi

if [ "$opstart" -gt 0 ]; then s1="OK"; else s1="FEJL"; fi
if [ "$software" -gt 0 ]; then s2="OK"; else s2="FEJL"; fi
if [ "$fatal" -eq 0 ]; then s3="ingen FATAL"; else s3="FATAL fundet ($fatal)"; fi
if [ "$sigsegv" -eq 0 ] && [ "$EXIT_KODE" != "139" ]; then s4="nej (exit=$EXIT_KODE)"; else s4="JA — crash! (exit=$EXIT_KODE)"; fi
if [ "$loopback" -gt 0 ]; then s5="OK"; else s5="FEJL"; fi
if [ "$twoplayer" -gt 0 ]; then s6="OK"; else s6="FEJL"; fi

{
    echo "=============================================================="
    echo " RAPPORT — Dual-Path røgtest på Jolla Phone 2026"
    echo "=============================================================="
    echo "Dato:        $(date '+%Y-%m-%d %H:%M:%S')"
    echo "RPM:         $NAME"
    echo "Installeret: $(rpm -q "$PKG" 2>/dev/null || echo '?')"
    echo "Kørsel:      exit=$EXIT_KODE efter højst ${RUN_SECS}s (143 = dræbt efter tiden = kørte stabilt; 139 = SIGSEGV)"
    echo
    echo "[1] Succesfuld opstart ............. $s1"
    echo "[2] Software-rendering bekræftet ... $s2   (SDL_Surface / wl_shm)"
    echo "[3] SDL/GPU/EGL-fejl ............... $s3"
    echo "[4] SIGSEGV ........................ $s4"
    echo "[5] Loopback-sync (2 roller, 127.0.0.1) $s5"
    echo "[6] To-spiller samme skærm ........ $s6   (magiker=venstre, ranger=højre)"
    echo
    echo "--- SDL/GPU/EGL-linjer fra loggen (ACCELERATED NULL er forventet uden GPU) ---"
    if [ -n "$gpu_linjer" ]; then
        echo "$gpu_linjer"
    else
        echo "(ingen)"
    fi
    echo
    echo "--------------------------------------------------------------"
    echo " SAMLET RESULTAT: $resultat"
    echo "=============================================================="
} > "$RAPPORT"

echo
echo "=== KOPIÉR FRA HER (kopiér ind i PR/issue) ==="
cat "$RAPPORT"
echo "=== KOPIÉR TIL HER ==="
echo
echo "Fuld log: $RUN_LOG — rapport gemt på enheden: $RAPPORT"
[ "$resultat" = "PASS" ]
