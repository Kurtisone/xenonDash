"""Ce que xd_ghidra.py sait du D3DDevice d'un jeu, sans Ghidra : champs du périphérique, prototypes des rôles D3D et
fonctions qui touchent aux registres EDRAM.

Rien n'est par jeu : la disposition vient de l'analyse d3d_match de la construction (analysis.json), les noms de registres de
register_table.inc, les groupes de registres de xenos_decode.h, les registres d'appel de games/_generic/native/front.cpp.
"""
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
        for k in range(count):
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


# ---- balayage du code : accès au périphérique par r3 et ses copies ----

_D_LOADS = {32, 33, 34, 35, 40, 41, 42, 43}
_D_STORES = {36: 4, 37: 4, 38: 1, 39: 1, 44: 2, 45: 2, 52: 4, 53: 4, 54: 8, 55: 8}
_X_WRITES_RA = {24, 26, 27, 28, 58, 60, 124, 284, 316, 412, 444, 476, 536, 539, 792, 794, 824, 826, 827, 922, 954, 986}
_X_WRITES_NONE = {0, 4, 32, 68, 149, 150, 151, 181, 183, 214, 215, 246, 247, 278, 407, 439, 467, 598, 662, 663, 695, 727, 759,
                  854, 982, 1014}


def accesses(words, base, calls_kept=()):
    """Accès mémoire par r3 d'une fonction : [(écriture, décalage, taille, r4 d'origine écrit)].

    Balayage en ligne droite (les branches ne sont pas suivies) : on garde quels registres valent « r3 + constante » à travers
    `mr` et `addi` ; un appel perd r0 et r3 à r12, sauf vers `calls_kept` (aides de sauvegarde des registres du prologue).
    """
    dev, arg4, out = {3: 0}, {4}, []
    for i, w in enumerate(words):
        op, d, a, b = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        imm = (w & 0xFFFF) - ((w & 0x8000) << 1)
        written = None
        if op == 18 or (op == 19 and ((w >> 1) & 0x3FF) in (16, 528)):
            if w & 1:
                target = None
                if op == 18:
                    li = (w & 0x03FFFFFC) - ((w & 0x02000000) << 1)
                    target = li if w & 2 else base + 4 * i + li
                if target not in calls_kept:
                    for r in (0, *range(3, 13)):
                        dev.pop(r, None)
                        arg4.discard(r)
            continue
        if op in _D_STORES or op in (58, 62):
            size = _D_STORES.get(op, 8)
            disp = (imm & ~3) if op in (58, 62) else imm
            store = op != 58
            if a in dev:
                out.append((store, dev[a] + disp, size, store and d in arg4 and size == 4))
            if op == 58:
                written = d
            elif op in (37, 39, 45, 53, 55) and a in dev:
                dev[a] += disp
        elif op in _D_LOADS:
            if a in dev:
                out.append((False, dev[a] + imm, 4, False))
            written = d
        elif op == 46:
            for r in range(d, 32):
                dev.pop(r, None)
                arg4.discard(r)
        elif op == 14 and a in dev:
            dev[d] = dev[a] + imm
            arg4.discard(d)
        elif op in (7, 8, 12, 13, 14, 15):
            written = d
        elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 30):
            if not (op == 24 and d == a and not w & 0xFFFF):    # nop
                written = a
        elif op == 31:
            xo = (w >> 1) & 0x3FF
            if xo == 444 and d == b:    # mr a, d
                src_dev, src_arg = dev.get(d), d in arg4
                dev.pop(a, None)
                arg4.discard(a)
                if src_dev is not None:
                    dev[a] = src_dev
                if src_arg:
                    arg4.add(a)
            elif xo in _X_WRITES_RA:
                written = a
            elif xo not in _X_WRITES_NONE:
                written = d
        if written is not None:
            dev.pop(written, None)
            arg4.discard(written)
    return out


def scan(words_at, starts, end, helpers, layout):
    """{début: {"ecrit": {registres}, "lit": {registres}, "appels": {cibles bl}, "r4": {décalages où r4 est écrit}}}.

    `words_at(début, fin)` rend les mots d'instruction d'une fonction ; `starts` trié ; `end(début)` sa borne haute.
    """
    regs = register_offsets(layout)
    out = {}
    for i, start in enumerate(starts):
        stop = end(start)
        if i + 1 < len(starts):
            stop = min(stop, starts[i + 1])
        words = words_at(start, stop)
        f = {"ecrit": set(), "lit": set(), "appels": set(), "r4": set()}
        for k, w in enumerate(words):
            if w >> 26 == 18 and w & 1:
                li = (w & 0x03FFFFFC) - ((w & 0x02000000) << 1)
                f["appels"].add(li if w & 2 else start + 4 * k + li)
        for store, off, size, is_r4 in accesses(words, start, helpers):
            if is_r4:
                f["r4"].add(off)
            for o in range(off & ~3, off + size, 4):
                if o in regs:
                    f["ecrit" if store else "lit"].add(regs[o][1])
        out[start] = f
    return out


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


def split_by_d3d(users, roles, margin=0x10000):
    """(dans le bloc D3D, hors du bloc) : la bibliothèque est liée d'un seul tenant autour des rôles reconnus ; ailleurs, un
    accès par r3 à ces décalages vise presque toujours un autre objet. Sans rôle reconnu, rien n'est écarté."""
    at = [a for r, a in roles.items() if r in PROTOTYPES or r in DEVICE_ONLY_ROLES]
    if not at:
        return users, {}
    inside = {a: u for a, u in users.items() if min(at) - margin <= a <= max(at) + margin}
    return inside, {a: u for a, u in users.items() if a not in inside}


def edram_report(title, scanned, names, users, outside=()):
    """Index lisible (Markdown) des fonctions EDRAM : ce qu'elles écrivent, ce qu'elles lisent, qui les appelle."""
    who = callers(scanned, users)
    label = lambda a: names.get(a) or f"sub_{a:08X}"
    short = lambda regs: " ".join(r for r in EDRAM_REGISTERS if r in regs) or "-"
    lines = [f"# Fonctions de {title} qui écrivent les registres EDRAM du périphérique", "",
             "Balayage en ligne droite des accès par r3 : une écriture faite par un pointeur calculé autrement n'y est pas.", "",
             "| fonction | adresse | écrit | lit | appelée par |", "|---|---|---|---|---|"]
    for a in sorted(users):
        written, read = users[a]
        froms = who[a]
        shown = ", ".join(label(c) for c in froms[:6]) + (f" (+{len(froms) - 6})" if len(froms) > 6 else "")
        lines.append(f"| {label(a)} | `{a:08X}` | {short(written)} | {short(read)} | {shown or '(aucun appel direct)'} |")
    if outside:
        lines += ["", "Écartées, loin du bloc D3D (leur r3 est sans doute un autre objet) : "
                  + " ".join(f"`{a:08X}`" for a in sorted(outside))]
    return "\n".join(lines) + "\n"
