#!/usr/bin/env python3
"""Embarque la toolchain de compilation (clang, clang++, lld, cmake, ninja, pkg-config) ET une racine système (sysroot) dans
l'AppImage, pour que « Play Game » puisse recompiler un jeu sans rien installer sur l'hôte.

Pourquoi un sysroot : SteamOS n'a pas d'en-têtes de développement ni d'éditeur de liens utilisables par défaut (système en lecture
seule, /usr/include absent ou incomplet). Le jeu est donc compilé avec --sysroot=<toolchain>/sysroot : en-têtes glibc, Linux,
libstdc++, X11, Vulkan, libusb de la machine de build, objets de démarrage (crt*.o), bibliothèques de liaison (libc.so, libm.so,
libstdc++.so, libX11.so, libvulkan.so, libusb-1.0.so... et leurs dépendances ELF) ; lld comme éditeur de liens. Les binaires
produits s'exécutent ensuite avec les bibliothèques de l'hôte (abaissement des versions glibc par glibc_compat.py au besoin).

L'AppImage embarque déjà le runtime précompilé (runtime, libruntime.so : out/runtime/stage), XenosRecomp et dxc.

Usage interne par make_appimage.sh :
    python3 tools/appimage/embed_toolchain.py <sources> <dest> [<bibliothèque liée aux jeux>...]

  <sources> = racine de la toolchain sur la machine de build (ex. /usr)
  <dest>    = dossier à remplir dans l'AppDir (usr/share/xenondash/toolchain)

Résultat :
  toolchain/bin/{clang,clang++,lld,cmake,ninja,pkg-config}   (enveloppes : LD_LIBRARY_PATH propre aux outils)
  toolchain/real/bin/...       (binaires réels ; ld.lld -> lld ; real/lib et real/share : liens vers ../lib et ../share)
  toolchain/lib/...            (bibliothèques dont ces outils ont besoin)
  toolchain/lib/clang/<ver>/   (en-têtes et runtime de clang ; trouvés par clang relativement à son exécutable)
  toolchain/share/cmake[-X.Y]/ (modules CMake)
  toolchain/sysroot/usr/{include,lib}   (racine système des jeux compilés)
Paquets lus (pacman -Ql) : la machine de build est une Arch Linux (comme SteamOS).
"""
import os
import pathlib
import shutil
import subprocess
import sys

# Binaires à embarquer, dans l'ordre de recherche (plusieurs emplacements possibles).
WANTED = {
    "clang": ["/usr/lib/llvm-20/bin/clang", "/usr/bin/clang"],
    "clang++": ["/usr/lib/llvm-20/bin/clang++", "/usr/bin/clang++"],
    "cmake": ["/usr/bin/cmake", "/usr/local/bin/cmake"],
    "ninja": ["/usr/bin/ninja", "/usr/local/bin/ninja"],
    "lld": ["/usr/bin/lld"],
    "pkg-config": ["/usr/bin/pkgconf"],
    "ccache": ["/usr/bin/ccache"],   # objets repris d'une recompilation de jeu a l'autre (recipe_util.ccache_setup)
}
# Bibliothèques système à ne PAS copier dans toolchain/lib (fournies par la distribution cible ; libstdc++/libgcc_s : dossier
# de compatibilité de l'AppImage si celles de l'hôte sont trop anciennes, voir AppRun).
SKIP_LIBS = (
    "linux-vdso", "libc.so", "libm.so", "libpthread.so", "libdl.so", "librt.so",
    "ld-linux", "libgcc_s.so", "libstdc++.so",
)

# --- sysroot ---------------------------------------------------------------------------------------------------------------
# Paquets dont les en-têtes (/usr/include) vont dans le sysroot. gcc : seulement /usr/include/c++ (en-têtes de libstdc++).
HEADER_PKGS = ["glibc", "linux-api-headers", "gcc", "libx11", "xorgproto", "libxcb", "libxext", "libusb", "vulkan-headers", "xxhash"]
# Fichiers de liaison (/usr/lib) ; les .so sont copiés avec leurs liens et leurs dépendances ELF (lld vérifie les symboles indéfinis
# des bibliothèques partagées dont toutes les dépendances sont visibles : on les fournit toutes).
LINK_FILES = [
    "Scrt1.o", "crt1.o", "crti.o", "crtn.o", "libc.so", "libc.so.6", "libc_nonshared.a", "ld-linux-x86-64.so.2",
    "libm.so", "libm.so.6", "libmvec.so", "libmvec.so.1", "libdl.a", "libpthread.a", "librt.a", "libutil.a",
    "libstdc++.so", "libstdc++.so.6", "libgcc_s.so.1", "libatomic.so", "libatomic.so.1",
    "libX11.so", "libX11-xcb.so", "libXext.so", "libSM.so", "libICE.so", "libvulkan.so", "libusb-1.0.so", "libuuid.so",
]
GCC_FILES = ["crtbegin.o", "crtbeginS.o", "crtend.o", "crtendS.o", "libgcc.a", "libgcc_eh.a", "libgcc_s.so"]
PKGCONFIG = ["libusb-1.0.pc"]


def ldd_deps(binary: pathlib.Path, skip=SKIP_LIBS):
    """Bibliothèques dont dépend `binary` (sortie de ldd : fermeture transitive), hors `skip`."""
    try:
        out = subprocess.run(["ldd", str(binary)], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    deps = []
    for line in out.splitlines():
        line = line.strip()
        if "=>" not in line:
            continue
        _, rhs = line.split("=>", 1)
        target = rhs.strip().split(" (")[0].strip()
        if not target or target == "not found":
            continue
        name = os.path.basename(target)
        if any(name.startswith(s) for s in skip):
            continue
        deps.append(pathlib.Path(target))
    return deps


def copy_bin(src: pathlib.Path, dst: pathlib.Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    dst.chmod(0o755)


def copy_keep_links(src: pathlib.Path, dst_dir: pathlib.Path):
    """Copie src dans dst_dir en gardant les liens symboliques (et en copiant leur cible, du même dossier ou relative)."""
    seen = 0
    while seen < 8:
        dst = dst_dir / src.name
        if src.is_symlink():
            target = os.readlink(src)
            if not dst.exists() and not dst.is_symlink():
                dst.symlink_to(target)
            nxt = (src.parent / target)
            if not nxt.exists():
                return
            # cible hors du dossier (../../../libstdc++.so.6.0.36) : copiée dans le dossier équivalent du sysroot
            src = pathlib.Path(os.path.normpath(nxt))
            dst_dir = pathlib.Path(os.path.normpath(dst_dir / os.path.dirname(target)))
            dst_dir.mkdir(parents=True, exist_ok=True)
            seen += 1
            continue
        if not dst.exists():
            shutil.copy2(src, dst)
        return


def pkg_files(pkg):
    try:
        out = subprocess.run(["pacman", "-Ql", pkg], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    return [line.split(" ", 1)[1] for line in out.splitlines() if " " in line]


def soname(path):
    try:
        out = subprocess.run(["objdump", "-p", str(path)], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    for line in out.splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "SONAME":
            return p[1]
    return None


def embed_sysroot(sysroot: pathlib.Path, extra=()):
    inc = sysroot / "usr" / "include"
    lib = sysroot / "usr" / "lib"
    lib.mkdir(parents=True, exist_ok=True)
    for name, target in (("lib", "usr/lib"), ("lib64", "usr/lib"), ("usr/lib64", "lib")):
        p = sysroot / name
        if not p.exists() and not p.is_symlink():
            p.symlink_to(target)
    n_inc = 0
    for pkg in HEADER_PKGS:
        files = [f for f in pkg_files(pkg) if f.startswith("/usr/include/") and not f.endswith("/")]
        if pkg == "gcc":
            files = [f for f in files if f.startswith("/usr/include/c++/")]
        if not files:
            print(f"sysroot : paquet {pkg} absent ou sans en-têtes", file=sys.stderr)
        for f in files:
            src = pathlib.Path(f)
            dst = inc / src.relative_to("/usr/include")
            dst.parent.mkdir(parents=True, exist_ok=True)
            if src.is_symlink():
                if not dst.exists() and not dst.is_symlink():
                    dst.symlink_to(os.readlink(src))
            elif src.is_file():
                shutil.copy2(src, dst)
            n_inc += 1
    sos = []
    for name in LINK_FILES:
        src = pathlib.Path("/usr/lib") / name
        if not src.exists():
            print(f"sysroot : {src} absent", file=sys.stderr)
            continue
        copy_keep_links(src, lib)
        if ".so" in name and src.resolve().suffix != ".a":
            sos.append(src.resolve())
    # dépendances ELF des bibliothèques de liaison (libX11 -> libxcb -> libXau...) et des bibliothèques partagées extérieures liées
    # aux jeux (libruntime.so du runtime : libwayland-client, libffi...), noms .so.N
    for so in sos + [pathlib.Path(x) for x in extra]:
        for dep in ldd_deps(so, skip=("linux-vdso",)):
            for cand in (pathlib.Path("/usr/lib") / dep.name, dep):
                if cand.exists():
                    copy_keep_links(cand, lib)
                    break
    # liens de SONAME manquants (libSM.so -> libSM.so.6.0.1 : le nom libSM.so.6 est celui que cherchent les dépendances)
    for f in list(lib.iterdir()):
        if f.is_file() and not f.is_symlink() and ".so." in f.name:
            sn = soname(f)
            if sn and sn != f.name and not (lib / sn).exists():
                (lib / sn).symlink_to(f.name)
    gcc_dirs = sorted(pathlib.Path("/usr/lib/gcc/x86_64-pc-linux-gnu").glob("*"))
    if gcc_dirs:
        g = gcc_dirs[-1]
        gd = lib / "gcc" / "x86_64-pc-linux-gnu" / g.name
        gd.mkdir(parents=True, exist_ok=True)
        for name in GCC_FILES:
            if (g / name).exists():
                copy_keep_links(g / name, gd)
    else:
        print("sysroot : /usr/lib/gcc absent (crtbegin.o, libgcc.a)", file=sys.stderr)
    pc = lib / "pkgconfig"
    pc.mkdir(exist_ok=True)
    for name in PKGCONFIG:
        if (pathlib.Path("/usr/lib/pkgconfig") / name).exists():
            shutil.copy2(pathlib.Path("/usr/lib/pkgconfig") / name, pc / name)
    total = sum(f.stat().st_size for f in sysroot.rglob("*") if f.is_file() and not f.is_symlink())
    print(f"sysroot : {n_inc} en-têtes, {total // (1024 * 1024)} Mo dans {sysroot}")


def embed(sources_root: pathlib.Path, dest: pathlib.Path, extra=()):
    bin_dir = dest / "bin"
    lib_dir = dest / "lib"
    bin_dir.mkdir(parents=True, exist_ok=True)
    lib_dir.mkdir(parents=True, exist_ok=True)

    found, missing = {}, []
    for name, candidates in WANTED.items():
        for c in candidates:
            p = pathlib.Path(c)
            if p.is_file():
                found[name] = p
                break
        else:
            missing.append(name)

    if missing:
        print(f"toolchain : introuvable -> {', '.join(missing)}", file=sys.stderr)
        return 1

    # Binaires réels dans real/bin/, enveloppes shell dans bin/ : LD_LIBRARY_PATH=toolchain/lib n'est posé que pour les outils, jamais
    # pour le Dashboard ni le jeu (libLLVM, libxml2, libzstd... de la machine de build ne doivent pas masquer celles de l'hôte).
    # clang trouve ses en-têtes (lib/clang/<ver>) et cmake ses modules (share/cmake) relativement à son dossier : il faut un dossier
    # nommé « bin » (cmake l'exige) dont le parent a lib/ et share/ : real/{bin, lib -> ../lib, share -> ../share}.
    libexec = dest / "real" / "bin"
    libexec.mkdir(parents=True, exist_ok=True)
    (dest / "real" / "lib").symlink_to("../lib")
    (dest / "real" / "share").symlink_to("../share")
    libs = set()
    for name, src in found.items():
        copy_bin(src, libexec / name)
        wrapper = bin_dir / name
        wrapper.write_text("#!/bin/sh\n# Enveloppe de la toolchain embarquée de XenonDash (tools/appimage/embed_toolchain.py)\n"
                           "d=$(dirname \"$0\")/..\n"
                           "LD_LIBRARY_PATH=$d/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} exec \"$d/real/bin/" + name + "\" \"$@\"\n")
        wrapper.chmod(0o755)
        print(f"toolchain : {name} <- {src} ({src.stat().st_size // 1024} Ko)")
        for dep in ldd_deps(src):
            libs.add(dep)
    # lld : un seul binaire, choisi par le nom d'appel (clang -fuse-ld=lld cherche ld.lld à côté de lui, dans real/bin/)
    (libexec / "ld.lld").symlink_to("lld")

    # En-têtes et runtime de clang : indispensables pour compiler (stdarg.h, intrinsèques...).
    clang_bin = found["clang"]
    llvm_root = clang_bin.parent.parent          # /usr/lib/llvm-20
    headers = llvm_root / "lib" / "clang"
    if headers.is_dir():
        dst = lib_dir / "clang"
        shutil.copytree(headers, dst, dirs_exist_ok=True, symlinks=True)
        print(f"toolchain : en-têtes clang <- {headers}")
    else:
        print(f"toolchain : en-têtes clang introuvables sous {headers}", file=sys.stderr)

    # Modules CMake (CMAKE_ROOT) : sans eux cmake refuse de démarrer ("Could not find CMAKE_ROOT"). CMake 4 les range dans
    # /usr/share/cmake (sans numéro), les versions antérieures dans /usr/share/cmake-X.Y.
    for share in sorted(pathlib.Path("/usr/share").glob("cmake-*")) + [pathlib.Path("/usr/share/cmake")]:
        if (share / "Modules").is_dir():
            shutil.copytree(share, dest / "share" / share.name, dirs_exist_ok=True, symlinks=True)
            print(f"toolchain : modules cmake <- {share}")
            break

    for dep in sorted(libs):
        copy_bin(dep, lib_dir / dep.name)
    print(f"toolchain : {len(libs)} bibliothèque(s) copiée(s)")

    embed_sysroot(dest / "sysroot", extra)

    total = sum(f.stat().st_size for f in dest.rglob("*") if f.is_file() and not f.is_symlink())
    print(f"toolchain : {total // (1024 * 1024)} Mo dans {dest}")
    return 0


def main():
    if len(sys.argv) < 3:
        sys.exit("usage : embed_toolchain.py <sources> <dest> [<bibliothèque liée aux jeux>...]")
    sys.exit(embed(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3:]))


if __name__ == "__main__":
    main()
