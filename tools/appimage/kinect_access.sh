#!/bin/sh
# Accès au capteur Kinect (045e:02ad audio, 02ae caméra, 02b0 moteur) SANS règle udev installée : outil de l'AppImage XenonDash
# (appelé par AppRun ; docs/kinect_voice.md « Sensor access without udev », docs/technique.md « AppImage »).
#
# Principe : les nœuds /dev/bus/usb/BBB/DDD du capteur appartiennent à root (0664) ; libusb ne peut pas les ouvrir en écriture. Si le
# capteur est branché et inaccessible, on propose UNE élévation par session (pkexec, sinon sudo) qui lance un petit veilleur root :
# il pose une ACL `setfacl -m u:<uid>:rw` sur ces seuls nœuds, puis surveille les nœuds du capteur (rebranchement = nouveau numéro
# de périphérique : ACL reposée) tant qu'un processus XenonDash de l'utilisateur tourne (Dashboard, éditeur d'avatar, Kinect ID, jeu, AppRun).
# Rien n'est installé dans le système : l'ACL disparaît au débranchement ou au redémarrage. Repli chmod/chown : jamais.
#
# usage : kinect_access.sh ensure              accès au capteur (mode XENONDASH_KINECT_ACCESS) ; code 0 = accessible ou absent
#         kinect_access.sh check               état (nœuds, droits, mode, veilleur) ; code 0 = accessible ou absent
#         kinect_access.sh install-udev <règle> | uninstall-udev     règle permanente (élévation), pour qui la veut
#
# Mode : XENONDASH_KINECT_ACCESS=auto (défaut) | none (ne rien faire) | udev (règle udev attendue : aucune élévation) ;
#        à défaut, 1er mot de ${XDG_CONFIG_HOME:-~/.config}/xenondash/kinect-access (écrit par « Ne plus demander » : none).
# Variables d'essai (aucun matériel) : XENONDASH_KINECT_SYSFS (défaut /sys/bus/usb/devices), XENONDASH_KINECT_DEVFS (/dev/bus/usb),
#   XENONDASH_KINECT_ELEVATE (préfixe de commande à la place de pkexec/sudo), XENONDASH_KINECT_ANSWER=yes|no|never (réponse imposée),
#   XENONDASH_KINECT_UDEV_DIR (/etc/udev/rules.d), XENONDASH_KINECT_GRACE (secondes sans processus XenonDash avant arrêt du veilleur, 30).
#
# Le veilleur root reçoit CE script en argument (sh -c "<script>") : root ne peut pas lire le montage FUSE de l'AppImage.

PROG=xd-kinect
SYSFS=${XENONDASH_KINECT_SYSFS:-/sys/bus/usb/devices}
DEVFS=${XENONDASH_KINECT_DEVFS:-/dev/bus/usb}

# Nœuds du capteur : lignes « <nœud> <idProduct> » (lecture de sysfs par le shell, sans processus : le veilleur tourne chaque seconde).
kinect_nodes() {
  for v in "$1"/*/idVendor; do
    [ -f "$v" ] || continue
    read -r vid 2>/dev/null < "$v" || continue
    [ "$vid" = 045e ] || continue
    d=${v%/idVendor}
    read -r pid 2>/dev/null < "$d/idProduct" || continue
    case $pid in 02ad|02ae|02b0) ;; *) continue;; esac
    read -r b 2>/dev/null < "$d/busnum" || continue
    read -r n 2>/dev/null < "$d/devnum" || continue
    b=${b#"${b%%[!0]*}"}; n=${n#"${n%%[!0]*}"}   # sans zéros de tête (printf les lirait en octal)
    printf '%s/%03d/%03d %s\n' "$2" "${b:-0}" "${n:-0}" "$pid"
  done
}

# ---------------------------------------------------------------------------------------------------------------------------------
# Partie root (veilleur, règle udev) : appelée par « sh -c <ce script> xd-kinect <commande> ... »
root_watch() {
  u=$1 sysfs=$2 devfs=$3 grace=$4
  trap '' HUP
  echo "[$PROG] veilleur root : ACL rw pour l'uid $u sur les nœuds Kinect de $devfs (arrêt après ${grace} s sans processus XenonDash)"
  idle=0
  while :; do
    kinect_nodes "$sysfs" "$devfs" | while read -r node pid; do
      [ -e "$node" ] || continue
      getfacl -cpn "$node" 2>/dev/null | grep -q "^user:$u:rw" && continue
      if setfacl -m "u:$u:rw" "$node"; then echo "[$PROG] ACL u:$u:rw posée sur $node (045e:$pid)"
      else echo "[$PROG] setfacl en échec sur $node"; fi
    done
    if pgrep -U "$u" -x 'dash|avatar|biometric|xdgame|AppRun' >/dev/null 2>&1; then idle=0
    else idle=$((idle + 1)); [ "$idle" -ge "$grace" ] && break; fi
    sleep 1
  done
  echo "[$PROG] veilleur root arrêté (plus de processus XenonDash) ; les ACL posées restent jusqu'au débranchement ou au redémarrage"
}

root_udev() {   # $1 = contenu de la règle, $2 = dossier des règles
  umask 022
  mkdir -p "$2" && printf '%s\n' "$1" > "$2/60-xenondash-kinect.rules" || exit 1
  echo "[$PROG] règle écrite : $2/60-xenondash-kinect.rules"
  if [ "$2" = /etc/udev/rules.d ]; then
    udevadm control --reload && udevadm trigger --subsystem-match=usb --attr-match=idVendor=045e
  fi
}

root_unudev() {
  rm -f "$1/60-xenondash-kinect.rules" && echo "[$PROG] règle retirée : $1/60-xenondash-kinect.rules"
  [ "$1" = /etc/udev/rules.d ] && udevadm control --reload
  return 0
}

if [ "${1:-}" = root-watch ]; then shift; root_watch "$@"; exit 0; fi
if [ "${1:-}" = root-udev ]; then shift; root_udev "$@"; exit $?; fi
if [ "${1:-}" = root-unudev ]; then shift; root_unudev "$@"; exit $?; fi

# ---------------------------------------------------------------------------------------------------------------------------------
# Partie utilisateur
SELF=$(readlink -f "$0")
RUNDIR=${XDG_RUNTIME_DIR:-/tmp}
PIDF=$RUNDIR/xenondash-kinect-watch.pid
REFUSED=$RUNDIR/xenondash-kinect-refused
CONF=${XDG_CONFIG_HOME:-$HOME/.config}/xenondash/kinect-access
LOGF=${XENONDASH_KINECT_LOG:-${XENONDASH_DATA:-${XDG_DATA_HOME:-$HOME/.local/share}/xenondash}/kinect-access.log}
UDEV_DIR=${XENONDASH_KINECT_UDEV_DIR:-/etc/udev/rules.d}
GRACE=${XENONDASH_KINECT_GRACE:-30}
MYUID=$(id -u)

say() { echo "XenonDash (Kinect) : $*" >&2; }
gui() { [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; }
notify() { gui && command -v notify-send >/dev/null 2>&1 && notify-send -a XenonDash "$1" "$2" 2>/dev/null; return 0; }
# Session Gamescope (Mode Jeu du Steam Deck) : pas d'agent polkit ; les fenêtres sont bornées dans le temps.
gamemode() { [ -n "${GAMESCOPE_WAYLAND_DISPLAY:-}" ] || [ "${XDG_CURRENT_DESKTOP:-}" = gamescope ] || [ "${SteamGamepadUI:-}" = 1 ]; }
tmo() { if command -v timeout >/dev/null 2>&1; then timeout "$@"; else shift; "$@"; fi; }

mode() {
  m=${XENONDASH_KINECT_ACCESS:-}
  [ -z "$m" ] && [ -f "$CONF" ] && read -r m _ 2>/dev/null < "$CONF"
  case ${m:-auto} in auto|none|udev) echo "${m:-auto}";; *) say "XENONDASH_KINECT_ACCESS=$m inconnu (auto|none|udev) : auto"; echo auto;; esac
}

nodes() { kinect_nodes "$SYSFS" "$DEVFS"; }
# Nœuds présents mais non lisibles/écrivables par l'utilisateur (une ligne par nœud)
denied() { nodes | while read -r node pid; do [ -e "$node" ] || continue; { [ -r "$node" ] && [ -w "$node" ]; } || echo "$node"; done; }

watcher_alive() {
  [ -f "$PIDF" ] || return 1
  read -r w 2>/dev/null < "$PIDF" || return 1
  [ -n "$w" ] && [ -r "/proc/$w/cmdline" ] && tr '\0' ' ' < "/proc/$w/cmdline" 2>/dev/null | grep -q "$PROG root-watch"
}

# Processus vivant (un fils terminé reste zombie jusqu'à wait ; kill -0 échoue sur un processus root)
alive() { [ -r "/proc/$1/stat" ] && ! grep -q ") Z " "/proc/$1/stat" 2>/dev/null; }

# Attend que tous les nœuds deviennent accessibles ($1 secondes ; $2 = pid à surveiller : abandon s'il se termine)
wait_access() {
  i=0
  while [ "$i" -lt "$1" ]; do
    [ -z "$(denied)" ] && return 0
    if [ -n "${2:-}" ] && ! alive "$2"; then [ -z "$(denied)" ]; return $?; fi
    sleep 1; i=$((i + 1))
  done
  [ -z "$(denied)" ]
}

# Question : écrit yes / no / never sur stdout
ask() {
  if [ -n "${XENONDASH_KINECT_ANSWER:-}" ]; then echo "$XENONDASH_KINECT_ANSWER"; return; fi
  msg="Le capteur Kinect est branché mais XenonDash n'a pas le droit de l'ouvrir ($(denied | tr '\n' ' '))
Autoriser l'accès pour cette session ? Le mot de passe administrateur sera demandé une fois ; une ACL temporaire est posée sur ces seuls périphériques USB (elle disparaît au débranchement ou au redémarrage, rien n'est installé)."
  t=120; gamemode && t=60
  if gui && command -v kdialog >/dev/null 2>&1; then
    tmo "$t" kdialog --title XenonDash --yes-label Autoriser --no-label "Pas maintenant" --cancel-label "Ne plus demander" --yesnocancel "$msg" >/dev/null 2>&1
    case $? in 0) echo yes;; 2) echo never;; *) echo no;; esac
  elif gui && command -v zenity >/dev/null 2>&1; then
    r=$(tmo "$t" zenity --question --title=XenonDash --width=520 --text="$msg" --ok-label=Autoriser --cancel-label="Pas maintenant" --extra-button="Ne plus demander" 2>/dev/null)
    rc=$?
    if [ "$rc" = 0 ]; then echo yes; elif [ "$r" = "Ne plus demander" ]; then echo never; else echo no; fi
  elif [ -t 0 ] && [ -t 2 ]; then
    printf '%s\n[o]ui / [N]on / [j]amais > ' "$msg" >&2
    read -r r
    case $r in o|O|oui|y|yes) echo yes;; j|J|jamais) echo never;; *) echo no;; esac
  else
    echo none   # personne à qui demander
  fi
}

# Lance le veilleur root en arrière-plan avec la commande d'élévation $@ ; renvoie 0 si l'accès est obtenu.
start_watcher() {
  mkdir -p "$(dirname "$LOGF")" 2>/dev/null
  "$@" /bin/sh -c "$(cat "$SELF")" "$PROG" root-watch "$MYUID" "$SYSFS" "$DEVFS" "$GRACE" >> "$LOGF" 2>&1 < /dev/null &
  w=$!
  echo "$w" > "$PIDF"
  if wait_access 120 "$w"; then return 0; fi
  if ! alive "$w"; then wait "$w"; rc=$?; rm -f "$PIDF"; return "$rc"; fi
  return 1
}

askpass_file() {
  f=$RUNDIR/xenondash-askpass.sh
  cat > "$f" <<'EOF'
#!/bin/sh
p="Mot de passe de $(id -un) (accès au capteur Kinect pour XenonDash)"
if command -v kdialog >/dev/null 2>&1; then exec kdialog --title XenonDash --password "$p"; fi
exec zenity --password --title=XenonDash
EOF
  chmod 700 "$f"; echo "$f"
}

# Élévation : pkexec (agent polkit de la session graphique), sinon sudo (fenêtre de mot de passe ou terminal).
elevate_watch() {
  if [ -n "${XENONDASH_KINECT_ELEVATE:-}" ]; then
    # shellcheck disable=SC2086
    start_watcher $XENONDASH_KINECT_ELEVATE; return $?
  fi
  if gui && command -v pkexec >/dev/null 2>&1; then
    start_watcher pkexec; rc=$?
    [ "$rc" = 0 ] && return 0
    [ "$rc" = 126 ] && { say "authentification refusée (pkexec)"; return 1; }
    say "pkexec sans succès (code $rc : pas d'agent polkit ?), essai avec sudo"
  fi
  command -v sudo >/dev/null 2>&1 || { say "ni pkexec ni sudo utilisables"; return 1; }
  if gui && { command -v kdialog >/dev/null 2>&1 || command -v zenity >/dev/null 2>&1; }; then
    SUDO_ASKPASS=$(askpass_file) start_watcher sudo -A; rc=$?
    rm -f "$RUNDIR/xenondash-askpass.sh"; return "$rc"
  fi
  if [ -t 0 ]; then
    say "mot de passe administrateur (sudo) pour poser l'ACL :"
    sudo -v || return 1
    start_watcher sudo -n; return $?
  fi
  return 1
}

no_access_msg() {
  say "capteur branché mais inaccessible : le Dashboard démarre SANS capteur. $1
  Pour l'activer : relancer XenonDash depuis le Mode Bureau (accès proposé), ou règle permanente : <AppImage> --install-udev
  (XENONDASH_KINECT_ACCESS=auto|none|udev ; journal : $LOGF)"
  notify "Kinect inaccessible" "Le Dashboard démarre sans capteur. $1"
}

ensure() {
  [ "${DASH_KINECT:-1}" = 0 ] && return 0
  m=$(mode)
  [ "$m" = none ] && { say "gestion de l'accès désactivée (XENONDASH_KINECT_ACCESS=none ou $CONF)"; return 0; }
  if [ -z "$(nodes)" ]; then say "capteur non branché (le brancher avant de lancer XenonDash pour qu'il soit pris en charge)"; return 0; fi
  [ -z "$(denied)" ] && { say "accès au capteur : OK"; return 0; }
  if watcher_alive && wait_access 5; then say "accès au capteur : OK (veilleur de la session)"; return 0; fi
  if [ "$m" = udev ]; then
    no_access_msg "Mode udev : la règle 60-xenondash-kinect.rules n'est pas active ($(denied | tr '\n' ' '))."
    return 1
  fi
  key=$(denied | tr '\n' ' ')
  if [ -f "$REFUSED" ] && [ "$(cat "$REFUSED" 2>/dev/null)" = "$key" ]; then
    say "accès refusé plus tôt dans cette session pour ces nœuds : pas de nouvelle demande"; return 1
  fi
  case $(ask) in
    yes) ;;
    never) mkdir -p "$(dirname "$CONF")" && echo none > "$CONF"
           say "plus aucune demande ($CONF = none ; supprimer ce fichier ou XENONDASH_KINECT_ACCESS=auto pour revenir)"; return 1;;
    none) no_access_msg "Aucune fenêtre ni terminal pour demander l'autorisation."; return 1;;
    *) echo "$key" > "$REFUSED"; no_access_msg "Accès non autorisé."; return 1;;
  esac
  if elevate_watch; then
    rm -f "$REFUSED"
    say "accès au capteur : OK (ACL temporaire ; veilleur root actif pendant la session)"; return 0
  fi
  echo "$key" > "$REFUSED"
  no_access_msg "Élévation impossible ou refusée."
  return 1
}

check() {
  echo "mode : $(mode)  (XENONDASH_KINECT_ACCESS / $CONF)"
  n=$(nodes)
  [ -z "$n" ] && { echo "capteur Kinect : non branché ($SYSFS)"; return 0; }
  echo "$n" | while read -r node pid; do
    if [ ! -e "$node" ]; then s="nœud absent"
    elif [ -r "$node" ] && [ -w "$node" ]; then s="accessible"
    else s="INACCESSIBLE"; fi
    echo "045e:$pid  $node  $s"
  done
  if watcher_alive; then echo "veilleur root : actif (pid $(cat "$PIDF"))"; else echo "veilleur root : aucun"; fi
  [ -f "$UDEV_DIR/60-xenondash-kinect.rules" ] && echo "règle udev : installée ($UDEV_DIR)"
  [ -z "$(denied)" ]
}

# Règle udev permanente (facultative) : copiée dans /etc/udev/rules.d (sous SteamOS, à refaire si une mise à jour l'efface).
udev_root() {
  if [ -n "${XENONDASH_KINECT_ELEVATE:-}" ]; then
    # shellcheck disable=SC2086
    $XENONDASH_KINECT_ELEVATE /bin/sh -c "$(cat "$SELF")" "$PROG" "$@"
  elif [ -t 0 ] && command -v sudo >/dev/null 2>&1; then
    sudo /bin/sh -c "$(cat "$SELF")" "$PROG" "$@"
  elif gui && command -v pkexec >/dev/null 2>&1; then
    pkexec /bin/sh -c "$(cat "$SELF")" "$PROG" "$@"
  else
    say "ni terminal (sudo) ni session graphique (pkexec) : impossible d'élever"; return 1
  fi
}

case ${1:-} in
  ensure) ensure ;;
  check) check ;;
  install-udev)
    [ -f "${2:-}" ] || { say "règle introuvable : ${2:-}"; exit 1; }
    udev_root root-udev "$(cat "$2")" "$UDEV_DIR" && say "règle udev installée : le capteur est accessible sans élévation (rebrancher si besoin)" ;;
  uninstall-udev) udev_root root-unudev "$UDEV_DIR" ;;
  *) echo "usage : $0 ensure|check|install-udev <règle>|uninstall-udev" >&2; exit 2 ;;
esac
