#!/usr/bin/env python3
"""Comparaison image par image de deux captures 1280x720 (natif vs oracle xenos) : PSNR, écart moyen, par zone.

usage :
  framecmp.py A B [--grid 8x6] [--png-diff diff.png] [--json]      compare deux images (PNG, PPM ou XWD d'Xvfb)
  framecmp.py --convert A out.png                                  convertit PPM/XWD en PNG
  framecmp.py --montage out.png A B C ...                          planche contact (réduction 1/3, 3 colonnes)
  framecmp.py --noise A1 A2 [B]                                    plancher de bruit : écart entre deux exécutions de l'oracle
                                                                   (et écart de B à A1 pour la comparaison)

Sans numpy ni PIL (bibliothèque standard seulement). Métriques : écart absolu moyen (0-255, moyenne RGB), PSNR global, et
grille de zones (par défaut 8x6) avec l'écart moyen par zone, la zone la pire, et la part de pixels à écart > 32.
Le fond du Dashboard est animé : la référence honnête est l'écart entre deux exécutions de l'oracle (--noise).
"""
import json
import struct
import sys
import zlib


def lit(path, n=-1):
    with open(path, 'rb') as f:
        return f.read(n)


def read_png(path):
    d = lit(path)
    assert d[:8] == b'\x89PNG\r\n\x1a\n', 'pas un PNG'
    pos, idat, w = 8, b'', None
    while pos < len(d):
        n, t = struct.unpack('>I4s', d[pos:pos + 8])
        c = d[pos + 8:pos + 8 + n]
        if t == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', c[:10])
            assert bd == 8 and ct in (2, 6), 'PNG 8 bits RGB/RGBA seulement'
            bpp = 3 if ct == 2 else 4
        elif t == b'IDAT':
            idat += c
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    out = bytearray()
    prev = bytes(stride)
    for y in range(h):
        p = y * (1 + stride)
        prev = unfilter(raw[p], raw[p + 1:p + 1 + stride], prev, bpp)
        out += prev
    if bpp == 4:
        rgb = bytearray(w * h * 3)
        for c in range(3):
            rgb[c::3] = out[c::4]
        out = rgb
    return w, h, bytes(out)


def unfilter(f, line, prev, bpp):
    """Ligne d'un PNG sans son filtre `f` (prev : ligne du dessus, déjà défiltrée). Canal par canal : 2 à 3 fois plus rapide que par indices."""
    if f == 0:
        return bytes(line)
    out = bytearray(len(line))
    for c in range(bpp):
        col, a, bc = [], 0, 0       # a : pixel de gauche, bc : au-dessus à gauche
        if f == 1:
            for x in line[c::bpp]:
                a = (x + a) & 255
                col.append(a)
        elif f == 2:
            col = [(x + b) & 255 for x, b in zip(line[c::bpp], prev[c::bpp])]
        elif f == 3:
            for x, b in zip(line[c::bpp], prev[c::bpp]):
                a = (x + ((a + b) >> 1)) & 255
                col.append(a)
        elif f == 4:
            for x, b in zip(line[c::bpp], prev[c::bpp]):
                pa, pb = b - bc, a - bc
                pc = abs(pa + pb)
                pa, pb = abs(pa), abs(pb)
                a = (x + (a if pa <= pb and pa <= pc else b if pb <= pc else bc)) & 255
                bc = b
                col.append(a)
        else:
            raise ValueError(f'filtre PNG inconnu : {f}')
        out[c::bpp] = bytes(col)
    return bytes(out)


def read_ppm(path):
    d = lit(path)
    parts = d.split(None, 4)
    w, h = int(parts[1]), int(parts[2])
    return w, h, d[len(d) - w * h * 3:]


def read_xwd(path):
    import xwd2png
    return xwd2png.lire_xwd(lit(path))


def load(path):
    d = lit(path, 8)
    if d[:8] == b'\x89PNG\r\n\x1a\n':
        return read_png(path)
    if d[:2] == b'P6':
        return read_ppm(path)
    return read_xwd(path)


def write_png(path, w, h, rgb):
    rows = b''.join(b'\0' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, c):
        return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))


def montage(paths, out, scale=3, cols=3, case=None):
    """Planche contact : images réduites par `scale` (d'après la première ; les autres tailles y sont ramenées), `cols` colonnes.
    case=(l, h) : cases fixes, chaque image y garde ses proportions (résolutions de tailles diverses)."""
    ims = [load(p) for p in paths]
    w, h = case or (ims[0][0] // scale, ims[0][1] // scale)
    rows = (len(ims) + cols - 1) // cols
    W, H = w * cols, h * rows
    buf = bytearray((b"\x30\x30\x30" if case else b"\0\0\0") * (W * H))
    for n, (iw, ih, d) in enumerate(ims):
        ox, oy = (n % cols) * w, (n // cols) * h
        r = min((w - 2) / iw, (h - 2) / ih) if case else None
        lw, lh = (max(1, int(iw * r)), max(1, int(ih * r))) if case else (w, h)
        cx = [x * iw // lw * 3 for x in range(lw)]
        for y in range(lh):
            b = y * ih // lh * iw * 3
            o = ((oy + y) * W + ox) * 3
            buf[o:o + lw * 3] = b"".join([d[b + c:b + c + 3] for c in cx])
    write_png(out, W, H, bytes(buf))


def compare(a, b, gx=8, gy=6):
    (w, h, A), (w2, h2, B) = a, b
    assert (w, h) == (w2, h2), 'dimensions différentes'
    zs = [[0, 0, 0] for _ in range(gx * gy)]  # somme des écarts, somme des carrés, pixels > 32
    zn = [0] * (gx * gy)
    tot = sq = big = 0
    diff = bytearray(w * h * 3)
    for y in range(h):
        zy = y * gy // h
        row = y * w * 3
        for x in range(w):
            i = row + x * 3
            d0, d1, d2 = abs(A[i] - B[i]), abs(A[i + 1] - B[i + 1]), abs(A[i + 2] - B[i + 2])
            m = (d0 + d1 + d2) / 3.0
            s = d0 * d0 + d1 * d1 + d2 * d2
            z = zy * gx + x * gx // w
            zs[z][0] += m
            zs[z][1] += s
            zn[z] += 1
            if m > 32:
                zs[z][2] += 1
                big += 1
            tot += m
            sq += s
            v = min(255, int(m * 4))
            diff[i] = diff[i + 1] = diff[i + 2] = v
    n = w * h
    mse = sq / (3.0 * n)
    import math
    psnr = 99.0 if mse == 0 else 10 * math.log10(255.0 * 255.0 / mse)
    zones = [{'zone': (k % gx, k // gx), 'ecart_moyen': round(zs[k][0] / zn[k], 2), 'psnr': round(99.0 if zs[k][1] == 0 else 10 * math.log10(255.0 * 255.0 * 3 * zn[k] / zs[k][1]), 2),
              'part_gt32': round(zs[k][2] / zn[k], 4)} for k in range(gx * gy)]
    return {'ecart_moyen': round(tot / n, 3), 'psnr_db': round(psnr, 2), 'part_pixels_gt32': round(big / n, 4), 'zones': zones}, (w, h, bytes(diff))


def show(name, r, gx, gy):
    print('%s : écart moyen %.3f/255, PSNR %.2f dB, pixels à écart>32 : %.2f %%' % (name, r['ecart_moyen'], r['psnr_db'], 100 * r['part_pixels_gt32']))
    print('  écart moyen par zone (%dx%d, ligne = haut vers bas) :' % (gx, gy))
    for j in range(gy):
        print('   ' + ' '.join('%6.1f' % r['zones'][j * gx + i]['ecart_moyen'] for i in range(gx)))
    worst = max(r['zones'], key=lambda z: z['ecart_moyen'])
    print('  pire zone : %s écart %.1f' % (worst['zone'], worst['ecart_moyen']))


def main(av):
    gx, gy, png, js = 8, 6, None, False
    args = []
    i = 0
    while i < len(av):
        if av[i] == '--grid':
            gx, gy = map(int, av[i + 1].split('x')); i += 2
        elif av[i] == '--png-diff':
            png = av[i + 1]; i += 2
        elif av[i] == '--json':
            js = True; i += 1
        else:
            args.append(av[i]); i += 1
    if args and args[0] == '--montage':
        montage(args[2:], args[1]); return 0
    if args and args[0] == '--convert':
        w, h, rgb = load(args[1]); write_png(args[2], w, h, rgb); return 0
    noise = bool(args and args[0] == '--noise')
    if noise:
        args = args[1:]
    if len(args) < 2:
        print(__doc__); return 2
    a, b = load(args[0]), load(args[1])
    r, d = compare(a, b, gx, gy)
    out = {'ab': r}
    if png:
        write_png(png, *d)
    if noise and len(args) > 2:
        c = load(args[2])
        r2, _ = compare(a, c, gx, gy)
        out['a_vs_c'] = r2
    if js:
        print(json.dumps(out))
    else:
        show('A vs B' if not noise else 'bruit (oracle vs oracle)', r, gx, gy)
        if 'a_vs_c' in out:
            show('A vs C (natif vs oracle)', out['a_vs_c'], gx, gy)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
