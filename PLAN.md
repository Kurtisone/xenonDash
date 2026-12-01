# Plan : les Dashboards Xbox 360 en natif Linux

Une version par interface, la plus récente : **Blades** 6770, **Kinect** 13604, **Metro** 17559, recompilées en natif (rendu D3D natif, XAM recompilé), livrées en AppImage,
capables de lancer des jeux recompilés. Aucun fichier Microsoft versionné. **Front actuel : Kinect 13604** ; Blades et Metro reportés. Reprise : [docs/REPRISE.md](docs/REPRISE.md).
Détail complet des phases et du To-Do (récit) : [docs/historique/plan-2026-12.md](docs/historique/plan-2026-12.md) (archive).

## Décisions

- Runtime ReXGlue dérivé dans `runtime/` (reconstruit seul par `tools/runtime.py`) ; XAM recompilé quand un `xam.xex` complet existe, sinon HLE (Blades 6770).
- Zéro émulation : GPU en rendu natif (`ngpu_core`) ; un jeu sans rendu natif est refusé ; Xenia et le plugin `xenos` servent d'oracle de comparaison seulement.
- Lecteur optique vide et muet (simulation supprimée) ; les jeux passent par le dossier de jeux (`~/XenonDash/Games`).
- Licence GPL-3.0 ; binaires recompilés = usage personnel, jamais publiés.

## Phases (état)

P0 multi-versions, P1 contenu STFS, P2 chaîne de portage, P5 lancement des jeux, P6 AppImage, P7 rendu natif Kinect : **faits**. P4 XAM recompilé et P8 recompilation
à la demande : **faits en grande partie**. P3 Blades : en partie, reporté. Références : [technique.md](docs/technique.md), [xam_recompile.md](docs/xam_recompile.md),
[ngpu_core.md](docs/ngpu_core.md), [jeux.md](docs/jeux.md).

## To-Do (Kinect 13604), par priorité

Légende : [x] fait, [~] en cours ou à vérifier sur le Deck, [ ] à faire.

- [~] **Suivi de squelette** : le Deck affiche « 0 suivi(s) » malgré 30 i/s de profondeur ; vue Kinect noire, Hand Tracking du Tuner. Enquête : [REPRISE.md](docs/REPRISE.md), « Prochaine session ».
- [~] **Deck, AppImage du 1er/12** : gel après connexion corrigé, Kinect Tuner des réglages, accès capteur sans udev (ACL) : à valider en Mode Bureau et Mode Jeu.
- [~] **Avatar** : vrai éditeur `AvatarEditor.xex` recompilé, validé au banc ; à vérifier sur le Deck. Reste : Marketplace, branches `0x920E7EC0`/`0x92231D1C`, Family Settings, profil de la seule manette 2.
- [ ] **Toast « signed out »** absent : la déconnexion ne passe pas par l'étape XAM qui met le toast en file ; chercher l'autre chemin (pas dans les `XN_`).
- [ ] **Interface Xbox** : bouton Achievements du hub ; texte de boîte figé (`XuiTextElementSetText`) ; `XamIsUIActive` encore au HLE pour les relances de la boîte de résolution.
- [ ] **Profil** : `XamUserReadProfileSettings(Ex)`/`Write` vers XAM (image du joueur absente en lecture par XAM).
- [ ] **Succès** débloqués par un titre, notifications `XN_` de déblocage.
- [ ] **Résolutions** : le mode choisi est annoncé, le rendu reste en 1280x720 (32:9 reporté).
- [ ] **Médias** : lecture d'un média ; sources Computer, Portable Device, Current Disc ; lecteur optique réel `\Device\CdRom0`.
- [~] **Jeux** : Kinect Adventures! affiche intro et copyright (menu : attend un joueur suivi) ; reste Trials Fusion (image noire), Crackdown (recette dédiée), ISO/GOD réels.
- [ ] **Audio Kinect** (micros, commande vocale « Xbox ») : hors de portée sans firmware `audios.bin` réel ([kinect.md](docs/kinect.md)).

Reportés à la demande de l'utilisateur : Blades (6770), Metro (17559).

## Risques

Lavapipe se fige sur certaines transitions (tester sur le Deck) ; exceptions C++ du Dashboard fatales (`RtlUnwind` absent) ; stubs du runtime à auditer ; temps et disque
de la recompilation d'un jeu.
