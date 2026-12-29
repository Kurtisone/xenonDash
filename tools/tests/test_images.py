# SPDX-License-Identifier: GPL-3.0-or-later
"""Captures : framebuffer XWD d'Xvfb (tools/xwd2png.py) et PNG à lignes filtrées (tools/framecmp.py)."""
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import framecmp  # noqa: E402

L, H = 7, 10


def hasard(n):
    return random.Random(n).randbytes(n)


def xwd(rgb, bpp=32, marge=8):
    """Framebuffer d'Xvfb -screen 0 LxHx24 : pixels BGRX, 256 couleurs avant eux ; marge = fin de ligne inutilisée."""
    pas = L * 4 + marge
    h = [0] * 25
    h[0], h[1], h[2], h[3], h[4], h[5], h[11], h[12], h[19] = 160, 7, 2, 24, L, H, bpp, pas, 256
    pixels = b"".join(b"".join(rgb[i + 2:i - 1 if i else None:-1] + b"\xEE" for i in range(y * L * 3, (y + 1) * L * 3, 3)) + b"\xDD" * marge
                      for y in range(H))
    return struct.pack(">25I", *h).ljust(160, b"\0") + b"\0" * (256 * 12) + pixels


def png_filtre(pixels, bpp):
    """PNG dont la ligne y porte le filtre y % 5, encodé d'après la définition du format."""
    pas, brut = L * bpp, b""
    for y in range(H):
        ligne, dessus = pixels[y * pas:(y + 1) * pas], pixels[(y - 1) * pas:y * pas] if y else bytes(pas)
        f, res = y % 5, bytearray()
        for i, x in enumerate(ligne):
            a, b, c = (ligne[i - bpp], dessus[i], dessus[i - bpp]) if i >= bpp else (0, dessus[i], 0)
            p = a + b - c
            paeth = min((a, b, c), key=lambda v: abs(p - v))     # à égalité : a, puis b, puis c
            res.append((x - (0, a, b, (a + b) // 2, paeth)[f]) & 255)
        brut += bytes([f]) + res

    def bloc(t, c):
        return struct.pack(">I", len(c)) + t + c + struct.pack(">I", zlib.crc32(t + c))
    return (b"\x89PNG\r\n\x1a\n" + bloc(b"IHDR", struct.pack(">IIBBBBB", L, H, 8, 2 if bpp == 3 else 6, 0, 0, 0))
            + bloc(b"IDAT", zlib.compress(brut)) + bloc(b"IEND", b""))


class Images(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix="xd-images-")
        self.addCleanup(t.cleanup)
        self.t = t.name

    def ecrit(self, nom, octets):
        p = os.path.join(self.t, nom)
        with open(p, "wb") as f:
            f.write(octets)
        return p

    def xwd2png(self, octets):
        sortie = os.path.join(self.t, "o.png")
        r = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "xwd2png.py"), self.ecrit("i.xwd", octets), sortie],
                           capture_output=True, text=True)
        return r, sortie

    def test_xwd(self):
        rgb = hasard(L * H * 3)
        r, sortie = self.xwd2png(xwd(rgb))
        self.assertEqual((r.returncode, r.stderr), (0, ""))
        self.assertEqual(framecmp.load(sortie), (L, H, rgb))
        self.assertEqual(framecmp.load(os.path.join(self.t, "i.xwd")), (L, H, rgb))

    def test_xwd_refuse(self):
        bon = xwd(hasard(L * H * 3))
        for octets, cause in ((b"", "tronqué"), (bon[:-1], "tronquées"), (xwd(hasard(L * H * 3), bpp=16), "16 bits")):
            r, sortie = self.xwd2png(octets)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn(cause, r.stderr)
            self.assertNotIn("Traceback", r.stderr)
            self.assertFalse(os.path.exists(sortie))

    def test_png_filtres(self):
        for bpp in (3, 4):
            pixels = hasard(L * H * bpp)
            rgb = b"".join(pixels[i:i + 3] for i in range(0, len(pixels), bpp))
            self.assertEqual(framecmp.load(self.ecrit("f.png", png_filtre(pixels, bpp))), (L, H, rgb))


if __name__ == "__main__":
    unittest.main()
