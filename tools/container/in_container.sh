#!/bin/bash
# Exécuté DANS le conteneur (image xenondash-appimage-builder). Le worktree est monté au MÊME chemin que sur l'hôte.
# Compilateur : clang-20 + libstdc++ 14 (--gcc-install-dir), via ccache. Construction incrémentale.
set -e
R="${XD_ROOT:?}"
J="${XD_JOBS:-$(nproc)}"
G14=/usr/lib/gcc/x86_64-linux-gnu/14
cd "$R"
git config --global --add safe.directory '*'
FL="--gcc-install-dir=$G14"
export CC=clang CXX=clang++ CFLAGS="$FL" CXXFLAGS="$FL" LDFLAGS="$FL"
COMMON=(-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
  -DCMAKE_CXX_FLAGS="$FL" -DCMAKE_C_FLAGS="$FL" -DCMAKE_EXE_LINKER_FLAGS="$FL" -DCMAKE_SHARED_LINKER_FLAGS="$FL")
DASHB=dashboards/2.0.13604.0/out/build/native
AVATAR=dashboards/2.0.13604.0/avatar
BIOMETRIC=dashboards/2.0.13604.0/biometric

# Runtime (runtime/) : construit ou reconstruit si l'empreinte de ses sources a changé (out/runtime, CFLAGS/CXXFLAGS ci-dessus, ccache).
# Le configure du Dashboard le ferait aussi (cmake/xenondash_runtime.cmake) ; étape séparée pour un journal lisible.
echo "== runtime"
python3 tools/runtime.py ensure

# Éditeur d'avatar : code généré AVANT le configure du Dashboard (cible dash_avatar), comme tools/xd build.
if [ -e "$AVATAR/assets/AvatarEditor.xex" ]; then
  (cd "$AVATAR" && "$R/out/runtime/stage/bin/runtime" codegen avatar_manifest.toml)
fi
if [ -e "$BIOMETRIC/assets/BiometricSetup.xex" ]; then
  (cd "$BIOMETRIC" && "$R/out/runtime/stage/bin/runtime" codegen biometric_manifest.toml)
fi

echo "== dash configure + build"
cmake -S dashboards/2.0.13604.0 -B "$DASHB" -G Ninja "${COMMON[@]}"
cmake --build "$DASHB" -j"$J"
if [ -e "$AVATAR/assets/AvatarEditor.xex" ]; then
  echo "== éditeur d'avatar"
  cmake -S "$AVATAR" -B "$AVATAR/out/build/native" -G Ninja "${COMMON[@]}"
  cmake --build "$AVATAR/out/build/native" -j"$J"
fi
if [ -e "$BIOMETRIC/assets/BiometricSetup.xex" ]; then
  echo "== Kinect ID"
  cmake -S "$BIOMETRIC" -B "$BIOMETRIC/out/build/native" -G Ninja "${COMMON[@]}"
  cmake --build "$BIOMETRIC/out/build/native" -j"$J"
fi
ccache -s || true
echo "== AppImage"
APPIMAGE_EXTRACT_AND_RUN=1 BUILD_DIR=native ./tools/make_appimage.sh 2.0.13604.0
echo "== DONE"
