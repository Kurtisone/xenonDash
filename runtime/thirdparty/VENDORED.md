# Sources copiées (ex-sous-modules)

Seuls les fichiers lus par la construction sont gardés, non modifiés ; licence d'origine conservée dans chaque dossier.
Mise à jour : recopier les mêmes fichiers depuis le commit amont, puis mettre à jour ce tableau.

| dossier | amont | commit | licence | fichiers |
|---|---|---|---|---|
| `libmspack/` | https://github.com/kyz/libmspack.git | `305907723a4e7ab2018e58040059ffb5e77db837` | LGPL 2.1 (`libmspack/COPYING.LIB`) | `libmspack/mspack/{lzxd.c,lzx.h,system.h,mspack.h,macros.h,readbits.h,readhuff.h}`, `COPYING.LIB`, `AUTHORS` |
| `o1heap/` | https://github.com/pavel-kirienko/o1heap.git | `388a73fd9007300e5130c5fe352d9ce3288b6dde` | MIT (`LICENSE`) | `o1heap/{o1heap.c,o1heap.h}`, `LICENSE` |
| `utfcpp/` | https://github.com/nemtrif/utfcpp.git | `63d64de49fd6b829f7c8694df5ab2ee625cb7134` | Boost 1.0 (`LICENSE`) | `source/utf8.h`, `source/utf8/*.h`, `CMakeLists.txt`, `utf8cppConfig.cmake.in`, `LICENSE` |

LGPL : `mspack` reste une bibliothèque statique distincte (`thirdparty/CMakeLists.txt`), sources ouvertes dans ce dépôt ; la conversion vers GPL ≥ 2 (LGPL 2.1 §3) couvre la licence GPL 3 du dépôt.
