#!/usr/bin/env python3
"""Convertit une image PPM (P6, 8 bits) en PNG, sans dépendance. usage: ppm2png.py <in.ppm> <out.png>
Un framebuffer XWD d'Xvfb (-fbdir) est reconnu et converti par tools/xwd2png.py."""
import os
import struct
import subprocess
import sys
import zlib


def lire_ppm(d):
    """Retourne (largeur, hauteur, octets RGB) d'un P6 ; commentaires '#' admis dans l'en-tête."""
    if d[:2] != b"P6":
        sys.exit("ppm2png : seul le format P6 est pris en charge")
    champs, i = [], 2
    while len(champs) < 3:
        while d[i:i + 1].isspace():
            i += 1
        if d[i:i + 1] == b"#":
            while d[i:i + 1] != b"\n":
                i += 1
            continue
        j = i
        while not d[j:j + 1].isspace():
            j += 1
        champs.append(int(d[i:j]))
        i = j
    w, h, vmax = champs
    if vmax != 255:
        sys.exit("ppm2png : seules les images 8 bits (255) sont prises en charge")
    i += 1  # un seul blanc après la valeur maximale
    rgb = d[i:i + w * h * 3]
    if len(rgb) != w * h * 3:
        sys.exit("ppm2png : données tronquées")
    return w, h, rgb


def ecrire_png(w, h, rgb, sortie):
    lignes = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def bloc(t, c):
        return struct.pack(">I", len(c)) + t + c + struct.pack(">I", zlib.crc32(t + c) & 0xFFFFFFFF)

    png = (b"\x89PNG\r\n\x1a\n" + bloc(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
           + bloc(b"IDAT", zlib.compress(lignes, 6)) + bloc(b"IEND", b""))
    with open(sortie, "wb") as f:
        f.write(png)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    entree, sortie = sys.argv[1:]
    with open(entree, "rb") as f:
        d = f.read()
    if d[:2] != b"P6":  # framebuffer XWD
        ici = os.path.dirname(os.path.abspath(__file__))
        sys.exit(subprocess.call([sys.executable, "-I", os.path.join(ici, "xwd2png.py"), entree, sortie]))
    ecrire_png(*lire_ppm(d), sortie)


if __name__ == "__main__":
    main()
