#!/usr/bin/env python3
"""Boucle de codegen d'un module du manifeste de dashboards/2.0.13604.0-xam avec `--target` (modules dont la base recouvre celle d'un
autre module du manifeste, comme nuihud.xex en 0x90100000 : un codegen sans --target le refuse). Variante de tools/codegen_module.py :
sections et image lues par tools/xexinfo (aucun argument d'adresse), candidats par pointeur écrits dans un fichier temporaire.

usage : codegen_target.py <nom du module (dash_manifest.toml : out_directory_path)> <fichier.xex>
        (runtime construit au besoin par tools/runtime.py ; écrit dashboards/2.0.13604.0-xam/overrides/<nom>_auto_overrides.toml)"""
import os, re, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import runtime as xd_runtime  # noqa: E402
xd_runtime.ensure()

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "dashboards/2.0.13604.0-xam")
name, xex = sys.argv[1:3]
manifest = os.path.join(P, "dash_manifest.toml")
ov = os.path.join(P, "overrides", f"{name}_auto_overrides.toml")
gen = os.path.join(P, "generated/dash", name)
tmp = tempfile.mkdtemp()
pe = os.path.join(tmp, "img.pe")
info = subprocess.run([os.path.join(ROOT, "tools/xexinfo/build/xexinfo"), xex, pe], capture_output=True, text=True, check=True).stdout
base = [l for l in info.splitlines() if l.startswith("BASE")][0].split()[1][2:]
ts = tsz = None
ranges = []
for l in info.splitlines():
    m = re.match(r"SECT (\S+)\s+0x([0-9A-Fa-f]+) 0x([0-9A-Fa-f]+) flags=(\d+)", l)
    if not m: continue
    s, sz = int(m.group(2), 16), int(m.group(3), 16)
    if m.group(1) == ".text": ts, tsz = s, sz
    elif m.group(1) in (".rdata", ".data"): ranges.append(f"{s:X}:{s + sz:X}")
A = r"0x([0-9A-Fa-f]{8})"
unres, ptr = {}, {}


def write():
    with open(ov, "w") as f:
        f.write(f"# Corrections AUTOMATIQUES ({name}), écrites par tools/codegen_target.py.\n[functions]\n")
        for a, s in sorted(unres.items()): f.write(f"0x{a:08X} = {{}}  # branche depuis 0x{s:08X}\n")
        for a, s in sorted(ptr.items()): f.write(f"0x{a:08X} = {{}}  # ref 0x{s:08X}\n")


write()
for it in range(1, 40):
    p = subprocess.run([xd_runtime.rexglue(), "codegen", "--ignore-stamp", manifest, "--target", name], cwd=P,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    out = p.stdout
    print(f"codegen #{it}: rc={p.returncode}", flush=True)
    if p.returncode:
        new = {}
        for m in re.finditer(rf"^\s+{A} from {A}: b ", out, re.M):
            t, s = int(m.group(1), 16), int(m.group(2), 16)
            if t not in unres: new.setdefault(t, s)
        if not new:
            print(out[-2500:]); sys.exit(1)
        unres.update(new); write(); continue
    cand = os.path.join(tmp, "ptr_candidates.toml")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools/find_ptr_funcs.py"), pe, base, os.path.join(gen, "dash_init.cpp"),
                        f"{ts:X}", f"{ts + tsz:X}"] + ranges, stdout=subprocess.PIPE, text=True, check=True)
    open(cand, "w").write(r.stdout)
    k = subprocess.run([sys.executable, os.path.join(ROOT, "tools/filter_inside.py"), gen, cand], stdout=subprocess.PIPE, text=True, check=True).stdout
    new = {}
    for line in k.splitlines():
        m = re.match(r"0x([0-9A-F]{8}) = \{\}\s+# ref 0x([0-9A-F]{8})", line)
        if m:
            a_ = int(m.group(1), 16)
            if a_ not in unres and a_ not in ptr: new[a_] = int(m.group(2), 16)
    print(f"  par pointeur : {len(new)} nouvelles", flush=True)
    resid = [l for l in out.splitlines() if l.startswith("Unresolved")]
    if not new:
        print(f"terminé : {len(unres)} non résolues, {len(ptr)} par pointeur ; résiduels : {len(resid)}")
        print("\n".join(resid)); sys.exit(0)
    ptr.update(new); write()
sys.exit(2)
