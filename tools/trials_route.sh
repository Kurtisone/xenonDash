#!/usr/bin/env bash
# Route Trials Fusion : session radv (weston + dash), navigation manette jusqu'à la course, capture.
# Usage : tools/trials_route.sh <nom_session> [--keep] [--env K=V ...]
# Profil avec carrière sauvegardée (après une 1re course) : SELECT TRACK = un `a` de plus (déjà dans la liste ci-dessous).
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
# Une session du même nom encore ouverte (--keep) fait échouer « start » : elle n'est pas à nous, le trap ne se pose qu'après.
sess start "$nom" --data "$donnees" "${envs[@]}"
trap '[ "$garde" = 1 ] || sess stop "$nom" || true' EXIT   # aussi en cas d'échec : une session oubliée fausse les mesures suivantes
sleep 40

# Dashboard sur « My Xbox » : pas de up.
sess pad "$nom" right wait:1 right wait:1 a wait:6 down wait:1 down wait:1 y wait:5 attach

# Premier lancement après un changement de source (ou cache vidé) : le Dashboard recompile le jeu (1-5 min), écrit « est prêt : sélectionnez
# le jeu pour le lancer » et attend une 2e validation (a = Select) : renvoyée ici une fois. XD_ROUTE_WAIT = secondes max (défaut 420).
journal="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["log"])' "${XD_BANC_RUNS:-$racine/work/banc}/$nom/radv-session.json" 2>/dev/null || true)"
echo "[route] attente de xdgame (max ${XD_ROUTE_WAIT:-420} s)"
attente=0
relance=0
until pgrep -x xdgame >/dev/null 2>&1; do
    if [ "$attente" -ge "${XD_ROUTE_WAIT:-420}" ]; then
        echo "[route] ECHEC : pas de processus xdgame après ${XD_ROUTE_WAIT:-420} s" >&2
        exit 1
    fi
    if [ "$relance" = 0 ] && [ -n "$journal" ] && grep -q -- "${XD_ROUTE_READY:-est prêt : sélectionnez}" "$journal" 2>/dev/null; then
        echo "[route] jeu compilé après ${attente} s : 2e validation"
        sleep 3
        sess pad "$nom" a wait:5 attach
        relance=1
    fi
    sleep 2
    attente=$((attente + 2))
    # La 2e validation tombe parfois avant que le Dashboard soit prêt à la recevoir (xdgame jamais lancé) : renvoi toutes les 45 s.
    if [ "$relance" = 1 ] && [ $((attente % 45)) -eq 0 ]; then
        sess pad "$nom" a wait:5 attach || true
    fi
done
sleep 30

# XD_ROUTE_TRACK = touches pour choisir une autre piste de la liste SELECT TRACK (carrière sauvegardée : le `start` « Continue Career » lance
# Training Program 1 sans passer par la liste ; avec cette variable il est remplacé par ces touches puis `a` `a` `a`) ; la liste (mesurée 21/12) :
# Training Program 1 | Turbine Terror | Waterworks | Observatory  /  Dirt Derby | Cliffhanger | Balancing Act ; ex. "down:0.3 wait:2" = Dirt Derby.
if [ -n "${XD_ROUTE_TRACK:-}" ]; then
    # shellcheck disable=SC2206
    piste=(${XD_ROUTE_TRACK})
    timeout 180 python3 "$radv" sess pad "$nom" start wait:6 a wait:8 a wait:12 a wait:20 "${piste[@]}" a wait:8 a wait:8 a wait:12
else
    timeout 180 python3 "$radv" sess pad "$nom" start wait:6 a wait:8 a wait:8 start wait:8 a wait:8 a wait:8 a wait:12
fi
# La piste se charge (~35 s), l'ascenseur monte, puis la moto attend sur la ligne de départ (caméra fixe, chrono qui tourne) : capture là,
# scène la plus reproductible d'une exécution à l'autre (XD_ROUTE_SETTLE = secondes, 0 = capture tout de suite).
sleep "${XD_ROUTE_SETTLE:-50}"
sess shot "$nom" route
echo "[route] fin en $((SECONDS - debut)) s"
