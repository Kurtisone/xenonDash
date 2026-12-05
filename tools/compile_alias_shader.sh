#!/bin/sh
# Compile ngpu_core/src/shaders/alias_depth.comp (GLSL, ecrit pour ce projet) en SPIR-V embarque : alias_depth_cs.h.
set -e
cd "$(dirname "$0")/.."
src=ngpu_core/src/shaders/alias_depth.comp
out=ngpu_core/src/shaders/alias_depth_cs.h
tmp=$(mktemp)
glslangValidator -V --target-env vulkan1.1 -o "$tmp" "$src" > /dev/null
python3 - "$tmp" "$out" <<'EOF'
import sys
data = open(sys.argv[1], 'rb').read()
lines = ["// Genere par tools/compile_alias_shader.sh depuis alias_depth.comp - ne pas modifier.", "#pragma once", "", "#include <cstdint>", "",
         "inline constexpr uint8_t k_alias_depth_cs[] = {"]
for i in range(0, len(data), 16):
    lines.append("    " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
lines.append("};")
open(sys.argv[2], 'w').write("\n".join(lines) + "\n")
EOF
rm -f "$tmp"
echo "$out : $(wc -c < "$out") octets"
