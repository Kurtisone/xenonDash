# XenonDash : portage natif Linux des Dashboards Xbox 360

Recompile `dash.xex`, `xam.xex` et les modules XUI en C++ (runtime ReXGlue dérivé dans `runtime/`), rendu D3D natif (Vulkan, `ngpu_core`), livré en AppImage (Steam Deck).
Front actuel : Dashboard Kinect 2.0.13604 (`dashboards/2.0.13604.0-xam`), capteur Kinect natif, lancement de jeux recompilés. Blades et Metro reportés.
Lecture minimale pour reprendre : ce fichier, puis `docs/REPRISE.md` (état, pièges, prochaine session) et `PLAN.md` (To-Do). Le reste à la demande.

## Règles permanentes

- Commits : `git -c user.name=Kurtisone -c user.email=104103601+Kurtisone@users.noreply.github.com commit`, messages en français, JAMAIS de Co-Authored-By ni de Claude-Session.
- Aucun fichier Microsoft, de jeu, de firmware, clé, capture, shader traduit ni binaire dans le dépôt (`generated/`, `out/`, `work/`, `assets/` sont ignorés). Pas de clés fabriquées.
- Rendu natif, zéro émulation : Xenia et `--gpu_plugin=xenos` ne servent que d'oracle de comparaison. Lecteur optique vide et muet.
- Une seule branche `main`, aucune étiquette, aucun worktree permanent (travail isolé : `tools/xd worktree`, fin : `tools/xd sync`). Confirmer avant force-push, suppression, publication.
- Chaque hypothèse se mesure avant d'être annoncée ; un résultat visuel se vérifie par capture regardée, pas par le seul journal.
- Agents : Haiku pour le mécanique, Sonnet pour la rétro-ingénierie, Opus si bloqué ; rapports courts, attentes bornées ; un seul build lourd à la fois ; pas de `pgrep -f`/`pkill -f`.
- Jamais toucher `work/`, `firmware/`, `~/XenonDash` (données de l'utilisateur) hors demande.

## Commandes (`tools/xd <commande>`, `tools/xd help`)

| Commande | Rôle |
|---|---|
| `status` | git, branches, worktrees, empreinte du runtime, disque, processus de test |
| `build` | runtime puis Dashboard 13604 xam (cmake preset `linux-amd64-relwithdebinfo`) |
| `runtime` | `tools/runtime.py ensure` (reconstruit si `runtime/` a changé) |
| `appimage` | build + `make_appimage.sh` + copie `~/XenonDash/XenonDash-Kinect-deck.AppImage`, taille, sha256 |
| `test` | tests Python rapides ; `--suite` banc visuel (~4 min) ; `--runtime` tests du runtime |
| `run` | Dashboard sous Xvfb + lavapipe sur copie des données, capture PNG (`banc.py` pour piloter) |
| `png` | PPM ou XWD vers PNG (`tools/ppm2png.py`) |
| `log <fichier>` | résumé d'un journal du Deck : erreurs, gels, squelettes, présentations |
| `clean` | processus de test, temporaires, `out/` de worktree (`--dry-run`) |
| `sync` | fast-forward, poussée, nettoyage branches/worktrees ; vérifie une branche, zéro tag (`--dry-run`) |
| `worktree <nom>` | worktree jetable avec assets (liens physiques) et sous-modules (`--dry-run`) |

Compilation à froid : runtime 3-10 min, codegen 2-6 min, Dashboard ~10 min, AppImage ensuite. Assets importés requis (`dashboards/2.0.13604.0-xam/assets/`, absents du dépôt).

## Où trouver quoi

- `docs/REPRISE.md` : état, pièges coûteux, prochaine session. `PLAN.md` : décisions, phases, To-Do. `README.md` : utilisateurs (installation, contrôles).
- `docs/technique.md` : architecture, construction, AppImage, Steam Deck, état par version. `docs/compilation.md` : build, conteneur, banc visuel.
- `docs/xam_recompile.md` : XAM, HUD, XUI recompilés (Guide, profil, avatar, variables `DASH_*`). `docs/ngpu_core.md` : rendu natif, shaders, parité.
- `docs/jeux.md` : bibliothèque, recettes, recompilateur générique. `docs/kinect.md` : capteur, suivi de squelette, voix. `docs/ghidra.md` : décompilation.
- `docs/banc.md` : méthode de test, points d'arrêt, pièges complets.
- `docs/historique/` : ARCHIVE, ne pas lire sauf besoin (récits datés, correctifs et causes, anciens états ; `plan-2026-12.md`, `reprise-2026-12.md`, un fichier par doc).

## État courant (2026-12-01)

- AppImage Kinect validée sur le Steam Deck le 27/11 ; correctifs du 1er/12 (gel après connexion, Kinect Tuner, présentation Wayland, accès USB par ACL) à reverifier sur le Deck.
- XAM, HUD, éditeur d'avatar et 8+ modules XUI recompilés ; Guide, profils, bibliothèques fonctionnent ; Kinect Adventures! affiche son intro en mode titre.
- Capteur Kinect réel servi (30 i/s profondeur et couleur) mais le suivi de squelette ne produit aucun joueur : « 0 suivi(s) », vue Kinect noire.
- Prochaine étape : enquête sur ce qui alimente le suivi de squelette (réponses `PsCam` 25/33/35/36, paquet capteur, étalonnage, modèles de suivi), voir `docs/REPRISE.md`.
- À décider par l'utilisateur : `dashboards/2.0.13604.0-avatar/generated/` (code traduit versionné) ; archivage du dépôt `xenondash-sdk`.
- Tests rapides : `tools/xd test` (24 ; 2 échecs `RealSkate` dans un worktree, verts dans la copie principale).
