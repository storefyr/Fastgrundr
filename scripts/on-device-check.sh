#!/bin/sh
# ============================================================================
# Skyggelund Saga / Fastgrundr — on-device røgtest på Jolla Phone 2026.
#
# Henter seneste release-RPM, installerer den, kører røgtesten RUN_SECS
# sekunder, analyserer loggen og udskriver en kopier-venlig PASS/FAIL-rapport.
# Rapport-punkter: opstart, software-rendering (wl_shm), SDL/GPU/EGL-fejl,
# SIGSEGV, loopback-sync (to roller over 127.0.0.1 på samme enhed) samt
# sensor-laget: [6] syntetisk selftest, [7] live accelerometer, [8] live
# magnetometer (kompas, rå værdier), [9] live sensor-fusion (stabil heading)
# — hver med kilde + antal prøver.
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

echo "[1/7] Henter release-info for ${REPO} ..."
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

echo "[2/7] Downloader ${NAME} ..."
if ! fetch "$URL" "$TMP"; then
    echo "Fejl: download fejlede." >&2
    exit 1
fi

echo "[3/7] Installerer/opdaterer ${PKG} ..."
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
        *) echo "Advarsel: pkcon exit $rc." >&2 ;;
    esac
else
    echo "Advarsel: devel-su ikke fundet — antager at pakken allerede er installeret." >&2
fi
# Strengt tjek: kør KUN videre hvis installeret version matcher den downloadede RPM
# (ellers ville rapporten vise PASS med en forældet binær).
INSTALLED=$(rpm -q "$PKG" 2>/dev/null | sed -E "s/^${PKG}-//; s/\.aarch64\$//" || true)
WANTED_VER=$(printf '%s' "$NAME" | sed -E "s/^${PKG}-//; s/\.aarch64\.rpm\$//")
if [ "$INSTALLED" != "$WANTED_VER" ]; then
    echo "FEJL: installeret version ($INSTALLED) matcher ikke downloadet RPM ($WANTED_VER) — afbryder, så rapporten ikke bliver vildledende. Prøv igen (evt. tjek pkcon/devel-su)." >&2
    exit 1
fi

echo "[4/7] Kører røgtesten ${RUN_SECS}s (NB: 'timeout' findes ikke på SFOS — baggrund + sleep + kill) ..."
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

echo "[5/9] Kører sensor-selftest (syntetiske scenarier, ingen hardware nødvendig) ..."
SENSOR_BIN="/usr/bin/skyggelund-sensor-check"
SENSOR_ST_LOG="/tmp/skyggelund-sensor-selftest.log"
SENSOR_RUN_LOG="/tmp/skyggelund-sensor-run.log"
"$SENSOR_BIN" --selftest > "$SENSOR_ST_LOG" 2>&1
SENSOR_ST_EXIT=$?

echo "[6/9] Kører accelerometer live 8s (auto-kilde: sensord -> iio -> evdev) ..."
"$SENSOR_BIN" --source auto --duration 8 > "$SENSOR_RUN_LOG" 2>&1 &
SPID=$!
i=0
while [ "$i" -lt 12 ] && kill -0 "$SPID" 2>/dev/null; do
    sleep 1
    i=$((i + 1))
done
if kill -0 "$SPID" 2>/dev/null; then
    kill "$SPID" 2>/dev/null
fi
wait "$SPID" 2>/dev/null
SENSOR_RUN_EXIT=$?

echo "[7/9] Kører magnetometer (kompas) live 8s (auto-kilde: sensord -> iio) ..."
SENSOR_MAG_LOG="/tmp/skyggelund-sensor-mag-run.log"
"$SENSOR_BIN" --mag --source auto --duration 8 > "$SENSOR_MAG_LOG" 2>&1 &
MPID=$!
i=0
while [ "$i" -lt 12 ] && kill -0 "$MPID" 2>/dev/null; do
    sleep 1
    i=$((i + 1))
done
if kill -0 "$MPID" 2>/dev/null; then
    kill "$MPID" 2>/dev/null
fi
wait "$MPID" 2>/dev/null
SENSOR_MAG_EXIT=$?

echo "[8/9] Kører sensor-fusion (accel+mag, stabil heading) live 8s ..."
SENSOR_FUSION_LOG="/tmp/skyggelund-sensor-fusion-run.log"
"$SENSOR_BIN" --fusion --source auto --mag-source auto --duration 8 > "$SENSOR_FUSION_LOG" 2>&1 &
FPID=$!
i=0
while [ "$i" -lt 12 ] && kill -0 "$FPID" 2>/dev/null; do
    sleep 1
    i=$((i + 1))
done
if kill -0 "$FPID" 2>/dev/null; then
    kill "$FPID" 2>/dev/null
fi
wait "$FPID" 2>/dev/null
SENSOR_FUSION_EXIT=$?

echo "[9/9] Analyserer log ..."
opstart=$(grep -c "Dual-Path røgtest starter" "$RUN_LOG" 2>/dev/null || true)
software=$(grep -Ec "software-renderer OK|software-fallback|software-sti" "$RUN_LOG" 2>/dev/null || true)
fatal=$(grep -c "FATAL" "$RUN_LOG" 2>/dev/null || true)
sigsegv=$(grep -ci "segmentation fault" "$RUN_LOG" 2>/dev/null || true)
loopback=$(grep -c "loopback-sync\] OK" "$RUN_LOG" 2>/dev/null || true)
gpu_linjer=$(grep -Ein "EGL|OpenGL|opengl|GPU|ACCELERATED|render-driver" "$RUN_LOG" 2>/dev/null || true)

st_ok=$(grep -c "sensor-selftest\] OK" "$SENSOR_ST_LOG" 2>/dev/null || true)
s_kilde=$(grep -m1 "^\[sensor\]\[INFO\] kilde=" "$SENSOR_RUN_LOG" 2>/dev/null | sed -E 's/.*kilde=([a-z]+).*/\1/' || true)
s_samples=$(grep -c "^\[accel\]" "$SENSOR_RUN_LOG" 2>/dev/null || true)
s_mag=$(sed -n 's/.*gennemsnitlig_mag=\([0-9.]*\).*/\1/p' "$SENSOR_RUN_LOG" 2>/dev/null | tail -n 1)
s_uddrag=$(grep -E "^\[sensor\]|^\[accel\]|sensord-child" "$SENSOR_RUN_LOG" 2>/dev/null | head -n 10)
m_kilde=$(grep -m1 "^\[sensor\]\[INFO\] kilde=" "$SENSOR_MAG_LOG" 2>/dev/null | sed -E 's/.*kilde=([a-z]+).*/\1/' || true)
m_samples=$(grep -c "^\[mag\]" "$SENSOR_MAG_LOG" 2>/dev/null || true)
m_mag=$(sed -n 's/.*gennemsnitlig_mag=\([0-9.]*\).*/\1/p' "$SENSOR_MAG_LOG" 2>/dev/null | tail -n 1)
m_uddrag=$(grep -E "^\[sensor\]|^\[mag\]|sensord-child" "$SENSOR_MAG_LOG" 2>/dev/null | head -n 10)
f_kilde=$(grep -m1 "^\[sensor\]\[INFO\] kilde=" "$SENSOR_FUSION_LOG" 2>/dev/null | sed -E 's/.*kilde=([a-z+]+).*/\1/' || true)
f_samples=$(grep -c "^\[fusion\]" "$SENSOR_FUSION_LOG" 2>/dev/null || true)
f_heading=$(sed -n 's/.*sensor=fusion heading=\([-0-9.]*\).*/\1/p' "$SENSOR_FUSION_LOG" 2>/dev/null | tail -n 1)
f_uddrag=$(grep -E "^\[sensor\]|^\[fusion\]|sensord-child" "$SENSOR_FUSION_LOG" 2>/dev/null | head -n 10)

if [ "$opstart" -gt 0 ] && [ "$software" -gt 0 ] && [ "$fatal" -eq 0 ] && [ "$sigsegv" -eq 0 ] && [ "$EXIT_KODE" != "139" ] && [ "$loopback" -gt 0 ] \
   && [ "$st_ok" -gt 0 ] && [ "$SENSOR_ST_EXIT" != "139" ] \
   && [ -n "$s_kilde" ] && [ "$s_samples" -ge 10 ] && [ "$SENSOR_RUN_EXIT" != "139" ] \
   && [ -n "$m_kilde" ] && [ "$m_samples" -ge 10 ] && [ "$SENSOR_MAG_EXIT" != "139" ] \
   && [ -n "$f_kilde" ] && [ "$f_samples" -ge 10 ] && [ "$SENSOR_FUSION_EXIT" != "139" ]; then
    resultat="PASS"
else
    resultat="FAIL"
fi

if [ "$opstart" -gt 0 ]; then s1="OK"; else s1="FEJL"; fi
if [ "$software" -gt 0 ]; then s2="OK"; else s2="FEJL"; fi
if [ "$fatal" -eq 0 ]; then s3="ingen FATAL"; else s3="FATAL fundet ($fatal)"; fi
if [ "$sigsegv" -eq 0 ] && [ "$EXIT_KODE" != "139" ]; then s4="nej (exit=$EXIT_KODE)"; else s4="JA — crash! (exit=$EXIT_KODE)"; fi
if [ "$loopback" -gt 0 ]; then s5="OK"; else s5="FEJL"; fi
if [ "$st_ok" -gt 0 ] && [ "$SENSOR_ST_EXIT" != "139" ]; then s6="OK (exit=$SENSOR_ST_EXIT)"; else s6="FEJL (exit=$SENSOR_ST_EXIT)"; fi
if [ -n "$s_kilde" ] && [ "$s_samples" -ge 10 ] && [ "$SENSOR_RUN_EXIT" != "139" ]; then s7="OK kilde=$s_kilde prøver=$s_samples mag=${s_mag:-?}g"; else s7="FEJL kilde=${s_kilde:-ingen} prøver=$s_samples exit=$SENSOR_RUN_EXIT"; fi
if [ -n "$m_kilde" ] && [ "$m_samples" -ge 10 ] && [ "$SENSOR_MAG_EXIT" != "139" ]; then s8="OK kilde=$m_kilde prøver=$m_samples mag=${m_mag:-?} (rå)"; else s8="FEJL kilde=${m_kilde:-ingen} prøver=$m_samples exit=$SENSOR_MAG_EXIT"; fi
if [ -n "$f_kilde" ] && [ "$f_samples" -ge 10 ] && [ "$SENSOR_FUSION_EXIT" != "139" ]; then s9="OK kilde=$f_kilde prøver=$f_samples heading=${f_heading:-?}"; else s9="FEJL kilde=${f_kilde:-ingen} prøver=$f_samples exit=$SENSOR_FUSION_EXIT"; fi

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
    echo "[6] Sensor-selftest (syntetiske scenarier) $s6"
    echo "[7] Live accelerometer fra hardware ... $s7"
    echo "[8] Live magnetometer (kompas) ... $s8"
    echo "[9] Live sensor-fusion (accel+mag) . $s9"
    echo
    echo "--- sensor-log (kilde + første prøver) ---"
    if [ -n "$s_uddrag" ]; then
        echo "$s_uddrag"
    else
        echo "(ingen)"
    fi
    echo
    echo "--- mag-log (kilde + første prøver) ---"
    if [ -n "$m_uddrag" ]; then
        echo "$m_uddrag"
    else
        echo "(ingen)"
    fi
    echo
    echo "--- fusion-log (kilde + første prøver) ---"
    if [ -n "$f_uddrag" ]; then
        echo "$f_uddrag"
    else
        echo "(ingen)"
    fi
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
echo "Fuld log: $RUN_LOG — sensor-logs: $SENSOR_ST_LOG / $SENSOR_RUN_LOG / $SENSOR_MAG_LOG / $SENSOR_FUSION_LOG — rapport gemt på enheden: $RAPPORT"
[ "$resultat" = "PASS" ]
