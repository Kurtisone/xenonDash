# Compilation et environnement de build (XenonDash 13604)

Commandes de build : runtime (automatique), codegen, Dashboard, AppImage, conteneur podman, banc visuel.
À lire pour compiler hors du poste de développement ou comprendre les fichiers absents du dépôt.
Raccourcis : `tools/xd build`, `tools/xd appimage`.

Sommaire : Hors poste de développement ; Étapes ; Banc visuel.

Commandes de build. Mise en place depuis un clone et architecture du runtime : [technique.md](technique.md), « Mise en place et construction ».

## Hors poste de développement

Sur une machine sans `clang`/`cmake`/`ninja` (SteamOS, `/usr` non inscriptible), tout passe par **podman**, avec une image dérivée de `localhost/xenondash-sdk-builder`
(nom historique de l'image, sans lien avec le dépôt) :

```sh
podman build -t xd-builder:latest -f - . <<'EOF'
FROM localhost/xenondash-sdk-builder:latest
USER root
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libvulkan-dev libxkbcommon-dev xxhash vulkan-tools xvfb mesa-vulkan-drivers \
      librsvg2-bin fuse file gdb strace && rm -rf /var/lib/apt/lists/*
EOF
```

`tools/container/in_container.sh` enchaîne runtime, Dashboard et AppImage dans le conteneur (dépôt monté au même chemin que sur l'hôte).

## Étapes

- **Sous-modules** (une fois, après le clone) : `git submodule update --init --recursive` (dépendances externes du runtime dans `runtime/thirdparty` ; `--depth 1`
  possible). Sans eux, `tools/runtime.py` s'arrête avec la liste des sous-modules manquants.
- **Runtime** (≈ 3 à 10 min la première fois, incrémental ensuite) : rien à lancer à la main. Le configure d'un Dashboard (`cmake/xenondash_runtime.cmake`), `tools/recipe_build.py`,
  `tools/regen_xam_modules.py`, `tools/port_dashboard.py` et `tools/make_appimage.sh` appellent `tools/runtime.py ensure`, qui reconstruit `out/runtime/` quand l'empreinte des sources
  de `runtime/` change. À la main : `python3 tools/runtime.py ensure` (`status`, `fingerprint`, `test`). Journal : `out/runtime/build.log`.
- **Codegen** (≈ 2 à 6 min) : `python3 tools/regen_xam_modules.py` (tous les modules de `dashboards/2.0.13604.0-xam`) ; un module seul :
  `python3 tools/runtime.py rexglue codegen dash_manifest.toml` dans le dossier du Dashboard.
- **Dashboard** (≈ 8 min) : `cmake --preset linux-amd64-relwithdebinfo && cmake --build --preset linux-amd64-relwithdebinfo` dans `dashboards/2.0.13604.0-xam`.
  `librexruntime.so` est copiée à côté de `dash` (RUNPATH `$ORIGIN`) : lancement sans `LD_LIBRARY_PATH`. Une modification de `runtime/` relance le configure puis la
  reconstruction du runtime au `cmake --build` suivant.
- **AppImage** : `APPIMAGE_EXTRACT_AND_RUN=1 ./tools/make_appimage.sh 2.0.13604.0-xam` ; sortie fixe `out/appimage/XenonDash-Kinect.AppImage`. Refus si le Dashboard n'a pas été
  reconstruit depuis la dernière modification du runtime. `appimagetool` demande `file` et `rsvg-convert` (`librsvg2-bin`). Outils construits au besoin :
  `tools/build_xexinfo.sh` (clone épinglé de XenonRecomp dans `third_party/XenonRecomp`), `tools/build_xenosrecomp.sh` (série `patches/xenosrecomp`).
  Le journal liste les modules embarqués (`module recompilé embarqué : libdash_*.so`).
- **Fichiers absents du dépôt, nécessaires au build** : `dashboards/2.0.13604.0-xam/assets/` (`dash.xex`, `flash/`, et `sep/` : `Guide.AvatarMiniCreator.xex`, `dashnui.xex`,
  `nuihud.xex`, `dash.nuihub.xex`, `Guide.NuiTroubleshooter.xex`, copies de `20352400/` de la mise à jour, ignorés par git). Le codegen refuse un lien symbolique qui
  sort du dossier `assets/` : copier les fichiers (ou des liens physiques).

## Banc visuel (conteneur ou hôte)

`Xvfb :N -screen 0 1280x720x24 -fbdir <dossier>` (créer le dossier et `/tmp/.X11-unix` en `chmod 1777`), capture `tools/xwd2png.py <fbdir>/Xvfb_screen0 <out.png>`, `VK_ICD_FILENAMES=…/lvp_icd.json` (lavapipe).
Un vrai GPU ne présente pas sur Xvfb (`No DRI3 support`) et la capture de la session réelle (`:0`) est noire. Le focus est obligatoire : `xdotool windowfocus $(xdotool search --onlyvisible . | tail -1)`.
Pour reproduire la machine de l'utilisateur, monter ses vrais jeux (`-v /home/deck/XenonDash/Games:/games:ro`, `XENONDASH_GAMES_DIR=/games`) : une entrée synthétique sans fichiers plante en memset au premier present.
Lancement minimal : `DISPLAY=:N DASH_AUDIO=nop VK_ICD_FILENAMES=… dash --game_data_root=~/.local/share/xenondash/2.0.13604.0-xam`, attendre **60 s** avant la capture (noire avant).
Résultat attendu : XMB (Xbox LIVE, My Xbox, Welcome, Getting Started, Kinect for Xbox 360, Family First). Pour un banc pas à pas : `tools/banc.py` ([banc.md](banc.md)).

**Sous gdb** : `handle SIGSEGV nostop noprint pass` est obligatoire (sinon gdb intercepte les fautes avant le récupérateur du runtime, `[rec2]`, et fabrique des plantages qui n'existent pas hors gdb).
