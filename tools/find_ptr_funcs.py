"""Trouve les fonctions atteintes seulement par pointeur (vtables, callbacks) que l'analyse a ratées.
usage: find_ptr_funcs.py <image.pe> <base_hex> <dash_init.cpp> <text_start> <text_end> <data ranges start:end ...>"""
import sys, struct, re
d = open(sys.argv[1],'rb').read(); base = int(sys.argv[2],16)
known = set(int(m,16) for m in re.findall(r'\{ 0x([0-9A-Fa-f]{8}), \w+ \}', open(sys.argv[3]).read()))
ts, te = int(sys.argv[4],16), int(sys.argv[5],16)
def w(a): return struct.unpack_from('>I', d, a-base)[0]
def is_term(i):
    op = i >> 26
    return i in (0x4E800020, 0x4E800420, 0) or (op == 18 and not i & 1)  # blr, bctr, padding, b (sans lien)
def is_cand(v): return ts <= v < te and v % 4 == 0 and v not in known and is_term(w(v-4)) and w(v) != 0
cands = {}
for rng in sys.argv[6:]:
    s, e = (int(x,16) for x in rng.split(':'))
    for k, v in enumerate(struct.unpack_from(f'>{len(range(s, e, 4))}I', d, s-base)):
        if ts <= v < te and is_cand(v): cands.setdefault(v, s + 4*k)
# Adresses de fonctions construites dans le code : lis rX,hi ; ... ; addi/ori rY,rX,lo (63 instructions plus loin au plus).
# On part des seuls `lis` dont la moitié haute peut donner une adresse de code : parcourir toutes les instructions en Python
# prenait 30 s par passe de codegen sur Kinect Adventures!.
his = b''.join(re.escape(bytes([h])) for h in range(ts >> 24, (te >> 24) + 1))
refs = {}
for m in re.finditer(rb'[\x3C-\x3F][\x00\x20\x40\x60\x80\xA0\xC0\xE0][' + his + rb']', d[max(0, ts-base-63*4):te-base]):
    a = max(base, ts-63*4) + m.start()
    if a & 3: continue
    j = w(a); r = (j >> 21) & 31; hi = (j & 0xFFFF) << 16
    if r == 0 or not ts - 0x10000 < hi < te + 0x10000: continue
    for b in range(a+4, min(a + 64*4, te), 4):
        i = w(b); op = i >> 26
        if b >= ts and (op == 14 and (i >> 16) & 31 == r or op == 24 and (i >> 21) & 31 == r):   # addi rD,rA,SIMM ; ori rA,rS,UIMM
            imm = i & 0xFFFF
            v = (hi + (imm - 0x10000 if op == 14 and imm & 0x8000 else imm)) & 0xFFFFFFFF
            if is_cand(v): refs[v] = min(b, refs.get(v, b))
        # registre réécrit entre-temps : on abandonne
        if (i >> 21) & 31 == r and op in (14, 15, 24, 31, 32): break
for v in refs: cands.setdefault(v, refs[v])
print(f'# fonctions connues: {len(known)}, candidates: {len(cands)}', file=sys.stderr)
for v in sorted(cands): print(f'0x{v:08X} = {{}}  # ref 0x{cands[v]:08X}')
