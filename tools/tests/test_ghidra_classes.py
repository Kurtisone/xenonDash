# SPDX-License-Identifier: GPL-3.0-or-later
"""xd_image et xd_classes sur une image synthétique : classes XUI, messages, noms des membres, chaînes en argument."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ghidra"))
import xd_classes  # noqa: E402
import xd_image  # noqa: E402

BASE = 0x82000000
REGISTER, OBJECT_PROC, CREATE, DESTROY, CTOR, RELAY, MSGPROC, HANDLER = (BASE + 0x1000 + 0x100 * i for i in range(8))
REGISTER_CLASS, ALLOC, GET_CHILD = BASE + 0x1F00, BASE + 0x1F10, BASE + 0x1F20
NAME, PARENT, CHILD, VTABLE = BASE + 0x100, BASE + 0x120, BASE + 0x140, BASE + 0x200
BLR = 0x4E800020


def d_form(op, d, a, imm):
    return op << 26 | d << 21 | a << 16 | imm & 0xFFFF


def addi(d, a, imm):
    return d_form(14, d, a, imm)


def stw(s, off, a):
    return d_form(36, s, a, off)


def lwz(d, off, a):
    return d_form(32, d, a, off)


def address(reg, at):
    return [d_form(15, reg, 0, at >> 16), addi(reg, reg, at & 0xFFFF)]


def mr(a, s):
    return 31 << 26 | s << 21 | a << 16 | s << 11 | 444 << 1


class Code(list):
    """Instructions d'une fonction placée à `at` : `call` et `jump` calculent leur déplacement."""

    def __init__(self, at):
        super().__init__()
        self.at = at

    def call(self, target, link=1):
        self.append(18 << 26 | (target - self.at - 4 * len(self)) & 0x3FFFFFC | link)


def image(old_layout=False, relay=True):
    """Une classe « Scene » : vtable à deux méthodes (relais puis MsgProc) ou ObjectProc qui passe la main à MsgProc."""
    data = bytearray(0x2000)

    def put(at, words):
        struct.pack_into(f">{len(words)}I", data, at - BASE, *words)
    for at, text in ((NAME, "Scene"), (PARENT, "XuiScene"), (CHILD, "ButtonOk")):
        raw = (text + "\0").encode("utf-16-be")
        data[at - BASE:at - BASE + len(raw)] = raw
    if relay:
        put(VTABLE, [RELAY, MSGPROC])

    # XUIClass sur la pile en r1+80 : nom, base, puis les trois méthodes en +16 (XDK récent) ou +12 (ancien)
    register = Code(REGISTER)
    register.append(d_form(37, 1, 1, -160))
    methods = 12 if old_layout else 16
    for off, value in ((4, NAME), (8, PARENT), (methods, OBJECT_PROC), (methods + 4, CREATE), (methods + 8, DESTROY)):
        register += address(9, value) + [stw(9, 80 + off, 1)]
    register += [addi(9, 0, 0), stw(9, 92 + methods, 1), stw(9, 96 + methods, 1), addi(3, 1, 80)]
    register.call(REGISTER_CLASS)
    put(REGISTER, register + [BLR])

    # ObjectProc : la diffusion par vtable du XDK, ou « mr r3,r5 ; b MsgProc »
    proc = Code(OBJECT_PROC)
    if relay:
        proc += [0x81650000, 0x7CA32B78, 0x816B0000, 0x7D6903A6, 0x4E800420]
    else:
        proc.append(mr(3, 5))
        proc.call(MSGPROC, link=0)
    put(OBJECT_PROC, proc)

    create = Code(CREATE)
    create += [mr(30, 3), addi(3, 0, 48)]
    create.call(ALLOC)
    create.call(CTOR)
    put(CREATE, create + [stw(30, 4, 3), BLR])
    put(CTOR, address(11, VTABLE) + [stw(11, 0, 3), BLR] if relay else [BLR])
    put(RELAY, [lwz(11, 0, 3), lwz(11, 4, 11), 0x7D6903A6, 0x4E800420])

    # switch (message->id) { case 19: this->OnInit(); }
    msgproc = Code(MSGPROC)
    msgproc += [mr(31, 3), lwz(10, 4, 4), d_form(11, 0, 10, 19), 16 << 26 | 4 << 21 | 2 << 16 | 12, mr(3, 31)]
    msgproc.call(HANDLER)
    put(MSGPROC, msgproc + [BLR])

    # XuiElementGetChildById(this->hObj, L"ButtonOk", &this->ButtonOk)
    handler = Code(HANDLER)
    handler += [mr(31, 3)] + address(4, CHILD) + [addi(5, 31, 8), lwz(3, 4, 31)]
    handler.call(GET_CHILD)
    put(HANDLER, handler + [BLR])
    for at in (DESTROY, REGISTER_CLASS, ALLOC, GET_CHILD):
        put(at, [BLR])

    starts = [REGISTER, OBJECT_PROC, CREATE, DESTROY, CTOR, RELAY, MSGPROC, HANDLER, REGISTER_CLASS, ALLOC, GET_CHILD]
    sections = [(".rdata", BASE + 0x100, 0x400, 0), (".text", BASE + 0x1000, 0x1000, 2)]
    return xd_image.Image(bytes(data), BASE, sections, starts)


class Classes(unittest.TestCase):
    def recover(self, **options):
        img = image(**options)
        refs = xd_image.code_references(img)
        found = xd_classes.recover(img, refs)
        self.assertEqual(len(found), 1)
        return img, refs, found[0], xd_classes.names(found)

    def test_classe_complete(self):
        _, _, c, (functions, labels) = self.recover()
        self.assertEqual((c["name"], c["base"], c["size"], c["vtable"], c["ctor"]), ("Scene", "XuiScene", 48, VTABLE, CTOR))
        self.assertEqual((c["slots"], c["msgproc"]), ([RELAY, MSGPROC], 1))
        self.assertEqual(c["handlers"], [([19], HANDLER)])
        self.assertEqual((c["children"], c["handle"]), ({8: "ButtonOk"}, 4))
        self.assertEqual({a: functions[a][0] for a in (REGISTER, CREATE, MSGPROC, HANDLER)},
                         {REGISTER: "Scene_Register", CREATE: "Scene_CreateInstance", MSGPROC: "Scene_MsgProc",
                          HANDLER: "Scene_OnMsg_19"})
        self.assertEqual(labels, {VTABLE: "Scene_vtbl"})
        rows = [r.split("\t")[:4] for r in xd_classes.type_rows([c], functions)]
        self.assertIn(["member", "4", "Scene", "hObj"], rows)
        self.assertIn(["member", "8", "Scene", "ButtonOk"], rows)
        self.assertIn(["this", f"{HANDLER:08X}", "Scene", ""], rows)

    def test_ancien_format_sans_vtable(self):
        _, _, c, (functions, _) = self.recover(old_layout=True, relay=False)
        self.assertEqual((c["object_proc"], c["create"], c["destroy"]), (OBJECT_PROC, CREATE, DESTROY))
        self.assertEqual((c["vtable"], c["proc"], c["handlers"]), (None, MSGPROC, [([19], HANDLER)]))
        self.assertEqual(functions[MSGPROC][0], "Scene_MsgProc")

    def test_chaines_citees_et_en_argument(self):
        img, refs, _, _ = self.recover()
        arguments = xd_image.string_arguments(img)
        self.assertEqual(arguments, {(GET_CHILD, 4): ("w", 3)})
        rows = xd_image.reference_rows(img, refs, xd_image.data_pointers(img), arguments)
        self.assertIn(f"str\t{CHILD:08X}\tw\t18\t", rows)
        self.assertIn(f"arg\t{GET_CHILD:08X}\t4\tw\t3", rows)
        self.assertIn(f"ptr\t{VTABLE:08X}\t{RELAY:08X}\t\t", rows)
        self.assertIn(f"sect\t{BASE + 0x100:08X}\t.rdata\t1024\tr", rows)


if __name__ == "__main__":
    unittest.main()
