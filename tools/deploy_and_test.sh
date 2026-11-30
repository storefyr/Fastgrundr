#!/bin/sh
# ============================================================================
# deploy_and_test.sh — automatiseret deployment og validering af
# "Dual-Path røgtesten" på Jolla Phone 2026 (aarch64 / Wayland).
#
# Scriptet gennemfører hele kæden uden manuel indgriben:
#   1. Henter den byggede aarch64-RPM til enheden (scp).
#   2. Installerer pakken på enheden (pkcon).
#   3. Kører røgtesten med timeout og henter log + exit-kode hjem.
#   4. Skriver en rapport (rapport.txt) med fokus på:
#        - succesfuld opstart
#        - SDL-fejl (GPU/EGL)
#        - SIGSEGV (exit-kode 139 / "Segmentation fault")
#        - bekræftelse af software-rendering (SDL_Surface / wl_shm)
#        - loopback-sync mellem de to roller over 127.0.0.1
#        - sensor-laget: syntetisk selftest + live accelerometer (sensord/evdev)
#
# Forudsætninger:
#   - SSH-nøgleadgang til enheden (ingen password-prompt), eller sæt
#     JOLLA_PASS, så devel-su kan besvare password via SSH_ASKPASS.
#   - En RPM bygget med tools/build_rpm.sh (ellers sæt RPM_LOCAL manuelt).
#
# Konfiguration via miljøvariabler:
#   JOLLA_HOST    ssh-vært, standard: nemo@10.42.42.42 (USB-netværk)
#   JOLLA_PASS    valgfrit password til devel-su på enheden
#   RPM_LOCAL     sti til lokal aarch64-RPM (standard: nyeste i build/)
#   RUN_TIMEOUT   køretid på enheden i sekunder, standard: 30
#   REPORT        sti til rapportfil, standard: rapport.txt
#   LOCAL_LOG_DIR map til rå logs, standard: logs/
#
# Brug:
#   JOLLA_HOST=nemo@10.42.42.42 ./tools/deploy_and_test.sh
#
# Exit-kode fra scriptet: 0 = rapporten er PASS, 1 = FAIL eller fejl.
# ============================================================================

set -eu

JOLLA_HOST="${JOLLA_HOST:-nemo@10.42.42.42}"
JOLLA_PASS="${JOLLA_PASS:-}"
RUN_TIMEOUT="${RUN_TIMEOUT:-30}"
REMOTE_DIR="/tmp/skyggelund-smoke"
REMOTE_RPM="$REMOTE_DIR/skyggelund-smoke.rpm"
REMOTE_BIN="/usr/bin/dual_path_smoke"
REMOTE_SENSOR="/usr/bin/skyggelund-sensor-check"
REPORT="${REPORT:-rapport.txt}"
LOCAL_LOG_DIR="${LOCAL_LOG_DIR:-logs}"
SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=10"

log() { printf '[deploy][%s] %s\n' "$1" "$2"; }

# --- 0. Find lokal RPM ---------------------------------------------------------
if [ -z "${RPM_LOCAL:-}" ]; then
    RPM_LOCAL=$(ls -t build/skyggelund-smoke-*.aarch64.rpm 2>/dev/null | head -n 1 || true)
fi
if [ -z "${RPM_LOCAL:-}" ] || [ ! -f "$RPM_LOCAL" ]; then
    log FATAL "Ingen aarch64-RPM fundet. Kør først tools/build_rpm.sh, eller sæt RPM_LOCAL."
    exit 1
fi
log INFO "Bruger RPM: $RPM_LOCAL"
log INFO "Målvært: $JOLLA_HOST"

command -v ssh >/dev/null 2>&1 || { log FATAL "ssh blev ikke fundet."; exit 1; }
command -v scp >/dev/null 2>&1 || { log FATAL "scp blev ikke fundet."; exit 1; }

mkdir -p "$LOCAL_LOG_DIR"

# --- 1. Hent RPM til enheden ----------------------------------------------------
log INFO "Henter RPM til $JOLLA_HOST:$REMOTE_RPM ..."
ssh $SSH_OPTS "$JOLLA_HOST" "mkdir -p '$REMOTE_DIR'"
scp $SSH_OPTS "$RPM_LOCAL" "$JOLLA_HOST:$REMOTE_RPM"
log OK "RPM overført"

# --- 2. Installer på enheden ----------------------------------------------------
if ssh $SSH_OPTS "$JOLLA_HOST" "pkcon install-local -y '$REMOTE_RPM'" >/dev/null 2>&1; then
    log OK "Pakken installeret med pkcon"
elif [ -n "$JOLLA_PASS" ]; then
    # devel-su beder om password — besvar det via SSH_ASKPASS
    askpass=$(mktemp)
    printf '#!/bin/sh\necho "%s"\n' "$JOLLA_PASS" > "$askpass"
    chmod +x "$askpass"
    SSH_ASKPASS="$askpass" SSH_ASKPASS_REQUIRE=force DISPLAY=none \
        ssh $SSH_OPTS "$JOLLA_HOST" "devel-su -c \"pkcon install-local -y '$REMOTE_RPM'\""
    rm -f "$askpass"
    log OK "Pakken installeret med devel-su + pkcon"
else
    log FATAL "Installation fejlede. Sæt JOLLA_PASS (devel-su) eller brug en SSH-nøgle med pkcon-rettigheder."
    exit 1
fi
ssh $SSH_OPTS "$JOLLA_HOST" "rpm -q skyggelund-smoke" >/dev/null
log OK "Verificeret på enheden: rpm -q skyggelund-smoke"
log INFO "På enheden kan røgtesten nu startes uden terminal/mapper: app'en 'Skyggelund Smoke' i launcher'en (eller kommandoen: dual_path_smoke)"

# --- 3. Kør røgtesten på enheden og hent log + exit-kode ------------------------
log INFO "Kører røgtesten i ${RUN_TIMEOUT}s på enheden ..."
# Bemærk: "echo \$?" sendes bogstaveligt til enheden, så exit-koden fra
# timeout/røgtesten skrives til exit.kode (ikke ssh's egen exit-kode).
ssh $SSH_OPTS "$JOLLA_HOST" \
    "timeout ${RUN_TIMEOUT}s '$REMOTE_BIN' > '$REMOTE_DIR/run.log' 2>&1; echo \$? > '$REMOTE_DIR/exit.kode'"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/run.log" "$LOCAL_LOG_DIR/run.log"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/exit.kode" "$LOCAL_LOG_DIR/exit.kode"
log OK "Rå log hentet: $LOCAL_LOG_DIR/run.log"

# --- 3b. Sensor-check på enheden (selftest + live 10s, auto-kilde) --------------
log INFO "Kører sensor-selftest og live sensor-kørsel på enheden ..."
ssh $SSH_OPTS "$JOLLA_HOST" \
    "'$REMOTE_SENSOR' --selftest > '$REMOTE_DIR/sensor-selftest.log' 2>&1; echo \\$? > '$REMOTE_DIR/sensor-selftest.exit'"
ssh $SSH_OPTS "$JOLLA_HOST" \
    "'$REMOTE_SENSOR' --source auto --duration 10 > '$REMOTE_DIR/sensor-run.log' 2>&1; echo \\$? > '$REMOTE_DIR/sensor-run.exit'"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-selftest.log" "$LOCAL_LOG_DIR/sensor-selftest.log"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-selftest.exit" "$LOCAL_LOG_DIR/sensor-selftest.exit"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-run.log" "$LOCAL_LOG_DIR/sensor-run.log"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-run.exit" "$LOCAL_LOG_DIR/sensor-run.exit"
ssh $SSH_OPTS "$JOLLA_HOST" \
    "'$REMOTE_SENSOR' --mag --source auto --duration 10 > '$REMOTE_DIR/sensor-mag-run.log' 2>&1; echo \\$? > '$REMOTE_DIR/sensor-mag-run.exit'"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-mag-run.log" "$LOCAL_LOG_DIR/sensor-mag-run.log"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-mag-run.exit" "$LOCAL_LOG_DIR/sensor-mag-run.exit"
ssh $SSH_OPTS "$JOLLA_HOST" \
    "'$REMOTE_SENSOR' --fusion --source auto --mag-source auto --duration 10 > '$REMOTE_DIR/sensor-fusion-run.log' 2>&1; echo \\$? > '$REMOTE_DIR/sensor-fusion-run.exit'"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-fusion-run.log" "$LOCAL_LOG_DIR/sensor-fusion-run.log"
scp $SSH_OPTS "$JOLLA_HOST:$REMOTE_DIR/sensor-fusion-run.exit" "$LOCAL_LOG_DIR/sensor-fusion-run.exit"
log OK "Sensor-logs hentet: $LOCAL_LOG_DIR/sensor-*.log"

# --- 4. Analyse og rapport -------------------------------------------------------
RUN_LOG="$LOCAL_LOG_DIR/run.log"
EXIT_KODE=$(cat "$LOCAL_LOG_DIR/exit.kode")

opstart=$(grep -c "Dual-Path røgtest starter" "$RUN_LOG" || true)
software=$(grep -Ec "software-renderer OK|software-fallback|software-sti" "$RUN_LOG" || true)
fatal=$(grep -c "FATAL" "$RUN_LOG" || true)
sigsegv_log=$(grep -ci "segmentation fault" "$RUN_LOG" || true)
loopback=$(grep -c "loopback-sync\] OK" "$RUN_LOG" || true)
SENSOR_ST_EXIT=$(cat "$LOCAL_LOG_DIR/sensor-selftest.exit" 2>/dev/null || echo "?")
SENSOR_RUN_EXIT=$(cat "$LOCAL_LOG_DIR/sensor-run.exit" 2>/dev/null || echo "?")
st_ok=$(grep -c "sensor-selftest\] OK" "$LOCAL_LOG_DIR/sensor-selftest.log" 2>/dev/null || true)
s_kilde=$(grep -m1 "^\[sensor\]\[INFO\] kilde=" "$LOCAL_LOG_DIR/sensor-run.log" 2>/dev/null | sed -E 's/.*kilde=([a-z]+).*/\1/' || true)
s_samples=$(grep -c "^\[accel\]" "$LOCAL_LOG_DIR/sensor-run.log" 2>/dev/null || true)
s_mag=$(sed -n 's/.*gennemsnitlig_mag=\([0-9.]*\).*/\1/p' "$LOCAL_LOG_DIR/sensor-run.log" 2>/dev/null | tail -n 1)
# Exit-kode 139 = 128+11 = SIGSEGV. 124/143 = timeout/SIGTERM = kørte stabilt indtil timeout.
sigsegv_kode=0
if [ "$EXIT_KODE" = "139" ]; then sigsegv_kode=1; fi
sensor_sigsegv=0
if [ "$SENSOR_ST_EXIT" = "139" ] || [ "$SENSOR_RUN_EXIT" = "139" ]; then sensor_sigsegv=1; fi

# SDL/GPU/EGL-relaterede linjer medtages i rapporten som uddrag.
gpu_linjer=$(grep -Ein "EGL|OpenGL|opengl|GPU|ACCELERATED|render-driver" "$RUN_LOG" || true)

if [ "$opstart" -gt 0 ] && [ "$software" -gt 0 ] && [ "$fatal" -eq 0 ] && [ "$sigsegv_kode" -eq 0 ] && [ "$sigsegv_log" -eq 0 ] && [ "$loopback" -gt 0 ] \
   && [ "$st_ok" -gt 0 ] && [ "$sensor_sigsegv" -eq 0 ] && [ -n "$s_kilde" ] && [ "$s_samples" -ge 10 ]; then
    resultat="PASS"
else
    resultat="FAIL"
fi

{
    echo "=============================================================="
    echo " RAPPORT — Dual-Path røgtest på Jolla Phone 2026"
    echo "=============================================================="
    echo "Dato:          $(date '+%Y-%m-%d %H:%M:%S')"
    echo "Vært:          $JOLLA_HOST"
    echo "RPM:           $RPM_LOCAL"
    echo "Exit-kode:     $EXIT_KODE   (124/143 = stoppet efter timeout = kørte stabilt; 139 = SIGSEGV)"
    echo
    if [ "$opstart" -gt 0 ]; then s1="OK"; else s1="FEJL"; fi
    if [ "$software" -gt 0 ]; then s2="OK"; else s2="FEJL"; fi
    if [ "$fatal" -eq 0 ]; then s3="ingen FATAL"; else s3="FATAL fundet ($fatal)"; fi
    if [ "$sigsegv_kode" -eq 0 ] && [ "$sigsegv_log" -eq 0 ]; then s4="nej"; else s4="JA — crash!"; fi
    if [ "$loopback" -gt 0 ]; then s5="OK"; else s5="FEJL"; fi
    if [ "$st_ok" -gt 0 ] && [ "$sensor_sigsegv" -eq 0 ]; then s6="OK (exit=$SENSOR_ST_EXIT)"; else s6="FEJL (exit=$SENSOR_ST_EXIT)"; fi
    if [ -n "$s_kilde" ] && [ "$s_samples" -ge 10 ] && [ "$sensor_sigsegv" -eq 0 ]; then s7="OK kilde=$s_kilde prøver=$s_samples mag=${s_mag:-?}g"; else s7="FEJL kilde=${s_kilde:-ingen} prøver=$s_samples"; fi
    echo "[1] Succesfuld opstart ............. $s1"
    echo "[2] Software-rendering bekræftet ... $s2   (SDL_Surface / wl_shm)"
    echo "[3] SDL/GPU/EGL-fejl ............... $s3"
    echo "[4] SIGSEGV ........................ $s4"
    echo "[5] Loopback-sync (2 roller, 127.0.0.1) $s5"
    echo "[6] Sensor-selftest (syntetiske scenarier) $s6"
    echo "[7] Live accelerometer fra hardware ... $s7"
    echo
    echo "--- SDL/GPU/EGL-linjer fra loggen (ACCELERATED NULL er forventet på en enhed uden GPU) ---"
    if [ -n "$gpu_linjer" ]; then
        echo "$gpu_linjer"
    else
        echo "(ingen)"
    fi
    echo
    echo "--------------------------------------------------------------"
    echo " SAMLET RESULTAT: $resultat"
    echo "=============================================================="
} > "$REPORT"

log OK "Rapport skrevet: $REPORT (samlet resultat: $resultat)"

[ "$resultat" = "PASS" ]
