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
DASHB=dashboards/2.0.13604.0-xam/out/build/native

# Runtime (runtime/) : construit ou reconstruit si l'empreinte de ses sources a changé (out/runtime, CFLAGS/CXXFLAGS ci-dessus, ccache).
# Le configure du Dashboard le ferait aussi (cmake/xenondash_runtime.cmake) ; étape séparée pour un journal lisible.
echo "== runtime"
python3 tools/runtime.py ensure

echo "== dash configure + build"
cmake -S dashboards/2.0.13604.0-xam -B "$DASHB" -G Ninja "${COMMON[@]}"
cmake --build "$DASHB" -j"$J"
ccache -s || true
echo "== AppImage"
APPIMAGE_EXTRACT_AND_RUN=1 BUILD_DIR=native ./tools/make_appimage.sh 2.0.13604.0-xam
echo "== DONE"
