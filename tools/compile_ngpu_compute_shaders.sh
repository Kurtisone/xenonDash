#!/bin/sh
# Compile les shaders de calcul de ngpu_core/src/shaders (GLSL, ecrits pour ce projet) en SPIR-V embarque : <nom>_cs.h.
set -e
cd "$(dirname "$0")/.."
tmp=$(mktemp)
for name in alias_depth:vulkan1.1 export_swap:vulkan1.2; do
  target=${name#*:}
  name=${name%:*}
  src=ngpu_core/src/shaders/$name.comp
  out=ngpu_core/src/shaders/${name}_cs.h
  glslangValidator -V --target-env "$target" -o "$tmp" "$src" > /dev/null
  python3 - "$tmp" "$out" "$name" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
name = sys.argv[3]
lines = [f"// Genere par tools/compile_ngpu_compute_shaders.sh depuis {name}.comp - ne pas modifier.", "#pragma once", "", "#include <cstdint>", "",
         f"inline constexpr uint8_t k_{name}_cs[] = {{"]
for i in range(0, len(data), 16):
    lines.append("    " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
lines.append("};")
open(sys.argv[2], 'w').write("\n".join(lines) + "\n")
PY
  echo "$out : $(wc -c < "$out") octets"
done
rm -f "$tmp"
