#!/usr/bin/env bash
# tools/xexinfo (outil d'analyse XEX : image PE décodée, base, sections) : clone XenonRecomp (hedge-dev, MIT) à la révision
# épinglée dans third_party/XenonRecomp s'il est absent, puis compile tools/xexinfo/build/xexinfo. Sans effet si l'outil est à jour.
# Appelé au besoin par tools/regen_xam_modules.py et tools/make_appimage.sh ; à la main après un clone neuf.
#
# Variables : XENONRECOMP_URL (amont), XENONRECOMP_REF (révision, défaut ddd128b), XENONRECOMP_DIR (clone existant à utiliser).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
URL="${XENONRECOMP_URL:-https://github.com/hedge-dev/XenonRecomp.git}"
REF="${XENONRECOMP_REF:-ddd128bcca99fe8bfbb99bea583c972351fa6ace}"
DIR="${XENONRECOMP_DIR:-$ROOT/third_party/XenonRecomp}"
B="$ROOT/tools/xexinfo/build"

if [[ ! -d $DIR/XenonUtils ]]; then
  mkdir -p "$(dirname "$DIR")"
  git clone -q "$URL" "$DIR"
  git -C "$DIR" checkout -q "$REF"
  git -C "$DIR" submodule update -q --init --recursive
fi
if [[ ! -f $B/build.ninja ]]; then
  cmake -S "$ROOT/tools/xexinfo" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++ -DXENONRECOMP_DIR="$DIR" > "$B.configure.log" 2>&1 || { tail -20 "$B.configure.log"; exit 1; }
fi
cmake --build "$B" > "$B.log" 2>&1 || { tail -30 "$B.log"; exit 1; }
echo "xexinfo prêt : $B/xexinfo"
