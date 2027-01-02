"""Classes C++ enregistrées auprès de XUI, retrouvées dans l'image d'un module ou d'un jeu, sans Ghidra.

Rien n'est par module : un enregistrement est un appel dont r3 pointe sur une structure de la pile qui porte un nom en UTF-16
(+4), la classe de base (+8) et trois méthodes dans le code (+16 ObjectProc, +20 CreateInstance, +24 DestroyInstance) ; les
propriétés sont en +28 (table ou fonction qui la rend) et leur nombre en +32. Ces décalages sont ceux lus dans
`XuiRegisterClass` (dash.xex 13604, sub_921BC448). Un XDK plus ancien (Crackdown) n'a pas le champ en +12 : méthodes en +12,
+16 et +20, propriétés en +24, nombre en +28. Le constructeur donne la vtable, l'allocation la taille de l'objet, la table
de propriétés le nom et le décalage des membres.
"""
import re

import xd_device
from xd_image import value as _value, walk as _walk

_CHILD = re.compile(r"[A-Za-z_][A-Za-z0-9_]{1,63}")
_COUNT_AT = 1 << 24             # case de pile fictive où la fonction des propriétés range leur nombre
_PROP = 48                      # taille d'une entrée de la table de propriétés
# ObjectProc qui renvoie le message à la première méthode virtuelle de l'objet (pvThis en r5)
_DISPATCH = (0x81650000, 0x7CA32B78, 0x816B0000, 0x7D6903A6, 0x4E800420)
DISPATCH_NAME = "Xui_DispatchObjectProc"
_MR_R3_R5 = 0x7CA32B78
# Méthode virtuelle qui ne fait qu'en appeler une autre du même objet : lwz r11,0(r3) ; lwz r11,N(r11) ; mtctr r11 ; bctr
_FORWARD = (0x81630000, 0x816B0000, 0x7D6903A6, 0x4E800420)


def registrations(img, candidates):
    """[{name, base, site, object_proc, create, destroy, props, count}] des enregistrements faits par les fonctions
    `candidates` (celles qui citent une chaîne large suffisent)."""
    out = {}
    for start in sorted(candidates):
        def on_call(pc, target, state, start=start):
            for v in state.get(3, ()):
                if v[0] != "sp":
                    continue
                slot = {off: state.get(("s", v[1] + off), frozenset()) for off in range(4, 36, 4)}
                name = img.wide(_value(slot[4]))
                if not name:
                    continue
                # Deux formats : le XDK récent a un champ de plus en +12 (méthodes en +16), l'ancien les met en +12
                for at in (16, 12):
                    methods = [_value(slot[at + off]) for off in (0, 4, 8)]
                    if all(map(img.is_code, methods)) and not img.is_code(_value(slot[at + 12])):
                        out[(name, methods[1])] = {
                            "name": name, "base": img.wide(_value(slot[8])), "site": start, "register": target,
                            "object_proc": methods[0], "create": methods[1], "destroy": methods[2],
                            "props": slot[at + 12], "count": _value(slot[at + 16])}
                        break
        _walk(img, start, {1: frozenset({("sp", 0)})}, on_call)
    return [out[k] for k in sorted(out)]


def properties(img, reg):
    """(adresse de la table, fonction qui la rend ou None, [(indice, nom, décalage dans l'objet, type)]) d'une classe."""
    table, getter, count, stores = None, None, reg["count"], {}
    for v in reg["props"]:
        if v[0] == "ret":
            getter = v[1]
    if getter is not None and getter in img.known:
        def on_store(ea, source):
            value = _value(source)
            for at in ea:
                if at == ("sp", _COUNT_AT):
                    stores["count"] = value
                elif at[0] == "k" and not at[2]:
                    stores[at[1] & 0xFFFFFFFF] = value or 0
        state = {1: frozenset({("sp", 0)}), 3: frozenset({("sp", _COUNT_AT)})}
        table = _value(_walk(img, getter, state, on_store=on_store).get(3))
        count = stores.get("count", count)
    elif getter is None:
        table = _value(reg["props"])
    if table is None or not count or count > 256:
        return table, getter, []
    out = []
    for i in range(count):
        at = table + i * _PROP
        read = lambda off: stores[at + off] if at + off in stores else img.word(at + off)
        name = img.wide(read(16))
        if name:
            out.append((i, name, read(8), read(20)))
    return table, getter, out


def _allocation(img, create):
    """(taille, fonction d'allocation) : le premier appel précédé de `li r3, N`."""
    size = None
    for i, w in enumerate(img.words(create)):
        if w >> 16 == 0x3860:
            size = w & 0xFFFF
        elif w >> 26 == 18 and w & 1:
            target = xd_device._branch(w, create + 4 * i)
            if target in img.helpers:
                continue
            if size is not None and 4 <= size < 0x8000:
                return size, target
            return None, None
    return None, None


def _is_vtable(img, at):
    return img.constant(at, 4) is not None and img.word(at) in img.known


def _vtable(img, start, entry, proven, depth, seen):
    """(vtable, fonction qui la pose) de l'objet que `start` construit : sa propre écriture en +0, sinon celle de la dernière
    fonction appelée sur l'objet qui en fait une."""
    if start not in img.known or start in seen or depth > 6:
        return None
    seen.add(start)
    facts = {}
    xd_device.analyse(img.words(start), start, calls_kept=img.helpers, entry=entry, proven=proven, constant=img.constant,
                      facts=facts)
    own = [(pc, value) for pc, off, value in facts["constantes"] if not off and _is_vtable(img, value)]
    if own:
        return max(own)[1], start
    for _, target in sorted(facts["appels_sur"], reverse=True):
        found = _vtable(img, target, xd_device.default_entry(), frozenset(), depth + 1, seen)
        if found:
            return found
    return None


def construction(img, create):
    """(taille de l'objet, vtable, constructeur) d'après CreateInstance ; None pour ce qui n'est pas trouvé."""
    size, alloc = _allocation(img, create)
    if alloc is None:
        return size, None, None
    entry, proven = {1: frozenset({("sp", 0)})}, frozenset({("c", alloc)})
    found = _vtable(img, create, entry, proven, 0, set())
    if found:
        return size, found[0], found[1] if found[1] != create else None
    # Sans vtable (contrôles du framework XUI) : le constructeur est la première fonction appelée sur l'objet.
    facts = {}
    xd_device.analyse(img.words(create), create, calls_kept=img.helpers, entry=entry, proven=proven, constant=img.constant,
                      facts=facts)
    calls = sorted(facts["appels_sur"])
    return size, None, calls[0][1] if calls and calls[0][1] in img.known else None


_HOBJ = "hObj"


def handle_offset(img, create):
    """Décalage du membre où CreateInstance(hObj, ppvObj) range son hObj, ou None."""
    _, alloc = _allocation(img, create)
    if alloc is None:
        return None
    entry = {1: frozenset({("sp", 0)}), 3: frozenset({("d", 0, False, _HOBJ)})}
    made = {("c", alloc)}
    facts = {}
    words = img.words(create)
    made |= {("c", xd_device._branch(w, create + 4 * i)) for i, w in enumerate(words) if w >> 26 == 18 and w & 1}
    xd_device.analyse(words, create, calls_kept=img.helpers, entry=entry, proven=frozenset(made), constant=img.constant,
                      facts=facts)
    found = {at[1] for ea, v in facts["ranges"] if v[3] == _HOBJ and not v[1] and not v[2]
             for at in ea if at[0] == "d" and at[3] != _HOBJ and not at[2]}
    return found.pop() if len(found) == 1 else None


def call_sites(img):
    """{fonction appelée: {(adresse du branchement, fonction appelante)}}, `bl` et sauts hors de la fonction."""
    out = {}
    for start in img.starts:
        end = img.end[start]
        for i, w in enumerate(img.words(start)):
            if w >> 26 == 18:
                target = xd_device._branch(w, start + 4 * i)
                if w & 1 or not start <= target < end:
                    out.setdefault(target, set()).add((start + 4 * i, start))
    return out


def own_functions(img, methods, sites, taken):
    """Méthodes non virtuelles d'une classe : les fonctions qui reçoivent `this` en r3 à chacun de leurs appels et ne sont
    appelées que par ses méthodes (de proche en proche). `taken` = fonctions déjà attribuées."""
    members, passed, todo = set(methods), {}, sorted(methods)
    while todo:
        start = todo.pop()
        entry = {1: frozenset({("sp", 0)}), 3: frozenset({("d", 0, False, "this")})}
        facts = {}
        xd_device.analyse(img.words(start), start, calls_kept=img.helpers, entry=entry, proven=frozenset({"this"}),
                          constant=img.constant, facts=facts)
        for pc, target in facts["appels_sur"]:
            passed.setdefault(target, set()).add(pc)
        if todo:
            continue
        for target, at in passed.items():
            if (target not in members and target not in taken and target in img.known and target not in img.helpers
                    and all(caller in members and pc in at for pc, caller in sites.get(target, ()))):
                members.add(target)
                todo.append(target)
    return members - set(methods)


def children(img, methods, size):
    """{décalage: identifiant} des membres remplis par (…, L"identifiant", this+décalage) dans les méthodes d'une classe :
    la forme de XuiElementGetChildById."""
    out = {}
    for start in methods:
        entry = {1: frozenset({("sp", 0)}), 3: frozenset({("d", 0, False, "this")})}
        facts = {}
        xd_device.analyse(img.words(start), start, calls_kept=img.helpers, entry=entry, proven=frozenset({"this"}),
                          constant=img.constant, facts=facts)
        args = {}
        for pc, _, r, v in facts["arguments"]:
            args.setdefault((pc, r), set()).add(v)
        for (pc, r), values in args.items():
            text = img.wide(_value(args.get((pc, r - 1))))
            if not text or not _CHILD.fullmatch(text) or len(values) != 1:
                continue
            v = next(iter(values))
            if v[0] == "d" and v[3] == "this" and 0 < v[1] <= size - 4:
                out.setdefault(v[1], set()).add(text)
    return {off: next(iter(names)) for off, names in out.items() if len(names) == 1}


def message_slot(img, slots):
    """Rang de la méthode qui traite les messages : ObjectProc appelle la 0, qui relaie souvent vers la 1."""
    at, seen = 0, set()
    while at < len(slots) and at not in seen:
        seen.add(at)
        w = img.words_at(slots[at], slots[at] + 16)
        if len(w) < 4 or (w[0], w[1] & 0xFFFF0000, w[2], w[3]) != _FORWARD:
            return at
        at = (w[1] & 0xFFFF) // 4
    return None


def forwarded(img, proc):
    """La fonction à qui un ObjectProc(hObj, message, this) passe la main par `mr r3,r5 ; b f`, sinon None."""
    w = img.words_at(proc, proc + 8)
    if len(w) == 2 and w[0] == _MR_R3_R5 and w[1] >> 26 == 18 and not w[1] & 3:
        return xd_device._branch(w[1], proc + 4)
    return None


def message_cases(img, start):
    """[(identifiant du message, adresse de l'appel, fonction appelée)] d'un MsgProc(this, message) : la comparaison du mot
    +4 du message avec une constante, puis le premier `bl` du cas."""
    words = img.words(start)
    message, ident, const, out = {4}, set(), {}, []

    def first_call(i):
        for k in range(i, min(i + 16, len(words))):
            w = words[k]
            if w >> 26 == 18 and w & 1:
                return start + 4 * k, xd_device._branch(w, start + 4 * k)
            if xd_device._is_branch(w) or w >> 26 in (10, 11) or (w >> 26 == 31 and (w >> 1) & 0x3FF in (0, 32)):
                return None
        return None
    case = None
    for i, w in enumerate(words):
        op, d, a, b = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if op == 31 and (w >> 1) & 0x3FF == 444 and d == b:    # mr a, d
            (message.add if d in message else message.discard)(a)
            (ident.add if d in ident else ident.discard)(a)
        elif op == 32 and a in message and w & 0xFFFF == 4:
            ident.add(d)
        elif op == 15 and not a:
            const[d] = (w & 0xFFFF) << 16
        elif op == 24 and d in const:
            const[a] = const[d] | w & 0xFFFF
        elif op in (10, 11) and a in ident:
            case = w & 0xFFFF
        elif op == 31 and (w >> 1) & 0x3FF in (0, 32) and a in ident and b in const:
            case = const[b]
        elif op == 16 and case is not None:
            # BO : 4 = « saute si différent » (le cas suit), 12 = « saute si égal » (le cas est à la cible)
            if (d & 0x1E) in (4, 12) and (a & 3) == 2:
                at = i + 1 if d & 0x1E == 4 else (xd_device._branch(w, start + 4 * i) - start) // 4
                found = 0 <= at < len(words) and first_call(at)
                if found:
                    out.append((case, *found))
            case = None
    return out


def handlers(img, classes, sites):
    """{fonction: (identifiant, classe)} des gestionnaires de messages : appelés sur l'objet par un MsgProc, et par lui seul."""
    owners = {}
    for c in classes:
        if c["proc"] is not None:
            owners.setdefault(c["proc"], []).append(c)
    out = {}
    for proc, found in owners.items():
        if len(found) != 1 or proc not in img.known:
            continue
        facts = {}
        xd_device.analyse(img.words(proc), proc, calls_kept=img.helpers, constant=img.constant, facts=facts)
        cases = {}
        for ident, pc, target in message_cases(img, proc):
            if (pc, target) in facts["appels_sur"] and target in img.known and {c for _, c in sites[target]} == {proc}:
                cases.setdefault(target, set()).add(ident)
        for target, idents in cases.items():
            out[target] = (sorted(idents), found[0])
    return out


def identifier(name):
    return re.sub(r"\W", "_", name)


def recover(img, refs):
    """[classe] : enregistrement, propriétés, taille, vtable et ses méthodes ; les bases avant les dérivées.
    `refs` = xd_image.code_references."""
    candidates = {start for _, start, at in refs if img.wide(at)}
    classes = registrations(img, candidates)
    for c in classes:
        c["table"], c["getter"], c["properties"] = properties(img, c)
        c["size"], c["vtable"], c["ctor"] = construction(img, c["create"])
        c["dispatch"] = img.words_at(c["object_proc"], c["object_proc"] + 20) == _DISPATCH
    # Une vtable finit au premier mot qui n'est pas une fonction, ou à l'adresse suivante que le code cite (une autre table).
    bounds = sorted({c["vtable"] for c in classes if c["vtable"]} | {at for _, _, at in refs})
    for c in classes:
        slots, at = [], c["vtable"]
        stop = next((b for b in bounds if at and b > at), None)
        while at and (stop is None or at < stop) and img.word(at) in img.known and len(slots) < 512:
            slots.append(img.word(at))
            at += 4
        c["slots"] = slots
        c["msgproc"] = message_slot(img, slots) if c["dispatch"] and slots else None
        c["proc"] = slots[c["msgproc"]] if c["msgproc"] is not None else forwarded(img, c["object_proc"])
    by_name = {}
    for c in classes:
        by_name.setdefault(c["name"], c)

    def lineage(c):
        chain = []
        while c and c["name"] not in chain:
            chain.append(c["name"])
            c = by_name.get(c["base"])
        return chain
    for c in classes:
        c["lineage"] = lineage(c)
        c["handlers"] = []
    sites = call_sites(img)
    for target, (idents, c) in sorted(handlers(img, classes, sites).items()):
        c["handlers"].append((idents, target))
    owners = {}
    for c in classes:
        c["methods"] = {a for a in (*c["slots"], c["proc"], c["ctor"], *(a for _, a in c["handlers"])) if a in img.known}
        for a in c["methods"]:
            owners.setdefault(a, []).append(c)
    for c in classes:
        # Une méthode partagée ne dit les membres que de l'ancêtre commun de ceux qui la portent
        mine = [a for a in c.pop("methods") if all(c["name"] in o["lineage"] for o in owners[a])]
        c["own"] = sorted(own_functions(img, mine, sites, owners))
        c["children"] = children(img, sorted({*mine, *c["own"]}), c["size"] or 0)
        c["handle"] = handle_offset(img, c["create"]) if c["create"] in img.known else None
    return sorted(classes, key=lambda c: (len(c["lineage"]), c["name"], c["create"]))


def names(classes):
    """({adresse de fonction: (nom, commentaire)}, {adresse de donnée: nom}). Une fonction que plusieurs classes se partagent
    garde un nom seulement si elle vient d'une même lignée (la classe la plus haute la nomme) ; sinon commentaire seul."""
    uses = {}      # adresse -> [(rôle, classe)]
    for c in classes:
        for role, addr in (("Register", c["site"]), ("ObjectProc", c["object_proc"]), ("CreateInstance", c["create"]),
                           ("DestroyInstance", c["destroy"]), ("GetPropDefs", c["getter"]), ("ctor", c["ctor"])):
            if addr is not None:
                uses.setdefault(addr, []).append((role, c))
        if c["msgproc"] is None and c["proc"] is not None:
            uses.setdefault(c["proc"], []).append(("MsgProc", c))
        for i, addr in enumerate(c["slots"]):
            uses.setdefault(addr, []).append(("MsgProc" if i == c["msgproc"] else f"vf{i}", c))
    functions = {}
    for addr, found in uses.items():
        roles = {role for role, _ in found}
        owners = {c["name"] for _, c in found}
        top = min((c for _, c in found), key=lambda c: len(c["lineage"]))
        one = len(roles) == 1 and all(top["name"] in c["lineage"] for _, c in found)
        role = next(iter(roles)) if one else None
        if not role and roles == {"ObjectProc"} and all(c["dispatch"] for _, c in found):
            functions[addr] = (DISPATCH_NAME, "XUI : renvoie le message à la méthode virtuelle 0 (MsgProc) de l'objet")
            continue
        comment = "XUI " + ", ".join(sorted(roles)) + " : " + ", ".join(sorted(owners)[:8]) + (" …" if len(owners) > 8 else "")
        functions[addr] = (f"{identifier(top['name'])}_{role}" if role else "", comment)
    for c in classes:
        for addr in c["own"]:
            functions.setdefault(addr, (f"{identifier(c['name'])}_sub_{addr:08X}", f"XUI : méthode de {c['name']}"))
        for idents, addr in c["handlers"]:
            ids = "_".join(str(i) if i < 0x10000 else f"{i:X}" for i in idents[:3])
            functions.setdefault(addr, (f"{identifier(c['name'])}_OnMsg_{ids}", f"XUI : message {ids} de {c['name']}"))
    data = {}
    for c in classes:
        for suffix, addr in (("vtbl", c["vtable"]), ("PropDefs", c["table"] if c["properties"] else None)):
            if addr is not None:
                data.setdefault(addr, f"{identifier(c['name'])}_{suffix}")
    return functions, data


def members(c):
    """{décalage: (nom, origine)} des membres connus : propriétés XUI, éléments enfants, hObj."""
    out, props = {}, {}
    for _, prop, off, kind in c["properties"]:
        props.setdefault(off & ~3, []).append((identifier(prop), kind))
    for off, found in props.items():
        out[off] = "_".join(p for p, _ in found)[:96], f"propriété XUI de type {found[0][1]}"
    for off, text in c["children"].items():
        out.setdefault(off, (identifier(text), f"élément XUI « {text} »"))
    if c["handle"] is not None:
        out.setdefault(c["handle"], ("hObj", "élément XUI de l'objet"))
    taken, first = set(), 4 if c["vtable"] else 0
    for off in sorted(out):
        if not first <= off <= (c["size"] or 0) - 4:
            del out[off]
            continue
        name, comment = out[off]
        if name in taken:
            name = f"{name}_{off:X}"
            out[off] = name, comment
        taken.add(name)
    return out


def type_rows(classes, functions):
    """Lignes d'entrées Ghidra des types : une structure par classe (vtable, membres nommés d'après les propriétés), ses
    méthodes virtuelles, et les fonctions dont r3 est l'objet."""
    rows, done, this = [], set(), {}
    for c in classes:
        name = identifier(c["name"])
        if name in done or not c["size"]:
            continue
        done.add(name)
        rows.append(f"class\t{c['vtable'] or 0:08X}\t{name}\t{c['size']}\t")
        rows += [f"member\t{off:X}\t{name}\t{member}\t{comment}" for off, (member, comment) in sorted(members(c).items())]
        rows += [f"slot\t{i:X}\t{name}\t{addr:08X}\t" for i, addr in enumerate(c["slots"])]
        mine = name + "_"
        for addr in (*c["slots"], c["proc"], c["ctor"], *(a for _, a in c["handlers"]), *c["own"]):
            if addr is not None and functions.get(addr, ("",))[0].startswith(mine):
                this[addr] = name
    return rows + [f"this\t{addr:08X}\t{name}\t\t" for addr, name in sorted(this.items())]


def report(title, classes):
    """index.md : la hiérarchie puis chaque classe."""
    by_base = {}
    known = {c["name"] for c in classes}
    for c in classes:
        by_base.setdefault(c["base"] if c["base"] in known else None, []).append(c)
    out = [f"# Classes XUI de {title} : {len(classes)}", "", "## Hiérarchie", ""]

    def tree(base, depth, seen):
        for c in sorted(by_base.get(base, []), key=lambda c: c["name"]):
            outside = f" (base {c['base']}, non enregistrée ici)" if base is None and c["base"] else ""
            out.append(f"{'  ' * depth}- {c['name']}{outside}")
            if c["name"] not in seen:
                tree(c["name"], depth + 1, seen | {c["name"]})
    tree(None, 0, set())
    out += ["", "## Détail", ""]
    for c in sorted(classes, key=lambda c: c["name"]):
        hexa = lambda a: f"0x{a:08X}" if a is not None else "?"
        out += [f"### {c['name']} : {c['base'] or '(racine)'}", "",
                f"Taille {c['size'] if c['size'] is not None else '?'}, "
                + (f"vtable {hexa(c['vtable'])} ({len(c['slots'])} méthodes), " if c["vtable"] else "sans vtable, ") +
                f"enregistrée par {hexa(c['site'])} ; ObjectProc {hexa(c['object_proc'])}, CreateInstance {hexa(c['create'])}, "
                f"constructeur {hexa(c['ctor']) if c['ctor'] else '(en ligne)'}, DestroyInstance {hexa(c['destroy'])}."]
        if c["handlers"]:
            out += ["", "Messages : " + ", ".join(f"{'/'.join(map(str, ids))} → 0x{a:08X}" for ids, a in c["handlers"]) + "."]
        if c["own"]:
            out += ["", "Autres méthodes : " + ", ".join(f"0x{a:08X}" for a in c["own"]) + "."]
        found = members(c)
        if found:
            out += ["", "| décalage | membre | d'après |", "|---|---|---|"]
            out += [f"| {off} | {name} | {origin} |" for off, (name, origin) in sorted(found.items())]
        out.append("")
    return "\n".join(out) + "\n"
