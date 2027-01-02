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


def device_functions(roles):
    """Adresses des rôles établis dont r3 est le périphérique."""
    return frozenset(a for r, a in roles.items() if r in PROTOTYPES or r in DEVICE_ONLY_ROLES)


def prototype(role, base_arg=True):
    """(retour, paramètres) d'un rôle, ou None ; `base_arg` : DrawIndexedVertices reçoit un sommet de base."""
    proto = PROTOTYPES.get(role)
    if proto and role == "DrawIndexedVertices" and not base_arg:
        ret, p = proto
        proto = (ret, [p[0], p[1], ("start_index", "u32", "r5"), ("count", "u32", "r6")])
    return proto


# ---- flot de données : ce qui, dans chaque registre, vaut « périphérique + décalage » ----
#
# Valeurs possibles d'un registre (ou d'une case de pile), l'ensemble vide = rien de connu :
#   ("d", décalage, indexé, origine)  le périphérique + décalage ; origine = registre d'entrée (int) ou provenance établie
#   ("u", décalage, indexé, origine)  un pointeur qui n'est pas établi comme périphérique (mais peut l'être) + décalage
#   ("k", valeur, indexé)             un entier (indexé : partie inconnue en plus de la valeur)
#   ("sp", décalage)                  la pile, par rapport à r1 à l'entrée
#   ("t", adresse, taille)            une case quelconque d'une table de .rdata
#   ("a4",)                           r4 à l'entrée (la surface de SetDepthStencilSurface)
# « indexé » = False, True (partie inconnue calculée : l'index d'un tableau), LOADED (lue en mémoire et ajoutée telle quelle : le
# décalage lui-même), ou (adresse, taille) de la table qui le donne.
# Provenances : ("g", adresse) globale ; ("c", cible) retour d'une fonction ; ("f", origine du pointeur, décalage) champ ;
# ("i", adresse de l'appel) retour d'un appel indirect ; ("r", n) registre d'entrée ; None.
# Analyse « au moins un chemin » : aux jonctions les valeurs s'ajoutent, « inconnu » compris. _WIDTH borne les valeurs distinctes
# d'une sorte : un pointeur de boucle devient « base + index » au lieu de parcourir la mémoire.

_WIDTH = 4
_NONE = frozenset()
_UNKNOWN = frozenset({("k", 0, True)})
_POINTERS = 8    # provenances distinctes d'un pointeur non établi gardées par registre
_ANY = ("u", 0, False, None)
_ANY_SET = frozenset({_ANY})
LOADED = "lu"
_TABLE = 512    # cases lues au plus dans une table de décalages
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
    if not into and len(values) == 1:    # le cas courant : rien à trier ni à borner
        into.update(values)
        return True
    changed = False
    for v in (sorted(values, key=repr) if len(values) > 1 else values):    # trié : résultat indépendant du hachage
        if v in into:
            continue
        if v[0] == "u" and sum(1 for x in into if x[0] == "u") >= _POINTERS:
            continue
        if v[0] not in ("a4", "t"):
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


def _index(p, q):
    """« indexé » d'une somme : la table gagne sur le décalage lu, qui gagne sur l'index calculé."""
    for found in (p, q):
        if isinstance(found, tuple):
            return found
    return LOADED if LOADED in (p, q) else p or q


def _add(x, y):
    """Somme de deux ensembles de valeurs : un décalage inconnu ajouté à un pointeur le garde, marqué indexé."""
    if not x and not y:
        return _NONE
    out = set()
    for a in x or _UNKNOWN:
        for b in y or _UNKNOWN:
            p, q = (b, a) if a[0] == "k" else (a, b)
            if q[0] == "k":
                if p[0] in ("d", "u"):
                    out.add((p[0], _s32(p[1] + q[1]), _index(p[2], q[2]), p[3]))
                elif p[0] == "k":
                    out.add(("k", _s32(p[1] + q[1]), _index(p[2], q[2])))
                elif p[0] == "sp" and not q[2]:
                    out.add(("sp", p[1] + q[1]))
                continue
            if p[0] == "t":
                p, q = q, p
            if q[0] == "t":
                if p[0] in ("d", "u"):
                    out.add((p[0], p[1], (q[1], q[2]), p[3]))
                continue
            # Deux pointeurs : l'un des deux sert d'index ; le périphérique l'emporte.
            kinds = {p[0], q[0]}
            if kinds <= {"d", "u"} and kinds != {"d"}:
                for v, other in ((p, q), (q, p)):
                    if v[0] == "d" or "d" not in kinds:    # la constante déjà ajoutée à l'index fait partie du décalage
                        # Un mot lu en mémoire ajouté tel quel (pas mis à l'échelle) est un décalage, pas un index.
                        read = isinstance(other[3], tuple) and other[3][0] in ("g", "f", "c", "i")
                        out.add((v[0], _s32(v[1] + other[1]), _index(v[2], LOADED if read else True), v[3]))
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


def _address(ea):
    """Adresses d'un accès : les 64 premiers Ko invités ne sont pas mappés, donc un « entier inconnu + k » pris pour adresse
    est un pointeur dont on a perdu la trace (masque, décalage, addition d'un inconnu), au décalage k."""
    if not any(v[0] == "k" and v[2] and -0x10000 < v[1] < 0x10000 for v in ea):
        return ea
    return frozenset(("u", v[1], False, None) if v[0] == "k" and v[2] and -0x10000 < v[1] < 0x10000 else v for v in ea)


def _computed(values, op):
    """`op` appliquée aux constantes de `values` ; le reste donne un entier inconnu, sans effacer ce qu'on sait."""
    out = {("k", _s32(op(v[1])), False) for v in values if v[0] == "k" and not v[2]}
    if not values or any(v[0] != "k" or v[2] for v in values):
        out |= _UNKNOWN
    return frozenset(out)


def _step(st, w, access, load_word, stored=None):
    """Effet d'une instruction hors branchement sur l'état `st` ; `access(écriture, adresses, taille, source)` note les accès,
    `load_word(adresses, taille)` donne ce qu'une lecture hors pile rapporte, `stored(adresses, source)` note un mot rangé."""
    op, d, a, b = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    imm = (w & 0xFFFF) - ((w & 0x8000) << 1)
    get = lambda r: st.get(r, _NONE)
    ptr = lambda r: get(r) or _ANY_SET    # ce dont on ne sait rien peut être un pointeur
    base = lambda r: ptr(r) if r else _const(0)    # rA = 0 dans une adresse : zéro, pas r0
    indexed_ea = lambda: _address(_add(ptr(a), get(b)) if a else ptr(b))
    d_ea = lambda k: _address(_add(base(a), _const(k)))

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
        _join(found, load_word(ea, size))
        put(into, frozenset(found))

    def store(ea, size, source):
        access(True, ea, size, source)
        if stored and size == 4:
            stored(ea, source)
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
            put(d, _add(ptr(a), _const(k)))
    elif op in _D_STORES:
        ea = d_ea(imm)
        store(ea, _D_STORES[op], get(d) if op < 48 else _NONE)
        if op & 1:
            put(a, ea)
    elif op in _D_LOADS:
        ea = d_ea(imm)
        load(ea, _D_LOADS[op], d if op < 48 else None)
        if op & 1:
            put(a, ea)
    elif op in (58, 62):
        ea = d_ea(imm & ~3)
        if op == 62:
            store(ea, 8, get(d))
        else:
            load(ea, 4 if w & 3 == 2 else 8, d)
        if w & 3 == 1:
            put(a, ea)
    elif op == 46:
        for r in range(d, 32):
            st.pop(r, None)
    elif op == 47:
        for r in range(d, 32):
            store(d_ea(imm + 4 * (r - d)), 4, get(r))
    elif op in (7, 8):
        put(d, _computed(get(a), (lambda v: v * imm) if op == 7 else (lambda v: imm - v)))
    elif op in (24, 25):
        u = (w & 0xFFFF) << (16 if op == 25 else 0)
        put(a, _computed(get(d), lambda v: v | u) if u else get(d))
    elif op == 21:
        sh, mb, me = b, (w >> 6) & 31, (w >> 1) & 31
        if (sh, mb, me) == (0, 0, 31):
            put(a, get(d))
        elif mb <= me:
            mask = (0xFFFFFFFF >> mb) & (0xFFFFFFFF << (31 - me))
            put(a, _computed(get(d), lambda v: ((v << sh) | ((v & 0xFFFFFFFF) >> (32 - sh))) & mask))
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
            store(indexed_ea(), 16, _NONE)
    elif op == 31:
        xo = (w >> 1) & 0x3FF
        if xo == 467:    # mtspr : seul CTR compte, pour les appels indirects
            if (w >> 11) & 0x3FF == 0x120:
                put("ctr", get(d))
        elif xo in _X_STORES:
            ea = indexed_ea()
            store(ea, _X_STORES[xo], get(d) if xo in (149, 151, 181, 183) else _NONE)
            if xo in _X_UPDATES:
                put(a, ea)
        elif xo in _X_LOADS:
            ea = indexed_ea()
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
                put(d, _add(get(b), _UNKNOWN) if any(v[0] in ("d", "u") for v in get(b)) else _NONE)
        elif xo in _X_WRITES_RA:
            st.pop(a, None)
        elif xo not in _X_WRITES_NONE:
            st.pop(d, None)


def default_entry(device=True):
    """État à l'entrée d'une fonction dont on ne sait rien : r3 = le périphérique (`device`, dans la bibliothèque D3D), r4
    retenu, les autres arguments des pointeurs quelconques."""
    state = {r: {("u", 0, False, ("r", r))} for r in range(4, 11)}
    state[3] = {("d", 0, False, 3)} if device else {("u", 0, False, ("r", 3))}
    state[4].add(("a4",))
    state[1] = {("sp", 0)}
    return state


def _meet(into, st):
    """Fusionne l'état `st` dans `into` (jonction de deux chemins) ; vrai si `into` a changé."""
    changed = False
    for key in into.keys() | st.keys():
        before, values = into.get(key), st.get(key)
        if before is None or values is None:    # connu d'un côté seulement : de l'autre c'est « n'importe quoi »
            known = before if values is None else values
            if isinstance(key, int) or key == "ctr":
                known = set(known)
                _join(known, _ANY_SET)
            if known != before:
                into[key] = frozenset(known)
                changed = True
        elif values is not before and not values <= before:
            merged = set(before)
            if _join(merged, values):
                into[key] = frozenset(merged)
                changed = True
    return changed


def analyse(words, base, calls_kept=(), entry=None, proven=frozenset(), constant=None, known=frozenset(), facts=None):
    """Flot de données d'une fonction : (accès, appels).

    accès = {(écriture, décalage, taille, indexé, origine, la valeur écrite est r4 à l'entrée)} ; l'origine d'un pointeur non
    établi comme périphérique est ("?", provenance). appels = {cible: {registre: {valeurs "d" et "u"}}}, `bl`, appels terminaux
    et `bctrl` dont la cible est une constante de `known`. Les provenances de `proven` sont le périphérique. `constant(adresse,
    taille)` rend le contenu d'une donnée en lecture seule, ou None. `facts` (dict) reçoit "origines" (provenances globales et
    retours lus), "rendu" (r3 aux retours), "terminaux" (cibles des appels terminaux), "ranges" {(adresses, valeur)} des mots
    rangés, "indirects" {adresse d'un appel indirect qui emporte le périphérique}, "passes" {(décalage, provenance) d'adresses
    non établies passées à un appel}, "constantes" {(adresse de l'instruction, décalage, valeur)} des mots constants rangés à un
    décalage connu du périphérique, "appels_sur" {(adresse de l'appel, cible)} qui reçoivent son début en r3, "arguments" {(adresse de l'appel,
    cible, registre, valeur "k" ou "d" non indexée)}.
    Les branches et les boucles sont suivies ; un `bctr` (table de saut) mène à tout code qu'aucun branchement n'atteint, et le
    code que rien n'atteint est analysé sans rien supposer. Un appel perd r0 et r3 à r12, sauf vers `calls_kept` (aides de
    sauvegarde des registres du prologue) ; r3 devient le retour de l'appelée.
    """
    found, calls, n = set(), {}, len(words)
    facts = {} if facts is None else facts
    for key in ("origines", "rendu", "terminaux", "ranges", "indirects", "passes", "constantes", "appels_sur", "arguments"):
        facts.setdefault(key, set())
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
    pc = base    # adresse de l'instruction en cours

    def pointer(origin):
        if origin is not None and origin[0] in ("g", "c"):
            facts["origines"].add(origin)
        return ("d" if origin in proven else "u", 0, False, origin)

    def load_word(ea, size):
        out = set()
        for v in ea:
            if v[0] == "k":
                at = v[1] & 0xFFFFFFFF
                if not v[2]:
                    word = constant(at, size) if constant else None
                    if word is not None:
                        out.add(("k", _s32(word), False))
                    elif size == 4:
                        out.add(pointer(("g", at)))
                elif size in (2, 4) and constant and constant(at, size) is not None:
                    out.add(("t", at, size))
            elif v[0] == "u" and size in (2, 4) and constant and constant(v[1] & 0xFFFFFFFF, size) is not None:
                out.add(("t", v[1] & 0xFFFFFFFF, size))    # adresse constante + index qu'on prenait pour un pointeur
            elif v[0] in ("d", "u") and size in (2, 4):
                parent = v[3] if not isinstance(v[3], tuple) or v[3][0] in ("g", "c", "r") else None
                out.add(pointer(("f", parent, None if v[2] else v[1])))
        return out

    def access(store, ea, size, source):
        for v in ea:
            if v[0] in ("d", "u"):
                origin = v[3] if v[0] == "d" else ("?", v[3])
                found.add((store, v[1] & ~15 if size == 16 else v[1], size, v[2], origin,
                           store and size == 4 and ("a4",) in source))

    def stored(ea, source):
        for v in source:
            if v[0] == "d":
                facts["ranges"].add((ea, v))
            elif v[0] == "k" and not v[2]:
                facts["constantes"].update((pc, at[1], v[1] & 0xFFFFFFFF) for at in ea if at[0] == "d" and not at[2])

    def call(target, st):
        args = calls.setdefault(target, {})
        if any(v[:3] == ("d", 0, False) for v in st.get(3, _NONE)):
            facts["appels_sur"].add((pc, target))
        for r in range(3, 11):
            for v in st.get(r, _NONE):
                if v[0] in ("d", "u"):
                    args.setdefault(r, set()).add(v)
                if v[0] in ("d", "k") and not v[2]:
                    facts["arguments"].add((pc, target, r, v))

    def carried(at, st):
        """Appel dont la cible n'est pas connue : le périphérique et les adresses qu'il emporte."""
        for r in range(3, 11):
            for v in st.get(r, _NONE):
                if v[0] == "d":
                    facts["indirects"].add(at)

    def passed(st):
        for r in range(3, 11):
            for v in st.get(r, _NONE):
                if v[0] == "u" and v[1] and not v[2]:
                    facts["passes"].add((v[1], v[3]))

    def targets(st):
        """(cibles connues de CTR, vrai s'il peut aussi viser ailleurs)."""
        values = st.get("ctr", _NONE)
        found = sorted(v[1] & 0xFFFFFFFF for v in values if v[0] == "k" and not v[2] and v[1] & 0xFFFFFFFF in known)
        return found, not values or len(found) != len(values)

    states = {0: {k: frozenset(v) for k, v in (default_entry() if entry is None else entry).items()}}
    table, todo, queued = {}, [0], {0}    # table : état aux `bctr` ; todo : blocs à refaire, le plus bas d'abord
    jumps = set()    # adresses des `bctr` : des appels terminaux s'ils n'ont mené nulle part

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
        elif _meet(old, st):
            push(block)

    def run():
        nonlocal pc
        while todo:
            block = heapq.heappop(todo)
            queued.discard(block)
            st = dict(states[block])
            for i in range(block, ends[block]):
                w, pc = words[i], base + 4 * i
                if not _is_branch(w):
                    _step(st, w, access, load_word, stored)
                    continue
                op, bo, indirect = w >> 26, (w >> 21) & 31, w >> 26 == 19
                always = op == 18 or bo & 0x14 == 0x14
                target = None if indirect else _branch(w, base + 4 * i)
                xo = (w >> 1) & 0x3FF
                if w & 1:    # appel
                    after = None
                    if target is not None:
                        if target not in calls_kept:
                            call(target, st)
                            passed(st)
                            after = pointer(("c", target))
                        else:
                            call(target, st)
                    else:
                        to, elsewhere = targets(st) if xo == 528 else ([], True)
                        for t in to:
                            call(t, st)
                        if elsewhere:
                            carried(base + 4 * i, st)
                            passed(st)
                        after = pointer(("c", to[0]) if len(to) == 1 and not elsewhere else ("i", base + 4 * i))
                    if target not in calls_kept:
                        for r in (0, *range(3, 13), "ctr"):
                            st.pop(r, None)
                        if after:
                            st[3] = frozenset({after})
                    flow(i + 1, st)
                    continue
                if indirect:
                    if xo == 16:
                        facts["rendu"].update(st.get(3, _NONE))
                    elif always:
                        to, _ = targets(st)
                        for t in to:
                            call(t, st)
                            facts["terminaux"].add(t)
                        if not to:
                            jumps.add(base + 4 * i)
                            for key, values in st.items():
                                _join(table.setdefault(key, set()), values)
                elif 0 <= (target - base) // 4 < n:
                    flow((target - base) // 4, st)
                else:
                    call(target, st)
                    passed(st)
                    facts["terminaux"].add(target)
                if not always:
                    flow(i + 1, st)
            if ends[block] < n and not _is_branch(words[ends[block] - 1]):
                flow(ends[block], st)

    run()
    if table:
        cases = [block for block in leaders if block not in states]
        for block in cases:
            flow(block, {k: frozenset(v) for k, v in table.items()})
        run()
        if not cases:    # aucun code de table : ces `bctr` sont des appels terminaux vers une cible inconnue
            for at in jumps:
                carried(at, {k: v for k, v in table.items()})
    for block in leaders:    # la liste croît : du plus haut au plus bas, chaque reste est analysé sans rien supposer
        if block not in states:
            flow(block, {1: frozenset({("sp", 0)})})
            run()
    return found, calls


def _entries(words_at, constant_at, size):
    """Décalages d'une table à `constant_at` : cases consécutives qui en ont la forme (alignées sur 4, sous 0x8000)."""
    out = []
    for k in range(_TABLE):
        value = words_at(constant_at + k * size, size)
        if value is None or value >= 0x8000 or value & 3:
            break
        out.append(value)
    return out


def scan(words_at, starts, end, helpers, layout, block=None, devices=frozenset(), constant=None):
    """{début: {"ecrit": {registres}, "lit": {registres}, "indexe": {registres écrits seulement par base + index},
    "appels": {cibles}, "r4": {décalages où r4 est écrit}, "recu": {registre d'entrée: {décalages}} des écritures EDRAM,
    "origines": {provenances non registre de ces écritures}, "possible": {registre EDRAM: {provenances}} écrits par un pointeur
    non établi, "decalage_inconnu": écrit dans le périphérique à un décalage qu'on ne sait pas, "indirects": {appels indirects qui
    emportent le périphérique}, "fuites": {décalages des adresses de registres rangées en mémoire}}}.

    `words_at(début, fin)` rend les mots d'instruction d'une fonction ; `starts` trié ; `end(début)` sa borne haute ;
    `constant(adresse, taille)` la donnée en lecture seule. `block(adresse)` : la bibliothèque D3D, où r3 est le périphérique
    faute de mieux ; `devices` : les fonctions dont r3 l'est à coup sûr (rôles D3D établis). Le périphérique est suivi dans
    la fonction appelée (r3 à r10), hors de la bibliothèque seulement s'il est sûr. Sont sûrs aussi : une globale ou un retour
    de fonction qui le reçoivent, ou qu'un appel à un de ces rôles prend pour périphérique.
    """
    regs = register_offsets(layout)
    first, last = min(regs, default=0), max(regs, default=-1)    # analyse sans `layout` : aucun registre à chercher
    edram = {off: name for off, (_, name, _) in regs.items() if name in EDRAM_REGISTERS}
    unknown_below = layout.get("fetch_constants", 1152)    # un index dont la partie constante ne dit pas ce qu'il vise
    known = frozenset(starts)
    bounds = {}
    for i, start in enumerate(starts):
        stop = end(start)
        bounds[start] = min(stop, starts[i + 1]) if i + 1 < len(starts) else stop
    inside = (lambda a: True) if block is None else block
    entries, results, sure, local, readers, callers_of = {}, {}, {}, {}, {}, {}
    proven = set()    # provenances qui sont le périphérique partout : globales et retours
    todo = list(reversed(starts))
    pending = set(todo)

    def again(start):
        if start in known and start not in pending:
            todo.append(start)
            pending.add(start)

    def prove(origin, start):
        """`origin`, vue dans la fonction `start`, est le périphérique."""
        if origin is None or origin[0] == "i":
            return
        if origin[0] == "r":
            receive(start, origin[1], {(0, False)}, True)
        elif origin[0] in ("g", "c"):
            if origin not in proven:
                proven.add(origin)
                for a in readers.get(origin, ()):
                    again(a)
        elif origin not in local.setdefault(start, set()):
            local[start].add(origin)
            again(start)

    def receive(target, r, values, certain):
        new = entries.get(target) or default_entry(inside(target) or target in devices)
        changed = _join(new.setdefault(r, set()), {("d", off, indexed, r) for off, indexed in values})
        entries[target] = new
        if certain and r not in sure.setdefault(target, set()):
            sure[target].add(r)
            changed = True
        if changed:
            again(target)

    def certain(origin, start):
        return isinstance(origin, tuple) or origin in sure.get(start, ()) or (origin == 3 and start in devices)

    while todo:
        start = todo.pop()
        pending.discard(start)
        entry = entries.get(start) or default_entry(inside(start) or start in devices)
        words = words_at(start, bounds[start])
        facts = {}
        found, calls = analyse(words, start, helpers, entry, proven | local.get(start, set()), constant, known, facts)
        f = results.setdefault(start, {"acces": set(), "appels": set()})
        f["acces"] |= found
        f["appels"] |= set(calls) - set(helpers)
        f["indirects"], f["rendu"], f["terminaux"] = facts["indirects"], facts["rendu"], facts["terminaux"]
        f["passes"], f["ranges"] = facts["passes"], facts["ranges"]
        for origin in facts["origines"]:
            readers.setdefault(origin, set()).add(start)
        for target, args in calls.items():
            if target in helpers or target not in known:
                continue
            if target in devices:
                for v in args.get(3, ()):
                    if v[0] == "u" and not v[1] and not v[2]:
                        prove(v[3], start)
            if target == start:
                continue
            for r, values in args.items():
                for v in values:
                    if v[0] == "d":
                        strong = certain(v[3], start)
                        if strong or (inside(start) and inside(target)):
                            receive(target, r, {(v[1], v[2])}, strong)
        for ea, v in facts["ranges"]:    # le périphérique rangé dans une globale : elle le donne partout
            if not v[1] and not v[2] and certain(v[3], start):
                for x in ea:
                    if x[0] == "k" and not x[2] and (not constant or constant(x[1] & 0xFFFFFFFF, 4) is None):
                        prove(("g", x[1] & 0xFFFFFFFF), start)
        if any(v[0] == "d" and not v[1] and not v[2] and certain(v[3], start) for v in facts["rendu"]) \
                or any(("c", t) in proven for t in facts["terminaux"]):
            prove(("c", start), start)
        for t in facts["terminaux"]:
            if ("c", start) not in proven:
                callers_of.setdefault(t, set()).add(start)
        if ("c", start) in proven:
            for a in callers_of.pop(start, ()):
                again(a)

    out = {}
    for start, f in results.items():
        written, read, exact, r4, via, origins, possible = set(), set(), set(), set(), set(), set(), {}
        unknown = False
        for store, off, size, indexed, origin, is_r4 in f["acces"]:
            unsure = isinstance(origin, tuple) and origin[0] == "?"
            if is_r4 and not indexed and not unsure:
                r4.add(off)
            spots = range(off & ~3, off + size, 4)
            if isinstance(indexed, tuple):    # décalage lu dans une table : toutes ses cases
                spots = [off + x for x in _entries(constant, *indexed)] if constant else []
                if store and not unsure and not spots:
                    unknown = True
            elif store and indexed == LOADED and size == 4 and not unsure and off < unknown_below:
                unknown = True
            for o in spots:
                if o not in regs:
                    continue
                name = regs[o][1]
                if unsure:
                    if store and name in EDRAM_REGISTERS:
                        possible.setdefault(name, set()).add(origin[1])
                    continue
                (written if store else read).add(name)
                if store and not indexed:
                    exact.add(name)
                if store and name in EDRAM_REGISTERS:
                    (via if isinstance(origin, int) else origins).add(origin)
        for off, origin in f["passes"]:    # adresse d'un registre donnée à une fonction par un pointeur non établi
            if off in edram:
                possible.setdefault(edram[off], set()).add(("passe", origin))
        leaks = {v[1] for ea, v in f["ranges"] if first <= v[1] <= last and not v[2]
                 and any(x[0] != "sp" for x in ea)}
        entry = entries.get(start) or {}
        received = {r: {v[1] for v in entry.get(r, ()) if v[0] == "d"} or {0} for r in via}
        out[start] = {"ecrit": written, "lit": read, "indexe": written - exact, "appels": f["appels"], "r4": r4, "recu": received,
                      "origines": origins, "possible": {k: v for k, v in possible.items() if k not in written},
                      "decalage_inconnu": unknown, "indirects": f["indirects"], "fuites": leaks}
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


def read_only(image, base, sections):
    """`constant(adresse, taille)` : la donnée des sections en lecture seule (.rdata) d'une image chargée à `base`."""
    spans = [(va, va + size) for name, va, size, _ in sections if name == ".rdata"]

    def constant(at, size):
        if size not in (1, 2, 4) or not any(lo <= at <= hi - size for lo, hi in spans):
            return None
        return int.from_bytes(image[at - base:at - base + size], "big")
    return constant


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


def edram_maybe(scanned):
    """Fonctions qui écrivent peut-être un registre EDRAM, par un pointeur non établi : {début: {registre: {provenances}}}."""
    return {a: f["possible"] for a, f in scanned.items() if f["possible"]}


def edram_report(title, scanned, names, users):
    """Index lisible (Markdown) des fonctions EDRAM : ce qu'elles écrivent et lisent, qui les appelle, comment elles reçoivent
    le périphérique ; puis les écritures possibles et ce que la recherche ne tranche pas."""
    maybe = edram_maybe(scanned)
    who = callers(scanned, set(users) | set(maybe))
    label = lambda a: names.get(a) or f"sub_{a:08X}"

    def short(regs, indexed=()):
        return " ".join(r + ("[i]" if r in indexed else "") for r in EDRAM_REGISTERS if r in regs) or "-"

    def origin(o):
        if o is None:
            return "origine inconnue"
        kind = o[0]
        if kind == "passe":
            return "adresse passée à un appel, " + origin(o[1])
        if kind == "g":
            return f"globale 0x{o[1]:08X}"
        if kind == "c":
            return f"retour de {label(o[1])}"
        if kind == "i":
            return f"retour de l'appel indirect 0x{o[1]:08X}"
        if kind == "r":
            return f"r{o[1]} à l'entrée"
        of = "" if o[1] is None else " de " + (f"r{o[1]}" if isinstance(o[1], int) else origin(o[1]))
        return ("case indexée" if o[2] is None else f"champ +0x{o[2] & 0xFFFFFFFF:X}") + of

    def shown(a):
        froms = who[a]
        text = ", ".join(label(c) for c in froms[:6]) + (f" (+{len(froms) - 6})" if len(froms) > 6 else "")
        return text or "(aucun appel direct)"

    lines = [f"# Fonctions de {title} qui écrivent les registres EDRAM du périphérique", "",
             "Flot de données sur les branches, les boucles, la pile, les appels (indirects à cible constante compris), les "
             "globales et les retours de fonction qui portent le périphérique, les tables de décalages de .rdata. `[i]` : écrit "
             "à « base + index », le registre nommé est la base.", "",
             "Toute écriture à un de ces décalages, constant dans la fonction, est dans l'un des deux tableaux, d'où que vienne "
             "le pointeur (pile et adresses fixes exclues). Les limites sont en dernier. Les registres posés "
             "directement dans le tampon de commandes (PM4) ne passent pas par le périphérique et ne sont pas cherchés.", "",
             "## Périphérique établi ou présumé (r3 dans la bibliothèque D3D)", "",
             "| fonction | adresse | écrit | lit | appelée par | périphérique |", "|---|---|---|---|---|---|"]
    for a in sorted(users):
        written, read = users[a]
        got = [f"r{r}" + "".join(f"+0x{o:X}" for o in sorted(offsets - {0}))
               for r, offsets in sorted(scanned[a]["recu"].items())]
        got += sorted(origin(o) for o in scanned[a]["origines"])
        lines.append(f"| {label(a)} | `{a:08X}` | {short(written, scanned[a]['indexe'])} | {short(read)} "
                     f"| {shown(a)} | {', '.join(got)} |")
    lines += ["", "## Écritures possibles : le pointeur n'est pas établi comme périphérique", "",
              "Même décalage qu'un registre EDRAM ; souvent un autre objet. À lire avant de conclure qu'aucune autre fonction "
              "n'écrit un registre.", "", "| fonction | adresse | écrirait | pointeur | appelée par |", "|---|---|---|---|---|"]
    for a in sorted(maybe):
        froms = sorted({origin(o) for found in maybe[a].values() for o in found})
        lines.append(f"| {label(a)} | `{a:08X}` | {short(maybe[a])} "
                     f"| {', '.join(froms[:3])}{f' (+{len(froms) - 3})' if len(froms) > 3 else ''} | {shown(a)} |")
    lines += ["", "## Ce que la recherche ne tranche pas (une absence des deux tableaux ne le couvre pas)", ""]
    indirect = sum(bool(f["indirects"]) for f in scanned.values())
    lines += [f"- {indirect} fonctions passent le périphérique à un appel indirect à cible inconnue : la cible, si elle écrit à "
              "un décalage constant, est dans le second tableau ; à un décalage calculé, elle peut manquer.",
              "- Un pointeur à l'intérieur du périphérique reçu sans provenance suivie (adresse = périphérique + k, puis écriture "
              "à décalage - k) n'est pas reconnu."]
    for text, found in (
            ("Écrivent dans le périphérique à un décalage lu en mémoire, sans table lisible",
             [a for a, f in scanned.items() if f["decalage_inconnu"]]),
            ("Rangent en mémoire l'adresse d'un registre (relue ailleurs, elle n'est plus suivie)",
             [a for a, f in scanned.items() if f["fuites"]])):
        lines.append(f"- {text} : " + (" ".join(f"`{a:08X}`" for a in sorted(found)) or "aucune"))
    return "\n".join(lines) + "\n"
