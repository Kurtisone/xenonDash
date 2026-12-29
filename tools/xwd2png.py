"""Convertit le framebuffer XWD d'Xvfb (-fbdir) en PNG. usage: xwd2png.py <Xvfb_screen0> <out.png>"""
import struct
import sys
import zlib


def lire_xwd(d):
    """Retourne (largeur, hauteur, octets RGB) d'un XWD 32 bits par pixel, petit-boutiste BGRX (Xvfb -screen …x24)."""
    if len(d) < 100:
        sys.exit("xwd2png : pas un framebuffer XWD (en-tête tronqué)")
    h = struct.unpack(">25I", d[:100])
    hsize, w, ht, ordre, bpp, bpl, ncolors = h[0], h[4], h[5], h[7], h[11], h[12], h[19]
    if h[1] != 7 or bpp != 32 or ordre != 0:
        sys.exit(f"xwd2png : seul le XWD 7 en 32 bits par pixel petit-boutiste est pris en charge (version {h[1]}, {bpp} bits, ordre {ordre})")
    off = hsize + ncolors * 12
    if len(d) < off + ht * bpl or bpl < w * 4:
        sys.exit("xwd2png : données tronquées")
    rgb = bytearray(w * ht * 3)
    for y in range(ht):
        ligne = d[off + y * bpl:off + y * bpl + w * 4]
        px = memoryview(rgb)[y * w * 3:(y + 1) * w * 3]
        px[0::3], px[1::3], px[2::3] = ligne[2::4], ligne[1::4], ligne[0::4]
    return w, ht, bytes(rgb)


def ecrire_png(w, h, rgb, sortie):
    """Même écriture que tools/ppm2png.py, sans import : ce script se lance avec `python3 -I`."""
    lignes = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def bloc(t, c):
        return struct.pack(">I", len(c)) + t + c + struct.pack(">I", zlib.crc32(t + c) & 0xFFFFFFFF)

    png = (b"\x89PNG\r\n\x1a\n" + bloc(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
           + bloc(b"IDAT", zlib.compress(lignes, 6)) + bloc(b"IEND", b""))
    with open(sortie, "wb") as f:
        f.write(png)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        ecrire_png(*lire_xwd(f.read()), sys.argv[2])
