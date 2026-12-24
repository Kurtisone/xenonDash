> **XenonDash** : ce dossier est le runtime de XenonDash (fork indépendant, origine et licences : `NOTICE` ; ex-dépôt `xenondash-sdk` fusionné avec son historique). Il n'est plus
> installé à part : `tools/runtime.py` le construit dans `out/runtime/` quand ses sources changent (voir `docs/technique.md`). Le texte ci-dessous est
> celui du projet d'origine (`NOTICE`), renommé mécaniquement : « SDK » y désigne ce même runtime ; ses
> liens de téléchargement, qui ne menaient plus nulle part, sont retirés. Ce runtime ne se construit que sous Linux.

> [!CAUTION]
> This project is in early development. Expect things to not work quite right and there to be significant changes and breaking public API updates as development progresses. Contributions and feedback are welcome, but please be aware that the codebase is still evolving rapidly.

# Runtime

Runtime converts Xbox 360 PowerPC code into portable C++ that runs natively on modern platforms.

Runtime is heavily rooted on the foundations of [Xenia](https://github.com/xenia-project), the Xbox 360 emulator. Rather than interpreting or JIT-compiling PPC instructions at runtime, Runtime takes a different path: it generates C++ source code ahead of time, an approach inspired by [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and [rexdex's recompiler](https://github.com/rexdex/recompiler).

# **Disclaimer**
Runtime is not affiliated with nor endorsed by Microsoft or Xbox. It is an independent project created for educational and development purposes. All trademarks and copyrights belong to their respective owners. 

This project is not intended to promote piracy nor unauthorized use of copyrighted material. Any misuse of this software to endorse or enable this type of activity is strictly prohibited.


# Credits

Auteurs, origine et travaux repris : section « Crédits » du [README de XenonDash](../README.md#crédits).
