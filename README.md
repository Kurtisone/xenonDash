# XenonDash

L'interface Kinect de la Xbox 360 sur votre PC Linux, avec vos jeux. Sans émulateur : le programme de la console est traduit une fois pour votre machine,
puis tourne directement.

> **Projet en développement** : tout ne marche pas encore.
> Non affilié à Microsoft. **Aucun fichier Microsoft ni aucun jeu n'est fourni** : vous utilisez les vôtres.

## Ce qu'il vous faut

- Un PC **Linux 64 bits** (ou un Steam Deck) avec une carte graphique compatible **Vulkan**.
- **16 Go de mémoire** conseillés, et de la place : environ 1 Go par jeu.
- La mise à jour système officielle **2.0.13604** de la console (dossier `$SystemUpdate` ou fichier `su20076000_00000000`, zippés ou non).
- Vos jeux. Un capteur Kinect (modèle 1414) est facultatif : la manette et le clavier suffisent.

## 1. Obtenir l'application

XenonDash tient en un seul fichier, `XenonDash-Kinect.AppImage`. Il n'est **pas proposé en téléchargement**, car il contient du code de la console traduit :
chacun construit le sien.

La construction demande aujourd'hui des connaissances techniques : il faut placer soi-même les fichiers de la console (dont `flash/xam.xex` et ses modules)
dans `dashboards/2.0.13604.0/assets/`. Ensuite :

```sh
git clone --recursive <adresse de ce dépôt> XenonDash
cd XenonDash
tools/xd doctor      # dit ce qui manque et comment l'ajouter
tools/xd appimage    # produit out/appimage/XenonDash-Kinect.AppImage
```

Détails (paquets à installer, construction dans un conteneur sur Steam Deck) : [docs/technique.md](docs/technique.md), section « Build ».

## 2. Lancer

1. Posez la mise à jour système **à côté** du fichier AppImage.
2. Rendez-le exécutable et lancez-le :
   ```sh
   chmod +x XenonDash-Kinect.AppImage
   ./XenonDash-Kinect.AppImage
   ```
3. Le premier lancement importe la mise à jour (et la demande s'il ne la trouve pas). Les suivants démarrent directement.

## 3. Ajouter des jeux

1. Copiez-les dans `~/XenonDash/Games` : ISO, paquet XBLA, Games on Demand ou dossier contenant `default.xex`. Ils ne sont jamais modifiés ; laissez-les là.
2. Dans XenonDash : **Game Library**, choisissez le jeu, **Play Game**. La touche **F6** relance la recherche de jeux.
3. La première fois, le jeu est préparé pour votre machine : **10 à 20 minutes** (prévoyez 4 Go libres, plus la taille du jeu si c'est une image).
   Une notification annonce qu'il est prêt : sélectionnez-le de nouveau.

## Où en est le projet

- **Marche** : menus, profil local, succès, Guide, avatars, réglages d'affichage (résolution, fenêtre ou plein écran), bibliothèque de jeux.
- **En cours** : les jeux (la compatibilité varie : Skate, Kinect Adventures!, les Trials et Crackdown sont en cours de mise au point) et les gestes Kinect.
- **Absent** : Xbox LIVE (achats, jeu en ligne), la voix en français, les anciennes interfaces de la console.

## Commandes

Toute manette courante fonctionne. Au clavier (entre parenthèses : clavier AZERTY) :

| Manette | Clavier | Manette | Clavier |
|---|---|---|---|
| **A** / **B** | `Entrée` / `Échap` | **X** / **Y** | `X` / `Y` |
| Stick gauche | `WASD` (`ZQSD`) | Croix | flèches |
| LB / RB | `Q` (`A`) / `E` | LT / RT | `1` / `3` |
| Start / Back | `P` / `Tab` | Guide | `G` |

`F11` : fenêtre ou plein écran. Sous Steam, **Back + Start** ensemble ouvrent le Guide.

## En cas de problème

| Problème | Essayez |
|---|---|
| L'application ne démarre pas | `APPIMAGE_EXTRACT_AND_RUN=1 ./XenonDash-Kinect.AppImage` |
| Écran noir | mettez à jour vos pilotes Vulkan, puis lancez avec `--regen-shaders` |
| Un jeu n'apparaît pas | vérifiez le dossier, puis **F6** |
| Autre chose | lancez avec `--diag` et joignez le fichier produit ; journaux dans `~/.local/share/xenondash/logs/` |

`--help` liste les autres options.

## Licence

**GPL-3.0** (`LICENSE`). Les fichiers importés et tout ce qui en est construit (application, jeux préparés) contiennent du code qui ne vous appartient pas :
**usage personnel uniquement, ne les partagez pas**.

## Crédits

Merci aux projets sur lesquels XenonDash s'appuie :

- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) de [Tom Clay](https://github.com/tomcl7) (BSD 3 clauses), dont `runtime/` est un fork indépendant (`runtime/LICENSE`).
- [Xenia](https://xenia.jp) (Ben Vanik et les contributeurs), fondation du runtime.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) et le [recompilateur de rexdex](https://github.com/rexdex/recompiler) : recompilation statique.
- [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (MIT), repris et modifié dans `ngpu_core/translator/` (`ngpu_core/translator/ORIGIN.md`) ; Skate1Native (GPL-3.0) pour un correctif.
- [OpenKinect / libfreenect](https://github.com/OpenKinect/libfreenect) : protocole du capteur Kinect.

Les bibliothèques de `runtime/thirdparty/` et `ngpu_core/translator/thirdparty/` gardent leurs auteurs et leurs licences.

## Développeurs

[CLAUDE.md](CLAUDE.md) (carte de la documentation), [docs/REPRISE.md](docs/REPRISE.md), [PLAN.md](PLAN.md). Les documents de `docs/` sont écrits en notation dense, pour des agents.
