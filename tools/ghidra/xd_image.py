"""Lecture d'une image d'exécutable Xbox 360, sans Ghidra : parcours des fonctions, références que le code et les données
font à des adresses, chaînes citées.

Ghidra n'est pas lancé avec son auto-analyse : sans ce qui suit, une adresse montée par `lis`+`addi` n'a ni référence croisée
ni chaîne dans le C décompilé.
"""
import collections
import struct

import xd_device

_VOLATILE = (0, *range(3, 13), "ctr")
_D_ACCESS = frozenset(xd_device._D_LOADS) | frozenset(xd_device._D_STORES) | {58, 62}
_PRINTABLE = frozenset(range(32, 127)) | {9, 10, 13}
# Sections dont les mots sont des pointeurs du programme (.pdata, .reloc et les tables d'import/export ne le sont pas)
_POINTER_SECTIONS = (".rdata", ".data")


def value(values):
    """La constante de `values` si c'en est une seule, sinon None."""
    if values and len(values) == 1:
        v = next(iter(values))
        if v[0] == "k" and not v[2]:
            return v[1] & 0xFFFFFFFF
    return None


class Image:
    """`data` chargé à `base`, `sections` de xexinfo (nom, adresse, taille, drapeaux), `starts` = débuts de fonctions,
    `helpers` = aides de sauvegarde des registres (un appel qui ne perd rien)."""

    def __init__(self, data, base, sections, starts, helpers=()):
        self.data, self.base, self.sections = data, base, sections
        self.starts = sorted(starts)
        self.known = frozenset(self.starts)
        self.helpers = frozenset(helpers)
        self.code = [(va, va + size) for _, va, size, flags in sections if flags & 2]
        self.words_at = xd_device.image_words(data, base)
        self.constant = xd_device.read_only(data, base, sections)
        self.end = {}
        for i, a in enumerate(self.starts):
            stop = next((hi for lo, hi in self.code if lo <= a < hi), a)
            self.end[a] = min(stop, self.starts[i + 1]) if i + 1 < len(self.starts) else stop

    def words(self, start):
        return self.words_at(start, self.end.get(start, start))

    def word(self, at):
        o = at - self.base
        return struct.unpack_from(">I", self.data, o)[0] if 0 <= o <= len(self.data) - 4 else None

    def is_code(self, at):
        return at is not None and any(lo <= at < hi for lo, hi in self.code)

    def is_data(self, at):
        return 0 <= at - self.base < len(self.data) and not self.is_code(at)

    def wide(self, at, limit=512):
        """Chaîne UTF-16BE terminée par zéro à `at` (ASCII imprimable), ou None."""
        if at is None:
            return None
        out, o = [], at - self.base
        while 0 <= o <= len(self.data) - 2 and len(out) <= limit:
            c = self.data[o] << 8 | self.data[o + 1]
            if not c:
                return "".join(out) or None
            if c not in _PRINTABLE:
                return None
            out.append(chr(c))
            o += 2
        return None

    def narrow(self, at, limit=512):
        """Chaîne d'octets terminée par zéro à `at` (ASCII imprimable), ou None."""
        o = at - self.base
        if not 0 <= o < len(self.data):
            return None
        stop = self.data.find(0, o, o + limit)
        if stop <= o or any(c not in _PRINTABLE for c in self.data[o:stop]):
            return None
        return self.data[o:stop].decode()

    def string(self, at):
        """("w"|"c", octets avec le zéro final) de la chaîne à `at`, ou None : au moins 2 caractères en UTF-16, 4 en ASCII."""
        text = self.wide(at)
        if text and len(text) >= 2:
            return "w", 2 * len(text) + 2
        text = self.narrow(at)
        if text and len(text) >= 4:
            return "c", len(text) + 1
        return None


def walk(img, start, state, on_call=None, on_store=None, on_address=None):
    """Parcours d'une fonction dans l'ordre des adresses, sans suivre les branches (assez pour des constantes) ; rend l'état
    final. `on_call(adresse, cible, état)` à chaque appel direct ou terminal, `on_store(adresses, valeurs)` à chaque mot rangé,
    `on_address(adresse, cible)` quand une instruction monte ou touche une adresse constante."""
    pc = start

    def load_word(ea, size):
        found = set()
        for v in ea:
            if v[0] == "k" and not v[2]:
                word = img.constant(v[1] & 0xFFFFFFFF, size)
                if word is not None:
                    found.add(("k", xd_device._s32(word), False))
        return found

    def access(store, ea, size, source):
        if store and on_store and size == 4:
            on_store(ea, source)
        if on_address and (at := value(ea)) is not None:
            on_address(pc, at)

    end = img.end.get(start, start)
    for i, w in enumerate(img.words(start)):
        pc = start + 4 * i
        if not xd_device._is_branch(w):
            xd_device._step(state, w, access, load_word)
            if on_address:
                op, d, a = w >> 26, (w >> 21) & 31, (w >> 16) & 31
                into = d if op == 14 and a not in (0, 1) else a if op == 24 and w & 0xFFFF else None
                if into is not None and (at := value(state.get(into))) is not None:
                    on_address(pc, at)
            continue
        if w >> 26 != 18:
            continue
        target = xd_device._branch(w, pc)
        if w & 1 or not start <= target < end:
            if target in img.helpers:
                continue
            if on_call:
                on_call(pc, target, state)
            for r in _VOLATILE:
                state.pop(r, None)
            state[3] = frozenset({("ret", target)})
    return state


def code_references(img):
    """[(instruction, fonction, adresse visée)] des données de l'image que le code cite."""
    out = set()
    for start in img.starts:
        def on_address(pc, at, start=start):
            if img.is_data(at):
                out.add((pc, start, at))
        walk(img, start, {1: frozenset({("sp", 0)})}, on_address=on_address)
    return sorted(out)


def string_arguments(img):
    """{(fonction appelée, registre): ("w"|"c", nombre d'arguments)} des paramètres qui reçoivent des chaînes constantes, et
    jamais une autre constante non nulle ni une chaîne de l'autre largeur. Le nombre d'arguments est celui des registres
    remplis de suite à partir de r3 (r3 compté d'office : il peut venir de l'appelante), le plus fréquent aux sites d'appel ;
    une chaîne dans un registre au-delà est un reste de calcul."""
    seen, kinds, counts = {}, {}, {}

    def on_call(pc, target, state):
        if target not in img.known:
            return
        n = next((r for r in range(4, 11) if r not in state), 11) - 3
        counts.setdefault(target, collections.Counter())[n] += 1
        for r in range(3, 11):
            at = value(state.get(r))
            if not at:
                continue
            if at not in kinds:
                found = img.is_data(at) and img.string(at)
                kinds[at] = found[0] if found else None
            seen.setdefault((target, r), set()).add(kinds[at])
    for start in img.starts:
        walk(img, start, {1: frozenset({("sp", 0)})}, on_call=on_call)
    out = {}
    for (target, r), found in seen.items():
        usual = max(counts[target].items(), key=lambda c: (c[1], c[0]))[0]
        if len(found) == 1 and None not in found and r - 3 < usual:
            out[target, r] = next(iter(found)), usual
    return out


def data_pointers(img):
    """[(mot, cible)] des pointeurs rangés dans .rdata et .data : vers un début de fonction ou vers une chaîne large."""
    out = []
    for name, va, size, _ in img.sections:
        if name not in _POINTER_SECTIONS:
            continue
        lo = va - img.base
        count = max(0, (min(lo + size, len(img.data)) - lo) // 4)
        for i, w in enumerate(struct.unpack_from(f">{count}I", img.data, lo) if count else ()):
            if not img.base <= w < img.base + len(img.data):
                continue
            if w in img.known or (not img.is_code(w) and len(img.wide(w) or "") >= 3):
                out.append((va + 4 * i, w))
    return out


def reference_rows(img, refs, pointers, arguments):
    """Lignes d'entrées Ghidra : droits des sections (.rdata en lecture seule : le décompilateur en montre les valeurs),
    chaînes citées, références du code et pointeurs des données."""
    rows = [f"sect\t{va:08X}\t{name.strip()}\t{size}\t{'rx' if flags & 2 else 'r' if name == '.rdata' else 'rw'}"
            for name, va, size, flags in img.sections]
    targets = {at for _, _, at in refs} | {to for _, to in pointers}
    for at in sorted(targets):
        found = img.is_data(at) and img.string(at)
        if found:
            rows.append(f"str\t{at:08X}\t{found[0]}\t{found[1]}\t")
    rows += [f"arg\t{target:08X}\t{r}\t{kind}\t{count}" for (target, r), (kind, count) in sorted(arguments.items())]
    rows += [f"ptr\t{at:08X}\t{to:08X}\t\t" for at, to in pointers]
    rows += [f"ref\t{pc:08X}\t{at:08X}\t\t" for pc, _, at in refs]
    return rows
