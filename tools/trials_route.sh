#!/usr/bin/env bash
# Route Trials Fusion : session radv (weston + dash), navigation manette jusqu'à la course, capture.
# Usage : tools/trials_route.sh <nom_session> [--keep] [--env K=V ...]
# Lancé depuis n'importe quel checkout ; radv.py et les données sont pris dans le checkout PRINCIPAL.
set -euo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <nom_session> [--env K=V ...]" >&2
    exit 2
fi
nom="$1"
shift

commun="$(git -C "$(dirname "$0")" rev-parse --path-format=absolute --git-common-dir)"
principal="$(cd "$(dirname "$commun")" && pwd)"
racine="${XD_ROUTE_ROOT:-$principal}"   # checkout dont on teste le build (radv.py, dash, jeu) ; données toujours celles du principal
radv="$racine/tools/radv.py"
donnees="$principal/work/banc/xdrun-donnees"
sess() { python3 "$radv" sess "$@"; }

envs=()
garde=0
while [ $# -gt 0 ]; do
    case "$1" in
        --env) envs+=(--env "$2"); shift 2 ;;
        --keep) garde=1; shift ;;
        *) echo "argument inconnu : $1" >&2; exit 2 ;;
    esac
done

debut=$SECONDS
echo "[route] start $nom"
sess start "$nom" --data "$donnees" "${envs[@]}"
sleep 40

# Dashboard sur « My Xbox » : pas de up.
sess pad "$nom" right wait:1 right wait:1 a wait:6 down wait:1 down wait:1 y wait:5 attach

echo "[route] attente de xdgame (max ${XD_ROUTE_WAIT:-90} s)"
attente=0
until pgrep -x xdgame >/dev/null 2>&1; do
    if [ "$attente" -ge "${XD_ROUTE_WAIT:-90}" ]; then
        echo "[route] ECHEC : pas de processus xdgame après ${XD_ROUTE_WAIT:-90} s" >&2
        sess stop "$nom" || true
        exit 1
    fi
    sleep 2
    attente=$((attente + 2))
done
sleep 30

timeout 180 python3 "$radv" sess pad "$nom" start wait:6 a wait:8 a wait:8 start wait:8 a wait:8 a wait:12
sess shot "$nom" route
[ "$garde" = 1 ] || sess stop "$nom"
echo "[route] fin en $((SECONDS - debut)) s"
