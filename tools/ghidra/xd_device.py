"""Ce que xd_ghidra.py sait du D3DDevice d'un jeu, sans Ghidra : champs du périphérique, prototypes des rôles D3D et
fonctions qui touchent aux registres EDRAM.

Rien n'est par jeu : la disposition vient de l'analyse d3d_match de la construction (analysis.json), les noms de registres de
register_table.inc, les groupes de registres de xenos_decode.h, les registres d'appel de games/_generic/native/front.cpp.
Dashboard : la même analyse sur ses exécutables ; XAM (le Guide) : native_gpu/profiles/hud_xam13604.h.
"""
import heapq
import os
import re
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
REGISTER_TABLE = os.path.join(ROOT, "runtime/include/runtime/graphics/register_table.inc")
XENOS_DECODE = os.path.join(ROOT, "ngpu_core/src/xenos_decode.h")

# Registres qui disent où et comment une passe écrit dans l'EDRAM, et comment elle en sort (Resolve).
EDRAM_REGISTERS = ("RB_SURFACE_INFO", "RB_COLOR_INFO", "RB_DEPTH_INFO", "RB_COLOR1_INFO", "RB_COLOR2_INFO", "RB_COLOR3_INFO",
                   "RB_MODECONTROL", "PA_SC_AA_CONFIG", "RB_COPY_CONTROL", "RB_COPY_DEST_BASE", "RB_COPY_DEST_PITCH",
                   "RB_COPY_DEST_INFO", "RB_DEPTH_CLEAR", "RB_COLOR_CLEAR", "RB_COLOR_CLEAR_LOW")

# Blocs du périphérique hors registres : nom dans `layout` -> (type, nombre)
BLOCKS = {"fetch_constants": ("u32", 32 * 6), "vertex_constants": ("f32", 256 * 4), "pixel_constants": ("f32", 256 * 4),
          "vertex_bool_constants": ("u32", 4), "pixel_bool_constants": ("u32", 4), "index_buffer": ("u32", 1),
          "pixel_shader": ("u32", 1), "vertex_shader": ("u32", 1)}
# Champs isolés lus par d3d_match dans `offsets` (les autres clés n'y sont pas des décalages du périphérique)
SCALARS = ("fence_ptr", "fence_value", "pending_segments", "tile_predicate", "present_interval", "gamma_ramp")
SIZES = {"u32": 4, "f32": 4}

DEV = "D3DDevice*"
# rôle -> (type de retour, [(nom, type, registre)]) : les registres sont ceux que les crochets de front.cpp lisent
_SHADER = ("void", [("dev", DEV, "r3"), ("shader", "void*", "r4")])
PROTOTYPES = {
    "DrawVertices": ("void", [("dev", DEV, "r3"), ("primitive", "u32", "r4"), ("start_vertex", "u32", "r5"), ("count", "u32", "r6")]),
    "DrawIndexedVertices": ("void", [("dev", DEV, "r3"), ("primitive", "u32", "r4"), ("base_vertex", "u32", "r5"),
                                     ("start_index", "u32", "r6"), ("count", "u32", "r7")]),
    "BeginVertices": ("void*", [("dev", DEV, "r3"), ("primitive", "u32", "r4"), ("count", "u32", "r5"), ("stride", "u32", "r6")]),
    "EndVertices": ("void", [("dev", DEV, "r3")]),
    "Clear": ("void", [("dev", DEV, "r3"), ("flags", "u32", "r4"), ("rect", "void*", "r5"), ("color", "void*", "r6"),
                       ("z", "f64", "f1"), ("stencil", "u32", "r7")]),
    "BeginTiling": ("void", [("dev", DEV, "r3"), ("flags", "u32", "r4"), ("tile_count", "u32", "r5"), ("tile_rects", "void*", "r6"),
                             ("clear_color", "void*", "r7"), ("z", "f64", "f1"), ("stencil", "u32", "r8")]),
    "Resolve": ("void", [("dev", DEV, "r3"), ("flags", "u32", "r4"), ("source_rect", "void*", "r5"), ("dest_texture", "void*", "r6"),
                         ("dest_point", "void*", "r7"), ("level", "u32", "r8"), ("slice", "u32", "r9"),
                         ("clear_color", "void*", "r10"), ("clear_z", "f64", "f1")]),
    "ResolveInner": ("void", [("dev", DEV, "r3"), ("flags", "u32", "r4"), ("source_rect", "void*", "r5"), ("zero6", "u32", "r6"),
                              ("zero7", "u32", "r7"), ("dest_texture", "void*", "r8"), ("dest_point", "void*", "r9"),
                              ("level", "u32", "r10")]),
    "SetDepthStencilSurface": ("void", [("dev", DEV, "r3"), ("surface", "void*", "r4")]),
    "SetTexture": ("void", [("dev", DEV, "r3"), ("sampler", "u32", "r4"), ("texture", "void*", "r5")]),
    "SetVertexShader": _SHADER,
    "SetPixelShader": _SHADER,
    "SetPredication": ("void", [("dev", DEV, "r3"), ("tile_mask", "u32", "r4")]),
}
# Rôles dont seul le premier argument est établi : il est typé, les autres restent ceux que le décompilateur trouve
DEVICE_ONLY_ROLES = ("Swap", "BeginIndexedVertices", "RunCommandBuffer", "BeginCommandBuffer", "EndCommandBuffer",
                     "InsertCallback", "DrawVerticesUP", "DrawIndexedVerticesUP", "GpuLoadShaders", "BeginTilingInternal",
                     "BeginTilingClear", "ClearInner", "ClearEmit", "SetGammaRamp", "SetPWLGamma")


def register_names(path=REGISTER_TABLE):
    """{numéro: (nom, est un flottant)} des registres Xenos."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    return {int(n, 16): (name, kind == "kFloat")
            for n, kind, name in re.findall(r"XE_GPU_REGISTER\((0x[0-9A-Fa-f]+),\s*(\w+),\s*(\w+)\)", text)}


def register_groups(path=XENOS_DECODE):
    """[(premier registre, nombre)] des groupes de l'ombre du périphérique, dans l'ordre de `layout.register_groups`."""
    with open(path, encoding="utf-8") as f:
        block = re.search(r"kRegisterGroups\[\] = \{(.*?)\};", f.read(), re.S).group(1)
    return [(int(a, 16), int(n)) for a, _, n in re.findall(r"\{(0x[0-9A-Fa-f]+),\s*(\d+),\s*(\d+)\}", block)]


def register_offsets(layout):
    """{décalage dans le périphérique: (registre, nom, est un flottant)} d'après `layout.register_groups` d'un jeu."""
    names = register_names()
    out = {}
    for (first, count), base in zip(register_groups(), layout.get("register_groups", [])):
        # Au-delà de 0x2387 le dernier groupe n'est plus une ombre : champs du CPU (fence à +10908), plans de coupe à +10272.
        for k in range(min(count, 8) if first == 0x2380 else count):
            name, is_float = names.get(first + k, (f"reg_{first + k:04X}", False))
            out[base + 4 * k] = (first + k, name, is_float)
    return out


def device_fields(layout, offsets, depth_surface=None):
    """[(décalage, nom, type, nombre, commentaire)] de la structure D3DDevice, triés, sans recouvrement."""
    fields = [(off, name, "f32" if is_float else "u32", 1, f"registre 0x{reg:04X}")
              for off, (reg, name, is_float) in register_offsets(layout).items()]
    fields += [(layout[k], k, t, n, "bloc lu par d3d_match") for k, (t, n) in BLOCKS.items() if k in layout]
    fields += [(offsets[k], k, "u32", 1, "champ lu par d3d_match") for k in SCALARS if k in offsets]
    if depth_surface is not None:
        fields.append((depth_surface - 16, "render_target_surface", "u32", 4, "les 4 mots avant la surface de profondeur"))
        fields.append((depth_surface, "depth_stencil_surface", "u32", 1, "r4 de SetDepthStencilSurface"))
    out, end = [], 0
    for off, name, t, n, comment in sorted(fields, key=lambda f: f[0]):
        if off >= end:
            out.append((off, name, t, n, comment))
            end = off + SIZES[t] * n
    return out


def prototype(role, base_arg=True):
    """(retour, paramètres) d'un rôle, ou None ; `base_arg` : DrawIndexedVertices reçoit un sommet de base."""
    proto = PROTOTYPES.get(role)
    if proto and role == "DrawIndexedVertices" and not base_arg:
        ret, p = proto
        proto = (ret, [p[0], p[1], ("start_index", "u32", "r5"), ("count", "u32", "r6")])
    return proto


# ---- flot de données : ce qui, dans chaque registre, vaut « périphérique + décalage » ----
#
# Valeurs possibles d'un registre (ou d'une case de pile), l'ensemble vide = inconnu :
#   ("d", décalage, indexé, registre d'entrée)  le périphérique + décalage, reçu dans ce registre
#   ("k", valeur, indexé)                       un entier (indexé : partie inconnue en plus de la valeur)
#   ("sp", décalage)                            la pile, par rapport à r1 à l'entrée
#   ("a4",)                                     r4 à l'entrée (la surface de SetDepthStencilSurface)
# Analyse « au moins un chemin » : aux jonctions les valeurs s'ajoutent. _WIDTH borne les valeurs distinctes d'une sorte : un
# pointeur de boucle devient « base + index » au lieu de parcourir la mémoire.

_WIDTH = 4
_NONE = frozenset()
_UNKNOWN = frozenset({("k", 0, True)})
_D_STORES = {36: 4, 37: 4, 38: 1, 39: 1, 44: 2, 45: 2, 52: 4, 53: 4, 54: 8, 55: 8}
_D_LOADS = {32: 4, 33: 4, 34: 1, 35: 1, 40: 2, 41: 2, 42: 2, 43: 2, 48: 4, 49: 4, 50: 8, 51: 8}
_X_LOADS = {20: 4, 21: 8, 23: 4, 53: 8, 55: 4, 84: 8, 87: 1, 119: 1, 279: 2, 311: 2, 343: 2, 375: 2, 534: 4, 535: 4, 567: 4,
            599: 8, 631: 8, 790: 2}
_X_FLOAT_LOADS = {535, 567, 599, 631}
_X_STORES = {149: 8, 150: 4, 151: 4, 181: 8, 183: 4, 214: 8, 215: 1, 231: 16, 247: 1, 407: 2, 439: 2, 487: 16, 662: 4, 663: 4,
             695: 4, 727: 8, 759: 8, 918: 2, 983: 4}
_X_UPDATES = {53, 55, 119, 181, 183, 247, 311, 375, 439, 567, 631, 695, 759}
_X_WRITES_RA = {24, 26, 27, 28, 58, 60, 124, 284, 316, 412, 476, 536, 539, 792, 794, 824, 826, 827, 922, 954}
_X_WRITES_NONE = {0, 4, 32, 68, 246, 278, 467, 598, 854, 982, 1014}


def _s32(v):
    return ((v + 0x80000000) & 0xFFFFFFFF) - 0x80000000


def _join(into, values):
    """Ajoute `values` à l'ensemble `into` en bornant chaque sorte à _WIDTH ; vrai si `into` a changé."""
    changed = False
    for v in sorted(values):
        if v in into:
            continue
        if v[0] != "a4":
            kind = (v[0], v[2:])    # même sorte : même genre, même indexation, même registre d'entrée
            same = [x for x in into if (x[0], x[2:]) == kind]
            if len(same) >= _WIDTH:
                if v[0] == "sp" or v[2]:
                    continue
                v = (v[0], min(x[1] for x in same), True) + v[3:]
                if v in into or sum(1 for x in into if (x[0], x[2:]) == (v[0], v[2:])) >= _WIDTH:
                    continue
        into.add(v)
        changed = True
    return changed


def _add(x, y):
    """Somme de deux ensembles de valeurs : un décalage inconnu ajouté au périphérique le garde, marqué indexé."""
    if not x and not y:
        return _NONE
    out = set()
    for a in x or _UNKNOWN:
        for b in y or _UNKNOWN:
            p, q = (b, a) if a[0] == "k" else (a, b)
            if q[0] != "k":
                continue
            if p[0] == "d":
                out.add(("d", _s32(p[1] + q[1]), p[2] or q[2], p[3]))
            elif p[0] == "k":
                out.add(("k", _s32(p[1] + q[1]), p[2] or q[2]))
            elif p[0] == "sp" and not q[2]:
                out.add(("sp", p[1] + q[1]))
    capped = set()
    _join(capped, out)
    return frozenset(capped)


def _const(v):
    return frozenset({("k", _s32(v), False)})


def _branch(w, pc):
    """Cible d'un branchement direct (b, bc) à l'adresse pc."""
    if w >> 26 == 18:
        li = (w & 0x03FFFFFC) - ((w & 0x02000000) << 1)
    else:
        li = (w & 0xFFFC) - ((w & 0x8000) << 1)
    return li if w & 2 else pc + li


def _is_branch(w):
    return w >> 26 in (16, 18) or (w >> 26 == 19 and ((w >> 1) & 0x3FF) in (16, 528))


def _step(st, w, access):
    """Effet d'une instruction hors branchement sur l'état `st` ; `access(écriture, adresses, taille, source)` note les accès."""
    op, d, a, b = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    imm = (w & 0xFFFF) - ((w & 0x8000) << 1)
    get = lambda r: st.get(r, _NONE)
    base = lambda r: get(r) if r else _const(0)    # rA = 0 dans une adresse : zéro, pas r0

    def put(r, values):
        if values:
            st[r] = values
        else:
            st.pop(r, None)

    def load(ea, size, into):
        access(False, ea, size, _NONE)
        if into is None:
            return
        found = set()
        for v in ea:
            if v[0] == "sp" and size >= 4:
                _join(found, st.get(("s", v[1]), _NONE))
        put(into, frozenset(found))

    def store(ea, size, source):
        access(True, ea, size, source)
        slots = [v[1] for v in ea if v[0] == "sp"]
        for slot in slots:
            kept = set(source) if size >= 4 else set()
            if len(slots) > 1:
                _join(kept, st.get(("s", slot), _NONE))
            put(("s", slot), frozenset(kept))

    if op in (14, 15, 12, 13):
        k = imm << 16 if op == 15 else imm
        if op in (14, 15) and not a:
            put(d, _const(k))
        elif not k:
            put(d, get(a))    # addi rD, rA, 0 : une copie, comme mr
        else:
            put(d, _add(get(a), _const(k)))
    elif op in _D_STORES:
        ea = _add(base(a), _const(imm))
        store(ea, _D_STORES[op], get(d) if op < 48 else _NONE)
        if op & 1:
            put(a, ea)
    elif op in _D_LOADS:
        ea = _add(base(a), _const(imm))
        load(ea, _D_LOADS[op], d if op < 48 else None)
        if op & 1:
            put(a, ea)
    elif op in (58, 62):
        ea = _add(base(a), _const(imm & ~3))
        if op == 62:
            store(ea, 8, get(d))
        else:
            load(ea, 4 if w & 3 == 2 else 8, d)
        if w & 3 == 1:
            put(a, ea)
    elif op == 46:
        for r in range(d, 32):
            st.pop(r, None)
    elif op in (7, 8):
        values = get(a)
        if values and all(v[0] == "k" and not v[2] for v in values):
            put(d, frozenset(("k", _s32(v[1] * imm if op == 7 else imm - v[1]), False) for v in values))
        else:
            put(d, _UNKNOWN if op == 7 else _NONE)
    elif op in (24, 25):
        u = (w & 0xFFFF) << (16 if op == 25 else 0)
        values = get(d)
        if not u:
            put(a, values)
        elif values and all(v[0] == "k" and not v[2] for v in values):
            put(a, frozenset(("k", _s32(v[1] | u), False) for v in values))
        else:
            st.pop(a, None)
    elif op == 21:
        sh, mb, me = b, (w >> 6) & 31, (w >> 1) & 31
        values = get(d)
        if (sh, mb, me) == (0, 0, 31):
            put(a, values)
        elif values and mb <= me and all(v[0] == "k" and not v[2] for v in values):
            mask = (0xFFFFFFFF >> mb) & (0xFFFFFFFF << (31 - me))
            put(a, frozenset(("k", _s32(((v[1] << sh) | ((v[1] & 0xFFFFFFFF) >> (32 - sh))) & mask), False) for v in values))
        else:
            put(a, _UNKNOWN)
    elif op == 30:
        sh = b | ((w & 2) << 4)
        if not sh and (w >> 2) & 7 == 0:    # clrldi : copie d'un pointeur de 32 bits
            put(a, get(d))
        else:
            put(a, _UNKNOWN)
    elif op in (20, 23, 26, 27, 28, 29):
        st.pop(a, None)
    elif op == 4:
        if w & 0x7F3 in (0x1C3, 0x3C3):    # stvx128, stvxl128
            store(_add(base(a), get(b)), 16, _NONE)
    elif op == 31:
        xo = (w >> 1) & 0x3FF
        if xo in _X_STORES:
            ea = _add(base(a), get(b))
            store(ea, _X_STORES[xo], get(d) if xo in (149, 151, 181, 183) else _NONE)
            if xo in _X_UPDATES:
                put(a, ea)
        elif xo in _X_LOADS:
            ea = _add(base(a), get(b))
            load(ea, _X_LOADS[xo], None if xo in _X_FLOAT_LOADS else d)
            if xo in _X_UPDATES:
                put(a, ea)
        elif xo == 444:
            if d == b:    # mr a, d
                put(a, get(d))
            else:
                st.pop(a, None)
        elif xo == 986:    # extsw
            put(a, get(d))
        elif xo == 266:
            put(d, _add(get(a), get(b)))
        elif xo == 40:    # subf d, a, b : b - a
            sub = get(a)
            if sub and all(v[0] == "k" and not v[2] for v in sub):
                put(d, _add(get(b), frozenset(("k", -v[1], False) for v in sub)))
            else:
                put(d, _add(get(b), _UNKNOWN) if any(v[0] == "d" for v in get(b)) else _NONE)
        elif xo in _X_WRITES_RA:
            st.pop(a, None)
        elif xo not in _X_WRITES_NONE:
            st.pop(d, None)


def default_entry():
    """État à l'entrée d'une fonction dont on ne sait rien : r3 = le périphérique, r4 retenu."""
    return {1: {("sp", 0)}, 3: {("d", 0, False, 3)}, 4: {("a4",)}}


def analyse(words, base, calls_kept=(), entry=None):
    """Flot de données d'une fonction : (accès, appels).

    accès = {(écriture, décalage, taille, indexé, registre d'entrée, la valeur écrite est r4 à l'entrée)} ;
    appels = {cible: {registre: {(décalage, indexé)}}}, `bl` et appels terminaux, avec le périphérique passé dans r3 à r10.
    Les branches et les boucles sont suivies ; un `bctr` (table de saut) mène à tout code qu'aucun branchement n'atteint.
    Un appel perd r0 et r3 à r12, sauf vers `calls_kept` (aides de sauvegarde des registres du prologue).
    """
    found, calls, n = set(), {}, len(words)
    if not n:
        return found, calls
    leaders = {0}
    for i, w in enumerate(words):
        if _is_branch(w):
            leaders.add(i + 1)
            if w >> 26 != 19 and not w & 1:
                t = (_branch(w, base + 4 * i) - base) // 4
                if 0 <= t < n:
                    leaders.add(t)
    leaders = sorted(x for x in leaders if x < n)
    ends = dict(zip(leaders, leaders[1:] + [n]))

    def access(store, ea, size, source):
        for v in ea:
            if v[0] == "d":
                found.add((store, v[1] & ~15 if size == 16 else v[1], size, v[2], v[3], store and size == 4 and ("a4",) in source))

    def call(target, st):
        args = calls.setdefault(target, {})
        for r in range(3, 11):
            for v in st.get(r, _NONE):
                if v[0] == "d":
                    args.setdefault(r, set()).add((v[1], v[2]))

    states = {0: {k: frozenset(v) for k, v in (default_entry() if entry is None else entry).items()}}
    table, todo, queued = {}, [0], {0}    # table : état aux `bctr` ; todo : blocs à refaire, le plus bas d'abord

    def push(block):
        if block not in queued:
            queued.add(block)
            heapq.heappush(todo, block)

    def flow(block, st):
        if block >= n:
            return
        old = states.get(block)
        if old is None:
            states[block] = dict(st)
            push(block)
            return
        changed = False
        for key, values in st.items():
            before = old.get(key, _NONE)
            if values is before or values <= before:
                continue
            merged = set(before)
            if _join(merged, values):
                old[key] = frozenset(merged)
                changed = True
        if changed:
            push(block)

    while todo:
        while todo:
            block = heapq.heappop(todo)
            queued.discard(block)
            st = dict(states[block])
            for i in range(block, ends[block]):
                w = words[i]
                if not _is_branch(w):
                    _step(st, w, access)
                    continue
                op, bo, indirect = w >> 26, (w >> 21) & 31, w >> 26 == 19
                always = op == 18 or bo & 0x14 == 0x14
                target = None if indirect else _branch(w, base + 4 * i)
                if w & 1:    # appel
                    if target is not None:
                        call(target, st)
                    if target not in calls_kept:
                        for r in (0, *range(3, 13)):
                            st.pop(r, None)
                    flow(i + 1, st)
                    continue
                if indirect:
                    if always and (w >> 1) & 0x3FF == 528:
                        for key, values in st.items():
                            _join(table.setdefault(key, set()), values)
                elif 0 <= (target - base) // 4 < n:
                    flow((target - base) // 4, st)
                else:
                    call(target, st)
                if not always:
                    flow(i + 1, st)
            if ends[block] < n and not _is_branch(words[ends[block] - 1]):
                flow(ends[block], st)
        if table:
            for block in leaders:
                if block not in states:
                    flow(block, {k: frozenset(v) for k, v in table.items()})
    return found, calls


def far_reaching(words, first, last):
    """Vrai si un addi ou un accès mémoire porte une constante proche des registres du périphérique, décalages `first` à
    `last` (à 0x800 près en dessous : décalage construit en deux fois)."""
    low = first - 0x800
    return any((w >> 26 == 14 or 32 <= w >> 26 <= 55 or w >> 26 in (58, 62)) and low <= w & 0xFFFF <= last for w in words)


def scan(words_at, starts, end, helpers, layout, block=None):
    """{début: {"ecrit": {registres}, "lit": {registres}, "indexe": {registres écrits seulement par base + index},
    "appels": {cibles}, "r4": {décalages où r4 est écrit}, "recu": {registre d'entrée: {décalages}} des écritures EDRAM}}.

    `words_at(début, fin)` rend les mots d'instruction d'une fonction ; `starts` trié ; `end(début)` sa borne haute. Le
    périphérique passé en argument (r3 à r10, avec son décalage) est suivi dans la fonction appelée quand `block(adresse)`
    est vrai pour les deux : hors de la bibliothèque D3D, le r3 d'une fonction est un objet quelconque. Hors d'elle, seules
    les fonctions `far_reaching` sont analysées (les autres ne donnent que leurs appels).
    """
    regs = register_offsets(layout)
    first, last = min(regs), max(regs)
    known = set(starts)
    bounds = {}
    for i, start in enumerate(starts):
        stop = end(start)
        bounds[start] = min(stop, starts[i + 1]) if i + 1 < len(starts) else stop
    entries, results = {}, {}
    todo = list(reversed(starts))
    pending = set(todo)
    while todo:
        start = todo.pop()
        pending.discard(start)
        entry = entries.get(start) or default_entry()
        words = words_at(start, bounds[start])
        if block is None or block(start) or far_reaching(words, first, last):
            found, calls = analyse(words, start, helpers, entry)
        else:
            found = set()
            calls = {_branch(w, start + 4 * i): {} for i, w in enumerate(words) if w >> 26 == 18 and w & 1}
        f = results.setdefault(start, {"acces": set(), "appels": set()})
        f["acces"] |= found
        f["appels"] |= set(calls) - set(helpers)
        for target, args in calls.items():
            if target not in known or target in helpers or target == start or (block and not (block(start) and block(target))):
                continue
            new = entries.get(target) or default_entry()
            changed = False
            for r, values in args.items():
                changed |= _join(new.setdefault(r, set()), {("d", off, indexed, r) for off, indexed in values})
            if changed:
                entries[target] = new
                if target not in pending:
                    todo.append(target)
                    pending.add(target)
    out = {}
    for start, f in results.items():
        written, read, exact, r4, via = set(), set(), set(), set(), set()
        for store, off, size, indexed, origin, is_r4 in f["acces"]:
            if is_r4 and not indexed:
                r4.add(off)
            for o in range(off & ~3, off + size, 4):
                if o not in regs:
                    continue
                name = regs[o][1]
                (written if store else read).add(name)
                if store and not indexed:
                    exact.add(name)
                if store and name in EDRAM_REGISTERS:
                    via.add(origin)
        entry = entries.get(start) or default_entry()
        received = {r: {v[1] for v in entry.get(r, ()) if v[0] == "d"} for r in via}
        out[start] = {"ecrit": written, "lit": read, "indexe": written - exact, "appels": f["appels"], "r4": r4, "recu": received}
    return out


def device_registers(f):
    """Registres d'entrée d'une fonction EDRAM qui reçoivent le périphérique lui-même (pas un pointeur à l'intérieur)."""
    return sorted(r for r, offsets in f["recu"].items() if offsets == {0})


# ---- Dashboard : le Guide (xam.xex) a sa propre D3D, établie à la main dans le profil natif ----

HUD_PROFILE = os.path.join(ROOT, "native_gpu/profiles/hud_xam13604.h")
HUD_ROLES = ("BeginVertices", "EndVertices", "DrawVerticesUP", "DrawVertices", "Resolve")


def hud_profile(path=HUD_PROFILE):
    """(disposition, {rôle: adresse}) de la D3D 2099 de XAM : groupes de registres décalés, objets shader déplacés, constantes
    à la place canonique."""
    with open(path, encoding="utf-8") as f:
        values = {name: int(v, 0) for name, v in re.findall(r"constexpr uint32_t k(\w+) = (\w+);", f.read())}
    with open(XENOS_DECODE, encoding="utf-8") as f:
        block = re.search(r"kRegisterGroups\[\] = \{(.*?)\};", f.read(), re.S).group(1)
    layout = {"register_groups": [int(o) + values["RegisterShift"]
                                  for o in re.findall(r"\{0x[0-9A-Fa-f]+,\s*(\d+),\s*\d+\}", block)],
              "fetch_constants": 1152, "vertex_constants": 1920, "pixel_constants": 6016, "vertex_bool_constants": 10112,
              "pixel_bool_constants": 10128, "pixel_shader": values["PixelShader"], "vertex_shader": values["VertexShader"]}
    return layout, {role: values[role] for role in HUD_ROLES}


def image_words(image, base):
    """`words_at` d'une image mémoire chargée à `base`."""
    def words_at(start, stop):
        o = start - base
        n = max(0, (min(stop - base, len(image)) - o) // 4)
        return struct.unpack_from(f">{n}I", image, o) if o >= 0 else ()
    return words_at


def edram_users(scanned):
    """Fonctions qui écrivent un registre EDRAM du périphérique : {début: (écrits, lus)} (registres EDRAM seuls)."""
    keep = set(EDRAM_REGISTERS)
    return {a: (f["ecrit"] & keep, f["lit"] & keep) for a, f in scanned.items() if f["ecrit"] & keep}


def callers(scanned, targets):
    """{cible: [débuts des fonctions qui l'appellent par `bl`]}."""
    out = {t: [] for t in targets}
    for a in sorted(scanned):
        for t in scanned[a]["appels"]:
            if t in out:
                out[t].append(a)
    return out


def d3d_block(roles, margin=0x10000, gap=0x40000):
    """Prédicat « cette adresse est dans la bibliothèque D3D » : liée d'un tenant autour des rôles reconnus, parfois en deux
    morceaux éloignés (dash.xex : 6 Mo entre les deux). Sans rôle reconnu, tout y est."""
    at = sorted(a for r, a in roles.items() if r in PROTOTYPES or r in DEVICE_ONLY_ROLES)
    spans = []
    for a in at:
        if spans and a - spans[-1][1] <= gap:
            spans[-1][1] = a
        else:
            spans.append([a, a])
    return lambda a: not spans or any(lo - margin <= a <= hi + margin for lo, hi in spans)


def split_by_d3d(users, roles):
    """(dans le bloc D3D, hors du bloc) : ailleurs, un accès par r3 à ces décalages vise presque toujours un autre objet."""
    block = d3d_block(roles)
    return {a: u for a, u in users.items() if block(a)}, {a: u for a, u in users.items() if not block(a)}


def edram_report(title, scanned, names, users, outside=()):
    """Index lisible (Markdown) des fonctions EDRAM : ce qu'elles écrivent et lisent, qui les appelle, comment elles reçoivent
    le périphérique."""
    who = callers(scanned, users)
    label = lambda a: names.get(a) or f"sub_{a:08X}"

    def short(regs, indexed=()):
        return " ".join(r + ("[i]" if r in indexed else "") for r in EDRAM_REGISTERS if r in regs) or "-"

    lines = [f"# Fonctions de {title} qui écrivent les registres EDRAM du périphérique", "",
             "Flot de données sur les branches, les boucles, la pile et les appels au sein de la bibliothèque D3D. `[i]` : écrit "
             "à « base + index », le registre nommé est la base. N'y sont pas : un périphérique relu d'une variable globale ou "
             "d'un autre objet, un décalage lu dans une table, un appel indirect.", "",
             "| fonction | adresse | écrit | lit | appelée par | périphérique |", "|---|---|---|---|---|---|"]
    for a in sorted(users):
        written, read = users[a]
        froms = who[a]
        shown = ", ".join(label(c) for c in froms[:6]) + (f" (+{len(froms) - 6})" if len(froms) > 6 else "")
        received = " ".join(f"r{r}" + "".join(f"+0x{o:X}" for o in sorted(offsets - {0}))
                            for r, offsets in sorted(scanned[a]["recu"].items()))
        lines.append(f"| {label(a)} | `{a:08X}` | {short(written, scanned[a]['indexe'])} | {short(read)} "
                     f"| {shown or '(aucun appel direct)'} | {received} |")
    if outside:
        lines += ["", "Écartées, loin du bloc D3D (leur r3 est sans doute un autre objet) : "
                  + " ".join(f"`{a:08X}`" for a in sorted(outside))]
    return "\n".join(lines) + "\n"
