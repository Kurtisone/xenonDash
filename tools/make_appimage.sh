#!/bin/sh
# Construit out/appimage/XenonDash-Kinect.AppImage (phase P6 ; voir docs/technique.md, « AppImage »).
# Une seule AppImage (demande du 2026-11-21 : « pas de variantes, une XenonDash-Kinect, point ») :
# l'argument <version> choisit seulement l'arbre de build (dashboards/<version>) dont embarquer le
# binaire et les modules recompilés — le mode XAM s'active tout seul quand libdash_xam.so est là.
# usage: tools/make_appimage.sh <version> [--no-strip] [--no-build-tools] [--no-toolchain]
# --no-build-tools : sans les outils de recompilation de jeux (runtime précompilé, ngpu_core, XenosRecomp...) : AppImage légère, sans « Play Game »
# --no-toolchain : sans clang/cmake/ninja embarqués (les jeux devront être recompilés ailleurs) ;
#                 par défaut la toolchain est embarquée si elle est trouvée sur la machine de build
# pour les jeux à recompiler.
# Le binaire dash (déjà compilé : preset linux-amd64-relwithdebinfo) et la bibliothèque du runtime (runtime/) sont embarqués ;
# AUCUN fichier Microsoft (dash.xex, polices, modules, shrdres) : import au premier lancement.
# Usage personnel : le binaire contient une traduction du code Microsoft, l'AppImage n'est pas redistribuable.
# Build embarqué : BUILD_DIR=<nom> (sous dashboards/<v>/out/build/) ou chemin absolu d'un dossier de build. Par défaut : out/build/native si le CMakeLists de la
# version met DASH_NATIVE_GPU à ON (13604), sinon linux-amd64-relwithdebinfo. Le mode de rendu part dans
# usr/share/xenondash/gpu (native : plus de plugin xenos, shaders SPIR-V générés à l'import ; xenos : émulation, comme avant).
set -eu
USAGE="usage: tools/make_appimage.sh <version> [--no-strip] [--no-build-tools] [--no-toolchain]"
V=${1:?$USAGE}
shift
STRIP=1; BUILD_TOOLS=1; TOOLCHAIN=1
for a in "$@"; do
  case $a in
    --no-strip) STRIP=0;;
    --no-build-tools) BUILD_TOOLS=0;;
    --no-toolchain) TOOLCHAIN=0;;
    *) echo "argument inconnu : $a" >&2; echo "$USAGE" >&2; exit 2;;
  esac
done
R=$(cd "$(dirname "$0")/.." && pwd)
BDIR=$R/dashboards/$V/out/build
# Build par défaut : celui que le projet prévoit (option DASH_NATIVE_GPU ON dans son CMakeLists.txt => native), sinon émulé
if grep -q '^option(DASH_NATIVE_GPU .* ON)' "$R/dashboards/$V/CMakeLists.txt" 2>/dev/null; then WANT=native; else WANT=linux-amd64-relwithdebinfo; fi
BUILD=${BUILD_DIR:-$WANT}
case $BUILD in /*) BDIR=$(dirname "$BUILD"); BUILD=$(basename "$BUILD");; esac
BIN=$BDIR/$BUILD/dash
[ -x "$BIN" ] || { echo "binaire absent : $BIN (compiler d'abord le projet)" >&2; exit 1; }
GPU=xenos
# Le rendu natif est une définition de compilation (target_compile_definitions DASH_NATIVE_GPU=1 dans le CMakeLists du
# Dashboard), pas une option de cache : on la cherche dans build.ninja. Sinon l'AppImage serait marquée xenos à tort
# (--native-shaders jamais passé, shaders du HUD absents).
grep -q '^DASH_NATIVE_GPU:BOOL=ON' "$BDIR/$BUILD/CMakeCache.txt" 2>/dev/null && GPU=native
grep -q 'DDASH_NATIVE_GPU=1' "$BDIR/$BUILD/build.ninja" 2>/dev/null && GPU=native
echo "build embarqué : $BUILD (rendu : $GPU)"
if [ $GPU = native ] && grep -a -q 'librtgpu-xenos' "$BIN"; then
  echo "le binaire natif référence encore le plugin xenos : refusé" >&2; exit 1
fi
# Runtime (runtime/ du dépôt) : construit ou reconstruit si ses sources ont changé (empreinte, tools/runtime.py). Le Dashboard doit
# avoir été construit contre CE runtime (libruntime.so posée à côté de dash par cmake/xenondash_runtime.cmake) : les jeux
# recompilés depuis l'AppImage se lient au runtime embarqué et chargent les mêmes modules libdash_*.so (mode titre).
RT=$(python3 "$R/tools/runtime.py" ensure --print-stage) || { echo "runtime : construction impossible (out/runtime/build.log)" >&2; exit 1; }
RTFP=$(python3 "$R/tools/runtime.py" fingerprint)
if ! cmp -s "$RT/lib/libruntime.so" "$BDIR/$BUILD/libruntime.so"; then
  echo "le Dashboard ($BDIR/$BUILD) n'a pas été reconstruit depuis la dernière modification du runtime : cmake --build d'abord" >&2
  exit 1
fi
echo "runtime embarqué : empreinte $RTFP"
[ -f "$R/tools/xexinfo/build/xexinfo" ] || { echo "manquant : tools/xexinfo/build/xexinfo" >&2; exit 1; }
[ $GPU = xenos ] && { [ -f "$RT/lib/librtgpu-xenos.so" ] || { echo "manquant : librtgpu-xenos.so du runtime" >&2; exit 1; }; }
TOOLS=$R/work/appimage-tools
mkdir -p "$TOOLS"
# appimagetool : version « continuous » (non figée), sans somme de contrôle vérifiée. APPIMAGETOOL_URL=<url> pour imposer une
# version publiée ; pour vérifier l'outil, le déposer soi-même (après contrôle) dans work/appimage-tools/appimagetool.
APPIMAGETOOL_URL=${APPIMAGETOOL_URL:-https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage}
if [ ! -x "$TOOLS/appimagetool" ]; then
  echo "téléchargement d'appimagetool dans work/appimage-tools/ : $APPIMAGETOOL_URL"
  echo "AVERTISSEMENT : appimagetool téléchargé sans version figée ni somme de contrôle (APPIMAGETOOL_URL pour en imposer une)" >&2
  curl -fL -o "$TOOLS/appimagetool" "$APPIMAGETOOL_URL"
  chmod +x "$TOOLS/appimagetool"
fi

A=$R/work/appimage/AppDir-$V
rm -rf "$A"
mkdir -p "$A/usr/bin" "$A/usr/share/xenondash/tools"
cp "$BIN" "$A/usr/bin/dash"
# Éditeur d'avatar (2e exécutable, dashboards/<version>/avatar) : même dossier de build, mêmes libdash_*.so (octet pour octet
# ceux du Dashboard : le chargeur les cherche à côté de l'exécutable). Le superviseur le relance par l'AppImage (XENONDASH_EXE=avatar).
# AVATAR_BIN=<chemin> : exécutable de l'éditeur d'avatar pris ailleurs (build hors de l'arbre).
AV=${AVATAR_BIN:-$R/dashboards/$V/avatar/out/build/$BUILD/avatar}
if [ -x "$AV" ]; then
  cp "$AV" "$A/usr/bin/avatar"
  echo "éditeur d'avatar embarqué : $AV"
else
  # bloquant (AppImage du 6/12 sans éditeur : Customize Avatar -> MiniCreator) ; NO_AVATAR=1 pour passer outre
  echo "erreur : éditeur d'avatar absent ($AV) : tools/xd build le construit ; NO_AVATAR=1 pour livrer sans" >&2
  [ "${NO_AVATAR:-0}" = 1 ] || exit 1
fi
# Kinect ID (3e exécutable, dashboards/<version>/biometric) : même principe (XENONDASH_EXE=biometric), facultatif : sans lui la tuile du
# Kinect Hub ne fait rien. BIOMETRIC_BIN=<chemin> : exécutable pris ailleurs.
BI=${BIOMETRIC_BIN:-$R/dashboards/$V/biometric/out/build/$BUILD/biometric}
if [ -x "$BI" ]; then
  cp "$BI" "$A/usr/bin/biometric"
  echo "Kinect ID embarqué : $BI"
else
  echo "avertissement : Kinect ID absent ($BI) : tuile du Kinect Hub sans effet (tools/xd build le construit)" >&2
fi
LIBS="libruntime.so"; [ $GPU = xenos ] && LIBS="$LIBS librtgpu-xenos.so"
for l in $LIBS; do cp "$RT/lib/$l" "$A/usr/bin/$l"; done
# Modules recompilés de la variante (libdash_xam.so, libdash_hud.so…) : le chargeur les cherche
# à côté de l'exécutable (GetExecutableFolder). Sans eux, l'AppImage retombe en mode HLE : pas de
# Guide, pas de HUD XAM (mesure du 2026-11-21 : lancement neutre, « Registering module » absent).
for m in "$BDIR/$BUILD"/libdash_*.so; do
  [ -f "$m" ] && cp "$m" "$A/usr/bin/" && echo "module recompilé embarqué : $(basename "$m")"
done
# Essai du capteur sans le Dashboard (AppRun --kinect-test) : tools/kinect/kinect_probe, construit ici (2 fichiers, quelques secondes).
if cmake -S "$R/tools/kinect" -B "$R/out/kinect_probe" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build "$R/out/kinect_probe" >/dev/null; then
  cp "$R/out/kinect_probe/kinect_probe" "$A/usr/bin/" && echo "kinect_probe embarqué (--kinect-test)"
else
  echo "avertissement : kinect_probe non construit (--kinect-test indisponible)" >&2
fi
# Écran de lancement (tools/splash, lancé par l'AppRun) et sa police (police libre de la machine de build ; SPLASH_FONT=<ttf>).
if cmake -S "$R/tools/splash" -B "$R/out/splash" -G Ninja -DCMAKE_BUILD_TYPE=Release -DXD_STAGE="$RT" >/dev/null && cmake --build "$R/out/splash" >/dev/null; then
  cp "$R/out/splash/xd_splash" "$A/usr/bin/" && echo "écran de lancement embarqué (xd_splash)"
  [ $STRIP = 1 ] && strip --strip-unneeded "$A/usr/bin/xd_splash"
  SFONT=${SPLASH_FONT:-$(fc-match -f '%{file}' 'Noto Sans:style=Regular' 2>/dev/null)}
  case $SFONT in *.ttf) cp "$SFONT" "$A/usr/share/xenondash/splash.ttf" && echo "police de l'écran de lancement : $SFONT";;
    *) echo "avertissement : pas de police .ttf : l'écran de lancement prendra une police de l'hôte" >&2;; esac
else
  echo "avertissement : xd_splash non construit (pas d'écran de lancement)" >&2
fi
# Capteur Kinect (common/src/kinect) : libusb-1.0 (LGPL) embarquée, dash y est lié et une distribution peut ne pas l'avoir.
# Accès au capteur sans règle udev : ACL temporaire proposée par l'AppRun (tools/appimage/kinect_access.sh, docs/kinect_voice.md).
USB=$(ldd "$A/usr/bin/dash" | awk '/libusb-1\.0/ {print $3}')
[ -n "$USB" ] && cp -L "$USB" "$A/usr/bin/" && echo "libusb embarquée : $(basename "$USB")"
# Lecteur multimédia : libxdmedia.so (FFmpeg complet de media/ffmpeg, LGPL) et libdav1d (AV1) à côté de l'exécutable.
if [ -f "$BDIR/$BUILD/libxdmedia.so" ]; then
  cp "$BDIR/$BUILD/libxdmedia.so" "$A/usr/bin/" && echo "lecteur multimédia embarqué (libxdmedia.so)"
  AV1=$(ldd "$A/usr/bin/libxdmedia.so" | awk '/libdav1d/ {print $3}')
  [ -n "$AV1" ] && cp -L "$AV1" "$A/usr/bin/" && echo "libdav1d embarquée : $(basename "$AV1")"
fi
# Portabilité SteamOS (glibc et libstdc++ plus anciennes que sur la machine de build Arch) : libstdc++/libgcc_s de la machine de
# build dans usr/lib/compat (l'AppRun ne les active que si celles de l'hôte n'ont pas la version GLIBCXX la plus récente, notée
# dans « needs ») ; versions de symboles glibc abaissées plus bas (glibc_compat.py).
mkdir -p "$A/usr/lib/compat"
for l in libstdc++.so.6 libgcc_s.so.1; do
  P=$(ldd "$A/usr/bin/dash" | awk -v l="$l" '$1 == l {print $3}')
  [ -n "$P" ] && cp -L "$P" "$A/usr/lib/compat/$l"
done
strings "$A/usr/lib/compat/libstdc++.so.6" | grep -E '^GLIBCXX_[0-9.]+$' | sort -V | tail -1 > "$A/usr/lib/compat/needs"
echo "libstdc++ de compatibilité : $(cat "$A/usr/lib/compat/needs")"
if [ $STRIP = 1 ]; then strip --strip-unneeded "$A/usr/bin/dash" "$A/usr/bin/"*.so*; [ -f "$A/usr/bin/kinect_probe" ] && strip --strip-unneeded "$A/usr/bin/kinect_probe"; for t in avatar biometric; do [ -f "$A/usr/bin/$t" ] && strip --strip-unneeded "$A/usr/bin/$t"; done; fi
# Dépendances dynamiques non système : SDL3, spdlog, ffmpeg... sont liés statiquement. Reste : libc/libstdc++/X11/
# wayland/xcb/Vulkan (loader et pilote) du système, volontairement non embarqués.
echo "dépendances système restantes :"
LD_LIBRARY_PATH=$A/usr/bin ldd "$A/usr/bin/dash" | awk '{print "  " $1}'

S=$A/usr/share/xenondash
echo "$V" > "$S/version"
echo "$GPU" > "$S/gpu"
# Identité du build (journal de session et --diag de l'AppRun) : commit du dépôt et empreinte du runtime.
echo "$(git -C "$R" describe --always --dirty 2>/dev/null || echo ?) runtime $RTFP $(date +%Y-%m-%d)" > "$S/build"
# Variante XAM : si le module XAM recompilé est embarqué, l'AppRun activera le mode XAM
# (DASH_XAM_MODULE=2 : chargement + point d'entrée ; DASH_PROFILE_MODE=xam : parcours console).
if [ -f "$A/usr/bin/libdash_xam.so" ]; then
  echo 2 > "$S/xam"
  echo "mode XAM activé dans l'AppRun (modules recompilés présents)"
fi
cp "$R/games.example.toml" "$S/"
# Import (xenondash_import.py) : ces modules suffisent aussi à la génération des shaders natifs (dash_shaders, hud_shaders)
for f in port_dashboard.py runtime.py stfs.py xex_resource.py xex_rekey.py xzp_alias.py d3d_match.py dash_shaders.py hud_shaders.py; do cp "$R/tools/$f" "$S/tools/"; done
# Capteur Kinect : accès sans règle udev (AppRun) et règle permanente facultative (--install-udev)
cp "$R/tools/appimage/kinect_access.sh" "$R/tools/appimage/glibc_compat.py" "$R/tools/deck_checklist.py" "$S/tools/"
mkdir -p "$S/kinect"; cp "$R/tools/kinect/60-xenondash-kinect.rules" "$S/kinect/"
# --- Outils de recompilation de jeux (recipe_build.py, bibliothèque de jeux) : la liste ci-dessous est faite pour être étendue
# (tout ce que le moteur de recettes appelle sous tools/ doit y figurer : tous les *.py, les dossiers de données, le gabarit).
TOOLS_DIRS="d3d_signatures templates"          # dossiers de tools/ copiés en entier
ROOT_DIRS="games ngpu_core native_gpu common cmake"         # dossiers du dépôt copiés en entier (recettes, rendu natif,
                                                     # code commun lié aux jeux en mode titre, import du runtime par CMake)
# Toolchain de compilation (clang, clang++, cmake, ninja) : permet de recompiler un jeu depuis
# l'AppImage, sans rien installer sur l'hôte. ~290 Mo : c'est le prix d'un clang autonome
# (libLLVM + libclang-cpp). --no-toolchain pour l'omettre.
if [ $BUILD_TOOLS = 1 ] && [ $TOOLCHAIN = 1 ]; then
  if command -v clang >/dev/null 2>&1 && command -v cmake >/dev/null 2>&1 && command -v ninja >/dev/null 2>&1; then
    python3 "$R/tools/appimage/embed_toolchain.py" /usr "$S/toolchain" "$RT/lib/libruntime.so" || \
      echo "avertissement : toolchain non embarquée (les jeux ne pourront pas être recompilés depuis l'AppImage)" >&2
  else
    echo "avertissement : clang/cmake/ninja absents de la machine de build : toolchain non embarquée" >&2
  fi
fi
if [ $BUILD_TOOLS = 1 ]; then
  # XenosRecomp recompilé (incrémental) avant d'être copié : un binaire périmé de la copie de travail partait tel quel, avec le
  # shader_common.h des sources ; le Deck régénérait alors ses shaders avec lui (10/12 : 80 SPIR-V de dash/dashnui sur 288
  # différents, dont CE950F3EB8C7788D, passes du cadre Kinect du menu → cadre noir).
  bash "$R/tools/build_xenosrecomp.sh" >&2 || { echo "construction de XenosRecomp impossible (tools/build_xenosrecomp.sh)" >&2; exit 1; }
  cp "$R"/tools/*.py "$S/tools/"
  for d in $TOOLS_DIRS; do cp -a "$R/tools/$d" "$S/tools/"; done
  for d in $ROOT_DIRS; do cp -a "$R/$d" "$S/"; done
  # Du traducteur (ngpu_core/translator) : le contrat ici (compile avec ngpu_core, cle de l'hote commun), les outils plus bas ;
  # sources, dependances et dossier de construction restent dehors.
  XR=ngpu_core/translator
  rm -rf "$S/$XR"; mkdir -p "$S/$XR/XenosRecomp"
  cp "$R/$XR/XenosRecomp/shader_common.h" "$S/$XR/XenosRecomp/"   # aussi lu par XenosRecomp à l'exécution (3e argument)
  # xxhsum (XXH3 des shaders, ne dépend que de libc) et dxc-linux (XenosRecomp) : embarqués pour l'import hors système
  XXH=$(command -v xxhsum) || { echo "manquant : xxhsum (paquet xxhash)" >&2; exit 1; }
  cp "$XXH" "$S/tools/xxhsum"
  find "$S" -name __pycache__ -type d -prune -exec rm -rf {} + 2>/dev/null
  rm -rf "$S/games/"*/tests            # tests des recettes : inutiles à l'exécution
  # Mode titre (XAM 13604 recompilé dans le processus d'un jeu Kinect, gabarit tools/templates/game, XD_XAM) : sources de l'hôte du
  # Dashboard 13604 liées au jeu, en-têtes libmspack et TinySHA1 (common/), tables d'exports du noyau (tools/recipe_build.py,
  # gen_title_xam_imports.py), aux mêmes chemins que dans le dépôt (runtime/...). Code XenonDash/libre uniquement (aucun fichier Microsoft).
  # Tout ajout d'un #include de runtime/ dans common/ se copie ici (tools/tests/test_appimage_sources.py).
  mkdir -p "$S/dashboards/2.0.13604.0"
  cp -a "$R/dashboards/2.0.13604.0/src" "$S/dashboards/2.0.13604.0/"
  mkdir -p "$S/runtime/thirdparty/libmspack/libmspack" "$S/runtime/src/kernel"
  cp -a "$R/runtime/thirdparty/libmspack/libmspack/mspack" "$S/runtime/thirdparty/libmspack/libmspack/"
  mkdir -p "$S/runtime/thirdparty/crypto"; cp "$R/runtime/thirdparty/crypto/TinySHA1.hpp" "$S/runtime/thirdparty/crypto/"
  (cd "$R/runtime/src/kernel" && find . -name 'export_table*.inc' -exec cp --parents {} "$S/runtime/src/kernel/" \;)
  # Runtime précompilé (runtime, libruntime.so, en-têtes, bibliothèques statiques, paquet CMake) au chemin du dépôt : le projet d'un
  # jeu l'importe par cmake/xenondash_runtime.cmake ; tools/runtime.py y lit l'empreinte (fingerprint.json), sans reconstruction.
  mkdir -p "$S/out/runtime/stage"; cp -a "$RT/." "$S/out/runtime/stage/"
  # Hôte commun des jeux précompilé (tools/templates/host : ngpu_core, common/, HUD de XAM), un par niveau de processeur : le Deck ne
  # compile plus que le jeu. Clé recalculée à l'usage : si elle diffère, le jeu le reconstruit lui-même. Seulement avec la toolchain embarquée.
  if [ -d "$S/toolchain" ]; then
    python3 "$R/tools/recipe_build.py" host "$R/out/host" >&2 || { echo "hôte commun des jeux : construction impossible (out/host/host.log)" >&2; exit 1; }
    mkdir -p "$S/out/host"; cp -a "$R"/out/host/*/ "$S/out/host/"
    # Même clé avec les outils et la toolchain embarqués (environnement de tools/appimage/AppRun) : sinon chaque jeu le recompilerait sans bruit.
    SR=$S/toolchain/sysroot
    PATH="$S/toolchain/bin:$PATH" CXXFLAGS="--sysroot=$SR" PKG_CONFIG_LIBDIR="$SR/usr/lib/pkgconfig:$SR/usr/share/pkgconfig" \
      PKG_CONFIG_SYSROOT_DIR="$SR" python3 -B "$S/tools/recipe_build.py" host "$S/out/host" --check >&2 || exit 1
  fi
  mkdir -p "$S/$XR/build/XenosRecomp"
  cp "$R/$XR/build/XenosRecomp/XenosRecomp" "$S/$XR/build/XenosRecomp/"
  cp "$R/$XR/thirdparty/dxc-bin/lib/x64/libdxcompiler.so" "$R/$XR/thirdparty/dxc-bin/lib/x64/libdxil.so" "$S/$XR/build/XenosRecomp/"
  mkdir -p "$S/$XR/thirdparty/dxc-bin/bin/x64"; cp "$R/$XR/thirdparty/dxc-bin/bin/x64/dxc-linux" "$S/$XR/thirdparty/dxc-bin/bin/x64/"
  if [ $STRIP = 1 ]; then strip --strip-unneeded "$S/$XR/build/XenosRecomp/XenosRecomp" "$S/out/runtime/stage/bin/runtime" 2>/dev/null || true; fi
  echo "outils de recompilation embarqués : $(du -sh "$S" | cut -f1) (non compressé)"
fi
cp "$R/tools/appimage/xenondash_import.py" "$S/tools/"
mkdir -p "$S/tools/xexinfo/build"; cp "$R/tools/xexinfo/build/xexinfo" "$S/tools/xexinfo/build/"
# Versions de symboles glibc : abaissées pour SteamOS (fonctions mathématiques réversionnées par glibc 2.43/2.44) ; ce qui ne peut
# pas l'être est signalé (l'AppImage exigerait alors une glibc récente). Le sysroot (bibliothèques de liaison) n'est pas touché.
# Deux seuils : le Dashboard et le runtime doivent tourner dès SteamOS 3.8 (glibc 2.41) ; la toolchain (clang, cmake et leurs
# bibliothèques, ex. libcurl exigeant GLIBC_2.43 : __memset_explicit_chk, sans équivalent plus ancien) ne sert qu'à recompiler un
# jeu, ce qui exige déjà SteamOS >= 3.9 (glibc 2.43, docs/technique.md).
GLOG=$R/work/appimage/glibc_compat-$V.log
GMAX=${GLIBC_MAX:-2.41}
GMAX_TC=${GLIBC_MAX_TOOLCHAIN:-2.43}
GOK=1
find "$A" -path "$S/toolchain" -prune -o -type f \( -perm -u+x -o -name '*.so*' \) -print0 | \
  xargs -0 python3 "$R/tools/appimage/glibc_compat.py" --max "$GMAX" > "$GLOG" 2>&1 || GOK=0
if [ -d "$S/toolchain" ]; then
  find "$S/toolchain" -path "$S/toolchain/sysroot" -prune -o -type f \( -perm -u+x -o -name '*.so*' \) -print0 | \
    xargs -0 python3 "$R/tools/appimage/glibc_compat.py" --max "$GMAX_TC" >> "$GLOG" 2>&1 || GOK=0
fi
if [ $GOK = 1 ]; then
  echo "glibc : $(grep -c abaissé "$GLOG") entrées de version abaissées (glibc > $GMAX non requise, toolchain > $GMAX_TC ; détail : $GLOG)"
else
  grep EXIGE "$GLOG" >&2
  echo "AVERTISSEMENT : des binaires exigent une glibc plus récente que $GMAX (toolchain : $GMAX_TC) (détail : $GLOG)" >&2
fi
cp "$R/tools/appimage/AppRun" "$A/AppRun"; chmod +x "$A/AppRun"
sed "s/@VERSION@/$V/g" "$R/tools/appimage/xenondash.desktop" > "$A/xenondash.desktop"
cp "$R/tools/appimage/xenondash.svg" "$A/xenondash.svg"
mkdir -p "$A/usr/share/icons/hicolor/256x256/apps"
rsvg-convert -w 256 -h 256 "$R/tools/appimage/xenondash.svg" -o "$A/xenondash.png"
cp "$A/xenondash.png" "$A/usr/share/icons/hicolor/256x256/apps/xenondash.png"
cp "$A/xenondash.png" "$A/.DirIcon"

# APPIMAGE_OUT=<chemin> : destination (ex. la copie principale du dépôt depuis un worktree)
OUT=${APPIMAGE_OUT:-$R/out/appimage/XenonDash-Kinect.AppImage}
mkdir -p "$(dirname "$OUT")"
ARCH=x86_64 "$TOOLS/appimagetool" --appimage-extract-and-run --no-appstream "$A" "$OUT"
ls -la "$OUT"; sha256sum "$OUT"
echo "taille : $(du -h "$OUT" | cut -f1) compressée, $(du -sh "$A" | cut -f1) décompressée"
