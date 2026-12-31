#!/usr/bin/env bash
# XenosRecomp (traducteur de shaders Xenos -> HLSL/SPIR-V) : sources dans ngpu_core/translator/ (origine : ngpu_core/translator/ORIGIN.md),
# dependances en sous-modules. Compile ngpu_core/translator/build/XenosRecomp/XenosRecomp ; incremental (sans effet si a jour).
#
# Comportements facultatifs du binaire (variables d'environnement à l'exécution) :
#   XENOS_RECOMP_MICROCODE_KEY=1  clés de cache = hachage du microcode (Skate)
#   XENOS_RECOMP_NO_ZSTD=1        cache SPIR-V non compressé (Skate)
#   XENOS_RECOMP_THREADS=N        nombre de threads de traduction (défaut : coeurs ; std::execution::par_unseq était séquentiel sans TBB)
#   XENOS_RECOMP_CACHE_DIR=d      cache disque par shader (<hash>.s SPIR-V, <hash>.x écarté) ; le nom du répertoire doit encoder binaire, shader_common.h et modes
#   XENOS_RECOMP_NGPU=1           rendu natif des Dashboards (export mémoire, Denorm, sommets en coordonnées de fenêtre)
# Sans variable : sortie adaptée au Dashboard 360 (tables de constantes absentes, échantillonneurs non nommés).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="$ROOT/ngpu_core/translator"
B="$DIR/build"

for m in dxc-bin fmt smol-v xxHash zstd; do
  if [[ -z $(ls -A "$DIR/thirdparty/$m" 2>/dev/null) ]]; then
    echo "sous-module absent : ngpu_core/translator/thirdparty/$m : git submodule update --init --recursive" >&2
    exit 1
  fi
done

if [[ ! -f $B/build.ninja ]]; then
  mkdir -p "$B"
  CC="${CC:-clang}" CXX="${CXX:-clang++}" cmake -S "$DIR" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release > "$B/configure.log" 2>&1 \
    || { tail -20 "$B/configure.log"; exit 1; }
fi
cmake --build "$B" -j"$(nproc)" > "$B/build.log" 2>&1 || { tail -30 "$B/build.log"; exit 1; }
if ldd "$B/XenosRecomp/XenosRecomp" | grep "not found"; then
  echo "XenosRecomp construit mais incapable de démarrer (bibliothèque ci-dessus introuvable) : supprimer $B et relancer" >&2
  exit 1
fi
echo "XenosRecomp prêt : $B/XenosRecomp/XenosRecomp"
