# Archive : jeux.md (récit et correctifs datés)

> Archive, ne pas lire sauf besoin. L'état courant est dans `docs/jeux.md`.

**Kinect Adventures! (4D5308ED, XDK 2.0.11775.3), état au 30/11** : génération sans recette jusqu'à un jeu natif qui démarre (`ngpu_core on`, `D3DDevice captured`, ≈ 80 vues/s du fil de rendu, 4 026 shaders servis). Étapes ajoutées pour y arriver :
références D3D `kinect-4802` / `kinect-11775` (`tools/d3d_signatures/references.toml`) ; `Default.xex` trouvé sans tenir compte de la casse (`find_xex`, lien `default.xex` dans les caches extraits) ; boucle de réparation de la compilation
(`recipe_build.py`, identifiants `sub_XXXXXXXX` non déclarés : ajout aux fonctions utilisateur et aux en-têtes `xdgame_funcs.N.h`, 4 passes au plus) ; crochets sur les constructeurs de shader « en place » (`CreateVertexShaderInPlace` /
`CreatePixelShaderInPlace`, le jeu construit l'objet dans sa propre mémoire) ; patch XenosRecomp 0012 (shader invalide ou refusé par DXC écarté sans faire tomber le cache, `kill` de vertex shader omis, interpolants Normal/Tangent/Binormal/Color2+
aliasés, booléens sans nom lus dans `g_Booleans`, compteur d'entrées exact). Les shaders manquants sont consignés dans `missing_shaders/` puis servis à la construction suivante (3 245 collectés ; 31 restent refusés dont 6 par DXC).
Mise à jour 30/11 (suite) : **plus aucun des 3 245 shaders collectés n'est refusé** (contrôle d'en-tête exact : un pixel shader sans interpolant a 8 octets après `Shader`, pas 12 ; emplacements Vulkan `POSITION2/3` = 20/21, côté XenosRecomp et `ngpu_core`).
Le repli audio silencieux n'était pas cadencé (`audio_silent_realtime`, désormais activé dans `games/_generic/runtime.toml`) : sans périphérique ALSA le moteur ne rendait que 10 trames puis le jeu attendait l'audio ; avec la cadence il charge ses shaders et dessine.
`ngpu_core` gère la primitive 8 (liste de rectangles, 3 sommets par rectangle, 4ᵉ = v1+v2−v0 sur les champs flottants). Les dessins « primitive 8 / objet shader jamais créé » restants sont ceux du `Clear` interne de D3D (objet shader interne vide) : du bruit.
**Résultat (30/11) : le jeu affiche son intro en natif.** La cause du « rien affiché » : le jeu appelle la fonction interne de `Resolve` (`0x82C3BD90`, texture r8, point de destination r9) directement depuis huit fonctions, l'enveloppe publique (`0x82C3CED8`) seulement depuis trois ; sans `Resolve`
vu, aucun tampon avant. Les deux sont maintenant crochetées (`ResolveInner`, rôle validé de la famille `kinect-11775`, l'appel imbriqué dans l'enveloppe n'est pas compté deux fois). Résultat : 7 résolutions par image, première image 1280x720, ≈ 44 vues/s sous llvmpipe ;
captures : logo brodé « Microsoft Game Studios » (tissu texturé) puis « (C) 2010 MICROSOFT CORPORATION. » (vidéo d'intro `Adventures101.usm` décodée par le jeu). Autres corrections de la série : objets shader inconnus portant un conteneur enregistrés au dessin ;
liens `D:` / `GAME:` en majuscules (le SDK récent compare les liens en respectant la casse) ; trace `XD_NGPU_TRACE=1` enrichie (paires de shaders dessinées, décompte dessins/effacements/résolutions par `Swap`).
**SDK** : l'ancien `sdk/` (14/11) plante au bout d'une minute dans `InputSystem::RefreshDevices` (course entre fils, déjà corrigée dans `third_party/xenondash-sdk` depuis le 22/11) ; la construction a été validée avec un SDK reconstruit à part (`cmake --preset linux-amd64`,
préfixe séparé, `XD_SDK=<préfixe>`). Il faut réinstaller le SDK à jour dans `sdk/` (procédure REPRISE). *(Caduc depuis le 1er/12 : runtime dans `runtime/`, reconstruit automatiquement, voir technique.md.)*
**Kinect (30/11, soir)** : le jeu reste sur l'écran de copyright parce que son menu n'est piloté que par la Kinect (aucune entrée manette, `-NOCAMERA` ne change rien). Quatre défauts du SDK retenaient la bibliothèque NUI du jeu, corrigés sur la branche `xam-content-openfile` du sous-module `xenondash-sdk` :
`XamContentOpenFile` (montage des paquets STFS `Database.xmplr` et `NuiIdentity.bin.be`), messages XAM `0x2C009` / `0x2B004` / `0x2B001` acceptés (`0x2C00C` reste en échec voulu : le jeu retombe sur ses valeurs par défaut), `ObCreateObject` en échec propre,
`ObDereferenceObject(0)` sans effet (il fermait le handle de la vidéo d'intro et faisait afficher l'erreur « disque sale »). Résultat : NUI initialisée, le jeu interroge l'angle du capteur (`XamNuiCameraElevationGetAngle`) en boucle. Il manque un capteur : relier `PsCamDeviceRequest` à `common/src/kernel_kinect.cpp`
(capteur réel ou relecture d'enregistrement) et implémenter `LDICreateDecompression` / `LDIDecompress` (LZX des exemplaires de squelette).
Reste : menus et jeu (profil, Kinect : `XamAvatarManifestGetBodyType`, `NetDll_getsockopt`, message XAM `0x2B001` en stub), audio réel, jeu complet à vérifier sur machine avec GPU et son.
**Mode titre (XAM 13604 recompilé dans le processus du jeu), 30/11 au soir** : quatre causes de blocage trouvées et corrigées, chacune prouvée au débogueur.
1. *Gel après 7 images* : corruption du tas (mutex `lp_fence` de lavapipe écrasé, double libération) par deux fils pilotant deux périphériques D3D (`4004BC80` affichage, `400B5E80` NUI, plus `41F06C80`)
   à travers les globales de la façade générique. `front.cpp` : un enregistrement par périphérique (`DeviceRec`, `g_rec_mutex`), le travail des périphériques sans `Swap` rendu avant l'image
   suivante (`Frame::before`), borne de 256 Mo ; le crochet `Swap` et `GpuBeginShaderConstantF4` passent le périphérique ; le GPU nul publie la fence de chacun.
2. *Écran noir, fil principal dans `sub_82AFB5F8`* (`while (!XNetGetTitleXnAddr()) Sleep(100)`) : le jeu démarre XNet par `XexGetProcedureAddress(xam.xex, 80)` (`sub_82D8B350`) ; le noyau du SDK
   rendait le relais HLE (stub) au lieu de l'export de XAM recompilé. Mode titre : `XexGetProcedureAddress` sur xam.xex rend l'export recompilé (`TitleXamProcedureAddress`, `kernel_stubs.cpp`).
3. La pile XNet de XAM restait dans son état 6 : sa minuterie de 200 ms (`KeSetTimerEx(xnet+0x28, -200 ms, 200, DPC xnet+8)`) ne battait pas, l'accroche passait le KDPC comme routine **APC**
   à `XTimer::SetTimer`. `kernel_timers.cpp` : à l'échéance le DPC est mis en file (`KeInsertQueueDpc`, fil de répartition du noyau), pour `KeSetTimerEx` et `KeSetTimer`.
4. Toujours l'état 6 : la machine d'états (`sub_8192CEF0`, états 1 et 6) attend le bit `0x10000` de `NicGetLinkState` (état du lien déterminé, masqué par `XNetGetEthernetLinkStatus`). Rendu : `0x10000`
   (déterminé, pas de lien) ; XNet passe à l'état 0, drapeaux `0x80000011`, `XNetGetTitleXnAddr` = ETHERNET | TROUBLESHOOT, comme une console sans câble.
Aussi : rôle facultatif `InsertCallback` (`d3d_match.py`, famille `kinect-11775` : `0x82C25480`, appelé par la NUI du jeu `sub_82D24290`), relayé par le GPU nul générique (fil `native-gpu-callbacks`) ;
avant, un seul rappel inséré, jamais appelé. **État observé** : boucle principale du jeu (`sub_82B05620`), environ 60 images/s présentées, capteur réel à 30 i/s (profondeur et couleur),
inclinaison -25° puis 0°, NUI qui tourne (≈ 90 rappels GPU/s), boîte de démarrage du HUD fermée, `XN_SYS_UI` revenu à 0. **Mais l'image reste noire** : un seul dessin plein écran par image
(vs `3EA3E5DD863CF47C`, ps `788DFF622882F233`), image du jeu noire avant la composition du HUD (vérifié au débogueur), ni logo ni copyright.
**Blocage suivant, non résolu** : la tâche de la boucle principale (objet `0x417DFA00`, vtable `0x82247198`, mise à jour `sub_82A39248` → `sub_82C4BE18` → `sub_82C5BCE8`) n'avance pas. Les imports
XAM scrutés (≈ 15 s) : `XamUserGetDeviceContext` (utilisateurs 0 à 3 → `0x8007048F`, aucun profil connecté en mode titre), `XamXStudioRequest` (`0x1004` → E_FAIL, outil Kinect Studio absent),
`XamNuiCameraTiltGetStatus`. Pistes : (a) le travail GPU de la NUI n'est pas relu (`ReadResolvedNow` du Dashboard) : la façade générique rend ce travail au `Swap` suivant, après que les rappels
ont été appelés, la NUI lit donc une mémoire périmée ; il faut rendre le périphérique NUI au point du rappel et relire ses Resolve (pavage, boutisme) avant de mettre le rappel en file ;
(b) aucun profil connecté (le mode HLE en avait un ; l'intro s'affichait alors) ; (c) textures 1D ignorées (`dimension 0 format 24/25/26/6`).
**Suite (30/11, nuit) : intro, écran « espace de jeu » et copyright affichés en mode titre.** Cause de l'image noire, prouvée au débogueur : un fil du jeu
(`sub_82C87A10`) attend par `NtWaitForMultipleObjectsEx(WaitAny)` son écouteur de notifications de XAM et deux événements. L'écouteur est un objet que XAM recompilé
crée par `ObCreateObject` / `ObInsertObject` (`sub_8187D9A8`, type `0x81BE1014` « Notf », handle `0xF9000040` de `kernel_ob.cpp`) ; le SDK ne connaît pas ces handles et
rendait `0xC000000D` sans attendre, environ 2 700 fois par seconde : le jeu ne lisait aucune notification et ne quittait pas son chargement (dernier fichier ouvert :
`AvatarAssetPack:\`). `kernel_ob.cpp` sert maintenant `NtWaitForSingleObjectEx` et `NtWaitForMultipleObjectsEx` pour ses handles comme le noyau de la console :
l'objet attendu est celui du champ `DefaultObject` du descripteur de type (+0x14 : décalage dans le corps s'il est positif, ici l'événement à corps + 0xC ; adresse
d'un objet global sinon). Résultat : logo « Good Science », écran « espace de jeu » (silhouettes devant la télévision), puis « (C) 2010 MICROSOFT CORPORATION. »,
où le jeu attend un joueur Kinect (comme en HLE).
Profil : `session.txt` (`xuid0=<XUID>` dans `~/.local/share/xenondash/xam/`, écrit par le Dashboard au lancement) est lu en mode titre et `XamUserLogon` rejoué dans
XAM recompilé (`[session] connexion rejouée … 0x00000000`) ; `XamUserGetSigninInfo(0)` réussit. `XamUserGetDeviceContext` échoue toujours : c'est la table des
périphériques vocaux de XAM (`sub_818AD508`, `XVoicedSendVPort`), vide sans casque, normal ; le HLE du SDK rendait un succès pour l'utilisateur 0.
NUI et GPU : `InsertCallback` rend désormais, avant de mettre le rappel en file, le travail soumis avant lui (périphérique appelant et périphériques sans `Swap`) et relit
ses Resolve en mémoire invitée (pavage, endianness de la texture de destination, comme `NuiResolved` du Dashboard) ; le fil appelant attend. Kinect Adventures! insère
ses rappels (`82D23FF8` type 1, `82D1F6C8` type 0) sur le périphérique d'affichage juste après le `Swap`, sans travail entre deux : rien à rendre. Seules deux relectures
au démarrage (64x30, `0x14D40000`, appel `82D4C700`, périphérique `41F06C80`) : avec le rejeu `rec3` (aucun squelette suivi, voir kinect.md) la NUI du jeu ne lance
pas de travail GPU par image ; à valider avec une personne devant le capteur réel (ou `rec4`). Textures : `k_16` et `k_16_FLOAT` (images de profondeur) ajoutées à
`ngpu_core`.
**1er/12** : `ngpu_core` lit les textures **1D** (largeur sur 24 bits, rangée unique non alignée sur 32, toujours linéaires, sans mips empaquetés, comme
`GetGuestTextureLayout` du SDK ; échantillonnées comme une 2D d'une rangée, comme le fait XenosRecomp) et **`k_DXT3A_AS_1_1_1_1`** (format 61 : blocs 4x4 de
8 octets, 4 bits par texel, bit 3 = R, 2 = G, 1 = B, 0 = A comme `pixel_formats.xesli`, développés en RGBA8). Ces dernières sont la pyramide d'images de la NUI
(160x120, 640x240…), plus rejetées. Restent ignorées quelques 1D plus larges que 16 384 (formats 6 et 26, constantes visiblement périmées ; le SDK ignore lui aussi
les 1D au-delà de 8 192). L'hypothèse « masque DXT3A ignoré = titres superposés » est **réfutée** : la superposition persiste avec ces textures.
**Vidéo en flux** : le budget de 5 ms par image des mises à jour de texture différait des plans Y/U/V/A de la vidéo (2048x1024, réécrits à chaque image, deux jeux
alternés) : plans de trames différentes, fond noir et fantômes. Une texture réécrite dans les 8 dernières images n'est plus différée (`Texture::upload_frame`) ;
mesuré : les 8 plans téléversés à chaque image, aucun report sauf l'atlas de glyphes, intro et dessin de la pièce cohérents.
**Superposition des textes de l'écran « espace de jeu »** (« CLEAR YOUR PLAY AREA! », « IF SPACE ALLOWS, PLAY SIDE-BY-SIDE! » mêlés), cause établie côté
rendu : chaque image fait 3 dessins (vs `3EA3E5DD863CF47C` : vidéo `C42B0F227AE6FB55`, puis deux textes `5F942217C3D6625A` en sommets en ligne, un quadrilatère par
glyphe pris dans un atlas `k_8` 1024x1024 écrit par le processeur), **sans aucun effacement ni Resolve avec effacement** (traces `DASH_NGPU_CLEARLOG=1`,
`DASH_NGPU_DRAWTEX=<s>` + `DASH_NGPU_DRAWTEX_VERTS=1` ; les 10 appels de `Clear` du jeu passent tous par la fonction crochetée, pas de chemin interne comme pour
`Resolve`). Le plan A de la vidéo est nul hors des traits de la pièce (vidé) : la vidéo est un calque transparent, et les textes des images successives
(animations d'échelle) s'accumulent dans la cible couleur, qui garde son contenu d'une image à l'autre comme l'EDRAM. Non tranché : ce que montre la console
(même accumulation, ou EDRAM réécrite entre deux images par un autre périphérique, NUI ou HUD de XAM) ; à comparer avec un oracle ou une capture de console.
Shaders NUI encore refusés par DXC (`254D11F9618BF423`, `474372609840CE90` : `i16` non déclaré, `&&` sur des vecteurs) : 2 dessins de segmentation NUI ignorés.
**Démarrage de la NUI du jeu** (« absent 1 fois sur 3 ») : **non reproduit** sur la construction courante, 19 lancements sur 19 avec capture du périphérique
(`41F06C80`/`41FD6C80`), plus de 1 000 rappels GPU et relectures : traces actives ou non, processeur limité à 3 puis 2 cœurs (`taskset`), 12 fils de charge, sans
`session.txt`, arrivée du capteur retardée de 10 s (`DASH_KINECT_ARRIVAL_DELAY_MS`, diagnostic : la NUI est capturée avant l'arrivée, l'hypothèse « titre plus
rapide que XAM » est réfutée). Machine d'états du capteur dans XAM (`0x81C2B2A4`) 0→1→3→7→8→9→10→11→12 à chaque fois. Les échecs observés datent des
constructions antérieures à `a636834` / `13d88a7` (journaux effacés par la reconstruction sur place) : cause non prouvée, à revérifier avec le capteur USB.
**Sans capteur** (`DASH_KINECT=0`) : XAM affiche « Kinect — This game requires a Kinect Sensor » (Exit Game), puis « Exit To Dashboard » (Yes/No), comme la console.
Yes : XAM appelle son propre `XamLoaderLaunchTitleEx` (lr `0x9010F510`), `XamAppUnloadStack`, `ExTerminateTitleProcess` puis `XexLoadExecutable("\SystemRoot\dash.xex")` ;
`ExTerminateTitleProcess` était un stub et le jeu continuait (copyright). Désormais, en mode titre, le titre est terminé au chargement suivant (`dash_launch.cpp`,
`TitleModeLoadAfterTermination`) : session écrite, processus terminé (code 0), le superviseur relance le Dashboard. Un autre exécutable que le Dashboard n'est pas
pris en charge (journalisé, retour au Dashboard). Hors mode titre (Dashboard, éditeur d'avatar), `ExTerminateTitleProcess` ne fait rien, comme avant.
Non-régression du Dashboard (variante `-xam` reconstruite avec ces changements de `common/` et `ngpu_core`, rendu natif lavapipe, 60 s) : canal Welcome affiché, aucune erreur.
Le 1er/12 : `banc_suite.py` sur la variante `-xam` reconstruite : **OK**, 10 points de contrôle identiques aux références, 0 ligne `[error]` (un premier passage KO venait
d'un `session.txt` laissé par un essai de Kinect Adventures! : profil déjà connecté au démarrage ; à effacer avant le banc). Skate sur recette, reconstruit (`59320b0a…`)
contre la construction du 24/11 (`be450851…`), 60 s, mêmes touches : mêmes écrans jusqu'à « Choisir skateur », même cadence (≈ 9,7 i/s sous lavapipe pendant une
compilation), mêmes journaux. Skate en mode générique était refusé (« décalages du périphérique non lus : pixel_shader ») depuis l'ajout de la famille `kinect-4802` :
`SetPixelShader` y a le même score que `skate-5632` mais un contrôle en échec ; à égalité, `d3d_match.py` retient désormais la famille dont les contrôles passent.
Skate générique reconstruit (`89e1d3ca…`, 1 007 s) : 1er lancement image noire faute de shaders (142 collectés), puis `--stages shaders,compile` et 2e lancement :
menus natifs (« Attention : aucun profil skate trouvé »), aucun dessin ignoré, ≈ 6,6 i/s contre 9,7 sur recette (pas de mesure générique antérieure pour comparer).
Le jeu en zone ouverte (flux de textures) n'a pas été atteint au banc.
Outils de diagnostic employés (hors dépôt) : préchargement `PR_SET_PTRACER_ANY` pour attacher gdb, lecture de `/proc/<pid>/mem` (mémoire invitée à `0x100000000`), points d'arrêt Python gdb
sur `dash::xamredir::CallModuleImport` (décompte des imports) et sur `XNotifyGetNext` de XAM (`sub_8187DA88`).

