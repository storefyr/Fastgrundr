#!/bin/sh
# ============================================================================
# Skyggelund Saga / Fastgrundr — on-device install/opdatering af Dual-Path
# røgtesten på Jolla Phone 2026.
#
# ÉN kommandolinje i telefonens terminal (pipe-formen virker, fordi scriptet
# re-exec'er sig selv med stdin fra /dev/tty, så devel-su stadig kan spørge
# om kodeord):
#   curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/install.sh | sh
# Alternativt to trin (samme resultat):
#   curl -fsSL https://raw.githubusercontent.com/storefyr/Fastgrundr/main/scripts/install.sh -o /tmp/skyggelund-install.sh && sh /tmp/skyggelund-install.sh
#
# Valgfrit argument = ønsket version (f.eks. "0.2.0") eller release-nr (f.eks. "1"):
#   curl -fsSL .../scripts/install.sh | sh -s -- 0.2.0
# Hvis den version ikke er på GitHub endnu, venter scriptet og prøver hver 12. sekund.
# ============================================================================
set -u

REPO="storefyr/Fastgrundr"
BRANCH="${SKYGGELUND_BRANCH:-main}"
API="https://api.github.com/repos/${REPO}/releases/latest"
PKG="skyggelund-smoke"
TMP="${TMPDIR:-/tmp}/${PKG}-latest.aarch64.rpm"
SELF_URL="${SKYGGELUND_SELF_URL:-https://raw.githubusercontent.com/${REPO}/${BRANCH}/scripts/install.sh}"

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

echo "[1/3] Henter release-info for ${REPO} ..."
attempt=0
URL=""
while :; do
    attempt=$((attempt + 1))
    URL=""
    if JSON=$(fetch "$API"); then
        if [ -n "$WANT" ]; then
            case "$WANT" in
                *.*) PAT="${PKG}-${WANT}-[0-9]*\\.aarch64\\.rpm$" ;;   # versionsnummer, f.eks. 0.2.0
                *)   PAT="[-]${WANT}\\.aarch64\\.rpm$" ;;               # release-nr, f.eks. 1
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
echo "Installeret nu: $(rpm -q "$PKG" 2>/dev/null || echo 'ikke installeret')"

echo "[2/3] Downloader ${NAME} ..."
if ! fetch "$URL" "$TMP"; then
    echo "Fejl: download fejlede." >&2
    exit 1
fi

echo "[3/3] Installerer/opdaterer ${PKG} ..."
if ! command -v devel-su >/dev/null 2>&1; then
    echo "Fejl: devel-su findes ikke — aktiver Udviklerværktøjer (Indstillinger -> Udviklerværktøjer)." >&2
    echo "Manuel fallback: devel-su pkcon install-local -y --allow-untrusted $TMP" >&2
    exit 1
fi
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
    5) echo "Allerede installeret i denne version — fortsætter." ;;
    *)
        echo "Fejl (exit $rc). Tjek at Udviklerværktøjer er aktiveret og kodeordet er sat," >&2
        echo "og at scriptet køres direkte i terminalen (ikke via pipe)." >&2
        echo "Manuel fallback: devel-su pkcon install-local -y --allow-untrusted $TMP" >&2
        exit "$rc"
        ;;
esac
echo "Færdig. Start 'Skyggelund Smoke' fra app-rækken, eller kør i terminalen: dual_path_smoke"
echo "Ved problemer: kør scripts/on-device-check.sh (kopier-venlig rapport)."
