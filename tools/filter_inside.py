"""Écarte les candidates situées à l'intérieur d'une fonction déjà générée.
usage: filter_inside.py <generated_dir> <candidates.toml>"""
import sys, re, glob, bisect
# Étendue d'une fonction = plus haute étiquette loc_ citée dans son corps, calculée seulement pour celles qui précèdent une candidate.
bodies = {}   # début -> [(fichier, début du corps, fin)]
for f in glob.glob(sys.argv[1] + '/*_recomp.*.cpp'):
    d = open(f, 'rb').read()
    cur = None
    for m in re.finditer(rb'FUNC(?:_IMPL)?\((?:__imp__)?sub_([0-9A-F]{8})\)', d):
        bol = d.rfind(b'\n', 0, m.start()) + 1
        if not re.match(rb'(?:DEFINE_RT_FUNC|PPC_FUNC_IMPL|RT_FUNC)\((?:__imp__)?sub_', d[bol:m.end()]) or d.find(b'(', bol) < m.start(): continue
        if cur: bodies.setdefault(cur[0], []).append((f, cur[1], bol))
        eol = d.find(b'\n', m.end())
        cur = (int(m.group(1), 16), eol if eol >= 0 else len(d))
    if cur: bodies.setdefault(cur[0], []).append((f, cur[1], len(d)))
starts = sorted(bodies)
ext = {}
def extent(s):
    if s not in ext:
        ext[s] = s
        for f, lo, hi in bodies[s]:
            with open(f, 'rb') as fh:
                fh.seek(lo)
                ext[s] = max([ext[s]] + [int(a, 16) for a in re.findall(rb'loc_([0-9A-F]{8})', fh.read(hi - lo))])
    return ext[s]
kept = rej = 0
for line in open(sys.argv[2]):
    m = re.match(r'0x([0-9A-F]{8})', line)
    if not m: continue
    x = int(m.group(1), 16)
    i = bisect.bisect_left(starts, x) - 1
    if i >= 0 and extent(starts[i]) >= x:
        rej += 1; print(f'# rejet (dans sub_{starts[i]:08X}) ' + line.rstrip(), file=sys.stderr); continue
    kept += 1; print(line.rstrip())
print(f'# gardées {kept}, rejetées {rej}', file=sys.stderr)
