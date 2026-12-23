"""Exécuté DANS gdb par `xd jeu <jeu> trace` (tools/jeu.py) : une ligne par appel des fonctions du jeu demandées, arguments à l'entrée,
résultat à la sortie. Réglages en JSON dans XD_GDB_TRACE : points [[nom, symbole ou *adresse]], mem [[registre, décalage, mots]],
si [[pointé ?, registre, décalage, égal ?, valeur]] (toutes vraies), ecrits [[nom, adresse hôte]] (qui écrit ce mot), maxi, secs.

Aucune recompilation : `sub_X` est un symbole de l'exécutable, appelé (PPCContext* rdi, base invitée rsi). gdb reprend la main à chaque
arrêt (jamais de création de point d'arrêt dans `stop()`, gdb l'interdit) ; tout le jeu est figé le temps d'une ligne : ✗ fonction
appelée des milliers de fois par seconde."""
import json
import os
import signal
import struct
import threading
import time

try:
    import gdb
except ImportError:         # importé par les tests, hors de gdb
    gdb = None

# PPCContext (runtime/include/runtime/ppc/context.h) : r3 en tête, puis r0 r1 r2, r4..r31, lr ; f1 après les CR (tests : test_jeu.py)
REGS = {"r3": 0, "r0": 8, "r1": 16, "r2": 24, **{f"r{n}": 8 * n for n in range(4, 32)}, "lr": 256, "ctr": 264}
F1 = 384


def mots(octets):
    return " ".join(f"{m:08X}" for m in struct.unpack(f">{len(octets) // 4}I", octets))


def chemin(noms, n=4):
    """Fonctions invitées d'une pile hôte, de l'écriture vers ses appelants ; l'hôte seulement s'il écrit lui-même (premier cadre)."""
    noms = [x.removeprefix("__imp__") for x in noms if x]
    invites = [x for x in noms if x.startswith("sub_")]
    propres = [x for i, x in enumerate(invites) if i == 0 or x != invites[i - 1]][:n]
    hote = noms[0].split("(")[0] if noms and not noms[0].startswith("sub_") else ""
    return " ← ".join(([hote] if hote else []) + propres) or "?"


def main():
    o = json.loads(os.environ["XD_GDB_TRACE"])
    inf = gdb.selected_inferior()
    t0 = time.monotonic()
    entrees, retours, comptes = {}, {}, {}

    def dit(*x):
        print(*x, flush=True)

    def reg(n):
        return int(gdb.parse_and_eval(f"(unsigned long)${n}")) & 0xFFFFFFFFFFFFFFFF

    def invite(base, a, n):
        try:
            return mots(bytes(inf.read_memory(base + a, 4 * n)))
        except gdb.MemoryError:
            return "illisible"

    def entre(nom):
        ctx, base, pile = reg("rdi"), reg("rsi"), reg("rsp")
        c = bytes(inf.read_memory(ctx, F1 + 8))
        r = {n: struct.unpack_from("<Q", c, d)[0] & 0xFFFFFFFF for n, d in REGS.items()}
        f1 = struct.unpack_from("<d", c, F1)[0]
        zones = [(f"[{n}{d:+#x}]" if d else f"[{n}]", (r[n] + d) & 0xFFFFFFFF, k) for n, d, k in o["mem"]]
        for deref, n, d, egal, v in o["si"]:
            x = (r[n] + d) & 0xFFFFFFFF
            if deref:
                x = invite(base, x, 1)
                x = -1 if x == "illisible" else int(x, 16)
            if (x == v) != egal:
                return False
        avant = [invite(base, a, k) for _, a, k in zones]
        cible = struct.unpack("<Q", bytes(inf.read_memory(pile, 8)))[0]
        th = gdb.selected_thread()
        p = gdb.Breakpoint(f"*{cible:#x}", internal=True)
        p.thread, p.silent = th.num, True
        retours[p.number] = (p, pile + 8, nom, r, f1, zones, avant, ctx, base, time.monotonic(), th.ptid[1])
        return True

    def sort(num):
        p, pile, nom, r, f1, zones, avant, ctx, base, t, tid = retours[num]
        if reg("rsp") != pile:      # même adresse de retour, appel imbriqué plus profond
            return
        del retours[num]
        p.delete()
        rendu = struct.unpack("<Q", bytes(inf.read_memory(ctx, 8)))[0] & 0xFFFFFFFF
        args = " ".join(f"{n}={r[n]:08X}" for n in ("r3", "r4", "r5", "r6", "r7"))
        dit(f"@ {t - t0:7.3f}s t{tid} {nom} {args} f1={f1:g} lr={r['lr']:08X} -> {rendu:08X}")
        for (z, a, k), v in zip(zones, avant):
            apres = invite(base, a, k)
            dit(f"@     {z} {a:08X} : {v}" + (f"\n@     {'→':>{len(z)}} {a:08X} : {apres}" if apres != v else ""))
        c = comptes.setdefault(nom, {})
        c[rendu] = c.get(rendu, 0) + 1

    for nom, ou in o["points"]:
        try:
            p = gdb.Breakpoint(ou if ou.startswith("*") else f"*(long)&'{ou}'", internal=True)
        except gdb.error as e:
            dit(f"@! {nom} : {e}")
            continue
        p.silent = True
        entrees[p.number] = [p, nom, 0]
    ecrits, chemins = {}, {}
    for nom, ou in o.get("ecrits", []):
        try:
            p = gdb.Breakpoint(f"*(unsigned int*){ou:#x}", type=gdb.BP_WATCHPOINT, wp_class=gdb.WP_WRITE, internal=True)
        except (gdb.error, RuntimeError) as e:
            dit(f"@! {nom} : {e}")
            continue
        p.silent = True
        ecrits[p.number] = [p, nom, ou, 0]

    def ecriture(e):
        noms, f = [], gdb.newest_frame()
        while f and len(noms) < 24:
            noms.append(f.name() or "")
            try:
                f = f.older()
            except gdb.error:
                break
        qui, v = chemin(noms), mots(bytes(inf.read_memory(e[2], 4)))
        e[3] += 1
        vus = chemins.setdefault(e[1], {})
        if qui not in vus:
            dit(f"@ {time.monotonic() - t0:7.3f}s t{gdb.selected_thread().ptid[1]} {e[1]} = {v} ({struct.unpack('>f', bytes.fromhex(v))[0]:g}) par {qui}")
        vus[qui] = vus.get(qui, 0) + 1

    if not entrees and not ecrits:
        return
    touche = []
    gdb.events.stop.connect(lambda e: touche.extend(b.number for b in getattr(e, "breakpoints", [])))
    fin = threading.Event()

    def minuterie():
        fin.wait(o["secs"])
        while not fin.is_set():     # répété : un SIGINT reçu pendant le traitement d'un arrêt serait perdu
            os.kill(os.getpid(), signal.SIGINT)
            fin.wait(0.5)
    threading.Thread(target=minuterie, daemon=True).start()
    dit("@pret")
    try:
        while time.monotonic() - t0 < o["secs"] and (retours or any(p.enabled for p, *_ in [*entrees.values(), *ecrits.values()])):
            touche.clear()
            gdb.execute("continue", to_string=True)
            if not inf.pid:
                dit("@! le jeu s'est arrêté")
                break
            for n in list(touche):
                if n in retours:
                    sort(n)
            for n in list(touche):
                if n in ecrits and ecrits[n][0].enabled:
                    ecriture(ecrits[n])
                    if ecrits[n][3] >= 25 * o["maxi"]:
                        ecrits[n][0].enabled = False
            for n in list(touche):
                if n in entrees and entrees[n][0].enabled and entre(entrees[n][1]):
                    entrees[n][2] += 1
                    if entrees[n][2] >= o["maxi"]:      # plafond par fonction : une fréquente ne cache pas les autres
                        entrees[n][0].enabled = False
    except (KeyboardInterrupt, gdb.error) as e:
        if str(e) and "Quit" not in str(e):
            dit(f"@! {e}")
    fin.set()
    for _, _, nom, r, *_ in retours.values():
        dit(f"@ {nom} r3={r['r3']:08X} lr={r['lr']:08X} : pas encore revenue")
    for _, nom, _, n in ecrits.values():
        dit(f"@= {nom} : {n} écriture(s)")
        for qui, k in sorted(chemins.get(nom, {}).items(), key=lambda x: -x[1]):
            dit(f"@    x{k} {qui}")
    for nom in dict(o["points"]):
        c = comptes.get(nom, {})
        dit(f"@= {nom} : {sum(c.values())} appel(s)" + (" ; rendu " + ", ".join(f"{v:08X} x{n}" for v, n in sorted(c.items(), key=lambda x: -x[1])[:8]) if c else ""))


if gdb:
    main()
