# XenonDash (docs agent, format dense)

Dashboards X360 → natif Linux : `dash.xex`+`xam.xex`+modules XUI recompilés C++ (runtime ReXGlue dérivé `runtime/`), D3D natif Vulkan (`ngpu_core`), shaders traduits par `xenosrecomp/`, AppImage (Steam Deck).
Front : Kinect 2.0.13604 (`dashboards/2.0.13604.0-xam`), capteur Kinect natif, jeux recompilés. Blades/Metro reportés.
Reprise : ce fichier + `docs/REPRISE.md` ; `PLAN.md` et le reste à la demande.

Notation docs : `→` donne/puis ; ⚠ piège ; `?` hypothèse non mesurée ; ✓ fait ; ✗ absent/non fait ; `a/b{x,y}` = expansion ; adresses = invitées hex.
Écrire les docs dans ce style : faits, adresses, variables, causes ; pas de récit, pas d'intro/sommaire, pas de redite entre fichiers. Seul `README.md` = prose utilisateur.

## Règles

- Commits : `git -c user.name=Kurtisone -c user.email=104103601+Kurtisone@users.noreply.github.com commit`, messages FR, JAMAIS Co-Authored-By ni Claude-Session.
- Dépôt : aucun fichier Microsoft/jeu/firmware, clé, capture, shader traduit, binaire (`generated/ out/ work/ assets/` ignorés). Pas de clé fabriquée.
- Natif, zéro émulation : Xenia et `--gpu_plugin=xenos` = oracle seulement. Lecteur optique vide et muet.
- 1 branche `main`, 0 tag, 0 worktree permanent (isolé : `tools/xd worktree`, fin : `tools/xd sync`). Confirmer avant force-push/suppression/publication.
- Hypothèse mesurée avant annonce ; résultat visuel = capture regardée (journal seul insuffisant).
- Agents (`.claude/agents/`) : `xd-mecanique` (Haiku : build, test, banc, extraction, doc dictée), `xd-re` (Sonnet high : causes, RE) ; Opus si bloqué ; recherche large en lecture = `Explore` ; briefs courts (règles dans la définition) ; parent = plan, captures jugées, commits ; 1 build lourd max ; ✗ `pgrep -f`/`pkill -f`.
- Tokens : doc > 15 Ko (`kinect.md`, `xam_recompile.md`, `technique.md`) lue par section (`grep -n '^## '` puis lecture bornée) ou `grep` ciblé ; journaux/sorties de build filtrés (`tail`, `grep`, `tools/xd log`), jamais entiers ; captures : seulement celle à juger ; ✗ `generated/` `runtime/thirdparty/` en recherche large ; nouveau fait = 1 seul fichier (mémoire = préférences/décisions, pas état ni journal).
- ✗ toucher `work/ firmware/ ~/XenonDash` (données utilisateur) hors demande.

## `tools/xd <cmd>` (`help`, `<cmd> -h`)

| cmd | effet |
|---|---|
| `status` | git, branches, worktrees, empreinte runtime, disque, processus de test |
| `build` | runtime (+ codegen de tous les modules si `generated/inputs.sha256` absent) + Dashboard 13604-xam + éditeur d'avatar (`-avatar`, `AvatarEditor.xex` lié depuis les données) (preset `linux-amd64-relwithdebinfo`) |
| `runtime [--force]` | `tools/runtime.py ensure` |
| `appimage [--no-build]` | build + `make_appimage.sh` → `~/XenonDash/XenonDash-Kinect-deck.AppImage`, taille, sha256 |
| `test` | Python rapides ; `--suite` banc visuel ~4 min ; `--runtime` catch2 |
| `run [nom] --secs N --env K=V --keep` | Xvfb+lavapipe, copie des données, PNG |
| `png in out` | PPM/XWD → PNG (`tools/ppm2png.py`) |
| `log f` | résumé journal Deck : erreurs, gels, squelettes, présentations, Kinect/micros/lancements/modules |
| `kinect-check [args]` | `tools/kinect/kinect_probe.cpp` construit dans `out/kinect_probe` (défaut `check` ; `audio [s] [f.wav]`, `info`…), sans Dashboard |
| `clean` | processus de test, temporaires, `out/` de worktree |
| `sync` | exige arbre propre ; `push origin HEAD:main`, ff main local, purge branches/worktrees fusionnés |
| `worktree n` | worktree jetable + assets (hardlinks) + sous-modules |

`-q` (ou `XD_QUIET=1`) : sorties des outils dans `out/xd/*.log`, écran = 1 ligne + erreurs/fin si échec (défaut des agents). `--dry-run` : `build appimage run clean sync worktree`. À froid : runtime 3-10 min, codegen 2-6, Dashboard ~10. Requis : `dashboards/2.0.13604.0-xam/assets/` (hors dépôt).
`test` : 27 tests, dont `test_docs.py` (cohérence docs ↔ code) ; worktree : décodeur XEX emprunté à la copie principale.

## Carte

| fichier | contenu |
|---|---|
| `docs/REPRISE.md` | état, pièges majeurs, prochaine session |
| `PLAN.md` | décisions, phases, To-Do, risques |
| `docs/technique.md` | arbo, build, runtime, conteneur, portage, lancement jeux, contrôles, AppImage, Deck, versions |
| `docs/xam_recompile.md` | modules XAM/HUD/XUI, redirection, entrées, profil, avatar, `DASH_*`, ouverts |
| `docs/ngpu_core.md` | rendu natif, façades D3D, adresses, shaders, parité, `DASH_NGPU_*` |
| `docs/jeux.md` | bibliothèque, formats, recettes, recompilateur générique |
| `docs/kinect.md` | capteur, HLE, dashnui, squelette, voix, accès USB |
| `docs/banc.md` | test, diagnostic, tous les pièges |
| `docs/ghidra.md` | décompilation, symboles |
| `docs/historique/` | ARCHIVE (récits datés) : ✗ lire sauf besoin |
