# Archive : xam_recompile.md (récit et correctifs datés)

> Archive, ne pas lire sauf besoin. L'état courant est dans `docs/xam_recompile.md`.

## 2. Paliers

| Palier | Fait | Aujourd'hui |
|---|---|---|
| A | XAM décodé (`xex_rekey.py`, `xexinfo`), codegen module, projet 13604-xam. Correctifs : flash montée avant XAM, XAM dans le processus système (`RtlEnterCriticalSection` plantait), `IoDismountVolumeByName` = succès (boucle de 8,3 M de lignes) | en place |
| B | Cause du hub noir : tables de fonctions de XAM superposées à dash.xex ; `xam_unimpl_patch.py` | corrigé par C |
| C | `function_table_base`, `PPCImageInfo::table_base`, contrôle de recouvrement en adresses physiques (`GuestRangesOverlap`), `ReserveImageAlias` | en place (tas séparés depuis N3) |
| D | Hub affiché avec XAM : `ObReferenceObjectByName` lisait mal l'`ANSI_STRING` (voir correctifs) | corrigé dans `common/` |
| E | Mécanisme de redirection des imports (`dash_xam_redirect`), `XGetVideoMode` via XAM | en place ; liste étendue en N4 |
| F | `XamShowMessageBoxUI` acceptée (`0x3E5` au lieu de `0x65B`) : 9 blocages de l'initialisation de XAM levés (voir correctifs) | en place |
| G | `XeCryptRandom` constant → boucle de la 0xFA ; `hud.xex` recompilé (module `dash_hud`) ; imports du HUD vers XAM ; `DeviceAuth` neutralisé | HUD chargé et vivant |
| H | Manette virtuelle `XInputd*` ; plantages sporadiques (en-tête d'événement périmé, `XThread` détruit trop tôt) | en place, 20 démarrages sans SIGSEGV |
| N2 | Rendu natif du HUD (boîte de message par-dessus le hub) | en place |
| N3 | `vk` et `createprofile` recompilés (huit modules) ; tas 0x8/0x9 séparés ; `regen_xam_modules.py` | en place |
| N4 | Création de profil, connexion, premier lancement sans profil, par XAM recompilé et pilote STFS local | en place |
| N5 | Boîtes du HUD appelables depuis l'hôte (`dash_xam_hud_ui.{cpp,h}`, thread invité unique, file sérialisée) ; progression de construction (`DASH_TEST_BUILDBOX`) | socle en place ; toasts, `XuiTextElementSetText` (ordinal 867) et `XamShowAchievementsUI` non faits |
| Guide (20-26 nov.) | Chaîne d'ouverture du Guide, strings localisées, boîte « Unrecognized Disc » retirée | le Guide s'ouvre (section 5) |

## 3. Correctifs et causes

### Noyau et runtime (`common/`, `dashboards/2.0.13604.0-xam/`)
| Correctif | Cause |
|---|---|
| `ObReferenceObjectByName` (`kernel_stubs.cpp`) | le runtime lit l'`ANSI_STRING` comme une chaîne C et n'écrit pas `*objet` en échec : `sub_81883CB8` déréférence `0xBEBEBEBE` ou un objet ancien, ce qui libère le handle du thread du Dashboard (`~XThread` dans `ExCreateThread_entry`, `pthread_cond_destroy` bloqué : hub noir). Échec : `*objet = 0`, `STATUS_OBJECT_NAME_NOT_FOUND` |
| `UsbdBootEnumerationDoneEvent` type 0 (`FixKernelVariables`) | créé en type 1 (auto-réarmement) : le premier fil (`sub_81872180`) consomme le signal ; `sub_81879B58` attendait `0x30000254` |
| `DrvGetContentStorageNotification` = `0xC0000001` | stub à r3 inchangé : `sub_8185C5E0` bouclait à 100 % CPU |
| minuteries invitées (`kernel_timers.cpp`) | `KeSetTimerEx`/`KeCancelTimer` stubs, objet `0x81BFB6F0` (type 9) refusé par `GetNativeObject` : `sub_81890DE8` recevait `0xC000000D` en boucle ; `KeSetTimerEx` transmet le DPC |
| garde audio (`kernel_audio_guard.cpp`) | `AudioSystem::SubmitFrame` avec client nul pendant une désinscription ; `XAudioGetDucker*` stubs (f1 = 1.0, SIGFPE `sub_81BAB930`) |
| `ObCreateObject`/`ObInsertObject`/`ObReference(Handle)` (`kernel_ob.cpp`) | stubs : `sub_8187D9A8` (type `'Nfto'`) recevait un objet nul, l'application 0xFD échouait. Corps jamais libéré |
| `XboxHardwareInfo.Flags |= 0x200` | `sub_818A2F90` (HUD) n'est planifiée que si le bit est posé (valeur `0x220`) |
| `KeGetCurrentProcessType` = 2 pour XAM | XAM existe en une instance, système ; l'état « titre » (id 238, tas de classe 0) n'existe pas |
| `XeCryptRandom` (`kernel_random.cpp`) | le runtime fait `memset(0xFD)` : le tirage par rejet de `sub_81A71EE8(0, 0x89ABCDEF)` bouclait (156 024 appels en 30 s) ; ce n'étaient pas les clés |
| `HalGetPowerUpCause` octet 4 bit 0 = 0 ; `XexLoadExecutable` = 0 | `sub_81892A60` lit `0x81BFB854+4` : bit à 1 = `VdDisplayFatalError` `0x12348` (lr `0x81872278`) ; `STATUS_DLL_NOT_FOUND` `0xC0000135` fatal en `sub_8187A038` (`0x12247`, lr `0x8187A2F8`) |
| `NicGetLinkState`, `MtpdGetCurrentDevices` | stubs à r3 aléatoire : boucle réseau du HUD. `NicGetLinkState` : ne JAMAIS écrire par r4 (r4 hérité), r3 = 0 seulement |
| `XeKeysGetStatus` | sortie `*r3 = 0x4` (`DASH_XEKEYS_STATUS`) : à 0, XAM ouvre la boîte « Game Error » ; à `0xC`, le fil du HUD ne démarre pas |
| `kernel_event_guard.cpp` | XAM réutilise la mémoire d'objets sans `KeInitializeEvent` : signature `REX\0` périmée, `KeResetEvent` plante (`sub_81890650`) |
| `ObReferenceObject`/`ExCreateThread`/auto-déréférencement (`kernel_ob.cpp`) | `ObReferenceObject` stub, drapeau `0x80` sans référence, `XThread::Exit` libère avant `Thread::Exit` : `XThread` détruit trop tôt. Fuite de quelques centaines d'octets par fil |
| `VdSetSystemCommandBuffer`, `VdQuerySystemCommandBuffer` (`kernel_video.cpp`) | stub journalisé 371 443 fois ; l'interrogation sans pause tenait un fil à 100 % |
| `game:` / `\Device\CdRom0` | `GAME:` → `\Device\CdRom0` (posé par XAM) pendait : `game:\flash\<nom>` échouait une fois sur deux ; CdRom0 monté sur un dossier VIDE ; runtime `766678d`, `0bc075f` : liens sensibles à la casse |
| `XamPackageManagerGetExperienceMode` = 0 | stub à r3 résiduel ; vers XAM pour « Customize Avatar » seulement (`DASH_XAM_EXPERIENCE_REDIRECT=1` : partout, ouvre `AvatarEditor.xex` au démarrage) |
| `XamIsIptvEnabled` (export 1301, `RETAIL_FLAGS & 0x1000`) | le stub laissait r3 ; `EcoMediaroomEnabled` ajoutait un emplacement Mediaroom vide dans My Xbox |
| `XamLoaderGetDvdTrayState` sans argument (`sub_81884580`) | l'ancien prototype écrivait 2 par r3 dans la vtable de l'Async Loader : appel nul dans `sub_922AA018` (lr `0x922AA0D8`) ; trouvé par point d'arrêt matériel |
| `MmDoubleMapMemory`/`MmUnmapMemory` | vrai double mappage (`Memory::MapAlias`/`UnmapAlias`) |
| `NetDll_WSAStartupEx` = `NetDll_WSAStartup` | `signin.xex` l'appelle par `XexGetProcedureAddress(xam, 36)` ; le stub rendait 2 : « temporarily unavailable, 80004005 » |
| `Rtl*String`, `ObTranslateSymbolicLink`, `NtOpenSymbolicLinkObject`, `XeKeysObfuscate`, `StfsCreateDevice`, `XeCryptMd5`, `Ex*XConfigSetting` | création de profil (voir ci-dessous) |
| RMW XConfig (`kernel_xconfig.cpp`) | `ExReadModifyWriteXConfigSettingUlong` part de la valeur du runtime : Getting Started effaçait le bit `0x40` « console configurée » et déconnectait les profils |
| Réglages persistants (`kernel_xconfig.cpp`, `kernel_stubs.cpp`) | XConfig 3 (utilisateur, dont langue 3/9, `RETAIL_FLAGS` 3/0xC : Welcome masqué, horloge 24 h, effets sonores, niveaux de référence 3/0x29), 4..7 (console : arrêt auto 7/2, lecture auto 7/6) et fuseau 3/1..7 écrits par `ExSetXConfigSetting`/`ExReadModifyWriteXConfigSettingUlong` vont dans `<game_data_root>/xconfig.toml` (table `[xconfig]`, clé `<catégorie>_<réglage hexa>`, octets en hexa ; fusion avec le fichier, renommage atomique ; une valeur égale à la valeur par défaut n'est pas écrite ; supprimer une ligne rend le défaut). Les catégories 1 et 2 (sécurisées, statistiques) restent en mémoire. La langue de l'interface vient de `XamGetLanguage` (HLE, `dash::xconfig::Language()` = 3/9 persisté, 1 sans fichier) et de `XGetLanguage` (redirigé vers XAM par défaut) : avant, le HLE rendait toujours 1 et la langue choisie était perdue même quand le réglage était gardé. Non couvert : date et heure (horloge de l'hôte), région (grisée), Remote Control (aucune écriture observée), Family Settings (code d'accès non pilotable au banc), réglages par profil (`XamUserWriteProfileSettings` : binaires seulement, utilisateur 0) |
| Fuseau horaire (`kernel_xconfig.cpp`, `host_timezone.h`, `timezone_table.h`) | XConfig 3/1..7 depuis l'hôte, table cherchée dans l'image de tout Dashboard ; noms vides en 17559 (ils font planter Clock) |
| Trap non fatal (runtime `function_dispatcher.cpp`, `f2c7948`) | appel indirect invité vers 0 avortait le processus (sortie de Game Library) ; journal borné, `r3 = 0` |
| Journal sans `[error]` (runtime `dec33681`) | périphériques/modules absents, XLIVEBASE hors ligne : un avertissement par cas ; `tools/banc_suite.py` échoue sur toute ligne `[error]` |
| Fibres de XAM (`src_xam_patch/xam_fiber_switch.cpp`) | `sub_819BF2E0` recompilé revenait sur la pile hôte de l'appelant (fil à 99 % CPU) ; vraie bascule ucontext, pile mmap gardée ; `DASH_XAM_FIBER_FIX=0` désactive |
| `DASH_HUD_NOTIFY` en opt-in | la diffusion `XN_SYS_UI` sur les pixels du chrome re-posait le bit « interface active » : Guide bloqué sur son panneau de chargement |
| Frappes pendant le Guide | le A qui connecte un profil ouvrait ensuite la tuile du Dashboard : file du HLE vidée tant que le HUD a le focus |

Création de profil (N4), causes successives : `0x8000FFFF` (`RtlAppendStringToString` stub, `sub_8185CD38`) ; `0x80070002` (liens `\System??\__tmpN:` avec
préfixe) ; `0x80070005` (`Partition1` en lecture seule : `allow_game_relative_writes=true` en mode XAM) ; `0xC0000022` (`CreatePath` du runtime) ; nom de
paquet vide (`%I64X`, runtime `format.h`) ; `Account` = octets de pile (`XeKeysObfuscate`) ; `0x80070570` (en-tête jamais signé, descripteur STFS sans `0x24`).

Retour du Deck du 27/11 (lot deckB), mesures au banc :
- Bibliothèques du Guide (Games/Media) sans effet : XAM traite le choix par `XamLoaderRebootToDash` (`sub_8187A970`), qui, le Dashboard étant déjà le
  titre courant, ne relance rien et diffuse `XNotifyBroadcast(0x80040016, utilisateur << 16 | paramètre)` (`sub_8187E240`). Cette notification restait
  dans la file de XAM, le Dashboard n'écoute que celle du HLE. `src_xam_patch/xam_notify_patch.cpp` la rediffuse au HLE (Game, Video, Music Library
  ouvertes depuis le Guide). Les tuiles de My Xbox n'étaient pas touchées (autre chemin, intérieur au Dashboard).
- Clock vide (« Date and Time », « Time Format ») : le Dashboard formate par `XamFormatDateString` (0x929023A4) et `XamFormatTimeString` (0x92902394),
  que Ghidra nomme à tort `XInputdNotify`/`XInputdWriteState` (noms des ordinaux du noyau) ; le runtime les laisse vides hors Win32. Ajoutés à la liste
  de redirection par défaut (XAM recompilé les implémente : « 11/27/2026 7:23 PM », fuseau déjà appliqué). Hypothèse écartée : `SystemTime` de
  `KeTimeStampBundle` (0 dans le runtime) n'est pas lu par le Dashboard.
- Display > Screen Resolution : `sub_9225EC80` appelle `VdSetDisplayModeOverride(f1 = fréquence, r3 = largeur, r4 = hauteur)` ; le runtime renvoie 0 =
  « mode refusé », le Dashboard remet aussitôt XConfig 3/0x15 et 3/0x0A sans question (choisir 1080 « ne faisait rien »). `kernel_video_output.cpp`
  accepte le mode (retour 1), l'annonce par `VdQueryVideoMode`, `VdQueryRealVideoMode` et `VdQueryVideoFlags` (donc `XGetVideoMode` de XAM et
  « Current Setting ») ; `VdSetDisplayModeOverride(0, 0)` revient au mode configuré. Comportement de la console : mode appliqué, question « Your display
  settings have changed. Do you want to keep the new settings? » (Yes/No, 10 s), Non ou délai : retour au mode précédent. Le délai passe par
  `XamAppUnloadStack`, stub du runtime qui laissait la boîte ouverte : redirigé vers XAM (liste par défaut). Avec la prise AV 6 (VGA) le Dashboard repose
  la question tant qu'on ne répond pas Yes (boucle de `sub_9225EC80`) ; les deux premières relances échouent (`XamShowMessageBoxUI` rend 5 tant que la
  boîte précédente n'est pas déchargée, `XamIsUIActive` restant celui du HLE). Le rendu natif ne change pas de résolution (tampon 1280x720).
- « Profile » / Customize Avatar du menu principal : non reproduits (HEAD et AppImage du Deck contiennent 8b078c8). Journal ciblé `[xamredir]
  XamShowGamerCardUIForXUID(utilisateur, xuid) -> code`. Toast de déconnexion : non affiché au banc, même sans les redirections ci-dessus ; XAM n'appelle
  pas `XNotifyQueueUI` (journal ciblé `[notify] XNotifyQueueUI type ... -> code`), seulement `XamUser` 0x20003 (déconnexion) ; cause à établir (To-Do 9).

Interface Xbox seule (To-Do 1 et 4) :
- `XNotifyQueueUI` par XAM échouait en `0x8007000E` : l'export crée la notification (`sub_8187F6D0`) et exige une tâche XAM sur le fil appelant
  (`XamTaskGetCurrentTask`), or `KeGetCurrentProcessType` (crochet de `dash_xam_runtime.cpp`) renvoie 2 pour tout appelant dans l'image de XAM.
  Le dispatcher passe l'appel à `SetTitleCall(true)` : le crochet répond alors 1 pour le seul `lr 0x8187BAC4`, XAM programme la création par
  `XamTaskSchedule`. Toast affiché (plan D1OVL du compositeur), y compris sans profil connecté.
- La boîte d'erreur de démarrage (« Unrecognized Disc / This disc is unreadable » ou « Game Error / The game couldn't start » selon les
  démarrages) restait cachée sous la scène de repos du HUD ; le premier toast (scène empilée) la révélait. Cause : le chargeur de titres de XAM
  (`sub_818767A8` -> `sub_818765F8`) signale un échec de chargement (statut `0xC000000F`, lecteur vide) et poste le message `0x2100D`
  (`sub_818B5A28` -> `XamShowMessageBoxUI`). Mesures : supprimer le message à la source (patch de `sub_818765F8`) empêche le second chargement
  de `hud.xex` au démarrage, le Guide s'ouvre trop tard (suite KO : guide, signin, signed_in) ; refuser l'affichage (`XamShowMessageBox` du HUD,
  r3 = 0) laisse une scène vide que le toast montre (cadre et fond atténué). Retenu : laisser la boîte s'ouvrir et la fermer comme l'utilisateur,
  par un A donné au HUD 1,5 s après son ouverture (`XamInputGetKeystrokeHud`, `g_boot_box_ms` de `dash_xam_redirect.cpp`) ; seules les boîtes de
  titres et textes connus (`IsBootErrorBox`) demandées par `hud.xex` ; `DASH_HUD_MSGBOX_KEEP=1` la laisse ouverte. Remplace le refus par `lr`
  `0x913EC15C` (plus jamais atteint), retiré. Hypothèses mesurées et écartées : contenu ouvert par `sub_81B17C98` (message `0x20002`), message
  de démarrage `0x20023` (`DASH_XAM_NO_BOOTBOX=1` ne retire pas la boîte).
- `XamShowAchievementsUIEx` et `XamShowGamerCardUI` par XAM : envoient `0x21008` à l'application 254 (gamerprofile.xex) ; panneau « Achievements »
  et fiche « Profile » affichés (profil connecté, 0 succès). Redirigés par défaut.
- Progression de construction (`dash_xam_hud_ui.cpp`) : le texte d'une boîte ouverte de XAM est figé à sa création ; l'avancement passe donc par
  une notification (`ShowXamToast`, second fil invité car le premier est bloqué par la boîte) à chaque étape ou tranche de 10 %. `DASH_TEST_BUILDBOX=progress`
  simule une construction de 6 étapes (état fictif lu par le même surveillant que la vraie, jamais de simulation de disque).

### Runtime (`runtime/`)
- `7348c20` : `AccessViolationCallback` refusait les tas `kGuestVirtual`. `core/memory_posix.cpp` : `memfd_create` d'abord (voir pièges).
- `InputSystem::devices_mutex_` : `RefreshDevices()` sans verrou, appelé par `GuideFrame` et les fils invités (plantage `std::stable_sort`).
- `XHostThread::Execute` appelle `fpscr.InitHost()` (sinon `MXCSR = 0`, exceptions flottantes démasquées : SIGFPE dans `sub_81A06F88`).
- `xex_module.cpp` : modules de ressources sans PE. `xmemory.cpp` : tas 0x8/0x9 séparés. `virtual_file_system.cpp` : `OpenFile` sous le parent résolu.
- `keybind_guide = "G"` par défaut. `7151265f` : `RtlCompareMemoryUlong` compte par octets (sans lui, « Enter Pass Code »). `69764e99` : `vavguw`,
  `crmove`, `crnot`. À corriger dans le runtime puis retirer les hooks de `common/` : `ObReferenceObjectByName`, `XeCryptRandom`, minuteries,
  `ObCreateObject`, `XThread::Exit`.

### Retour de l'éditeur d'avatar (2026-11-28)
- « Save and Exit » de `avatar` : `XamLoaderSetLaunchData` (1020 octets, commande `0x35`, ou `0x41` selon l'origine) puis `XamLoaderLaunchTitleEx(NULL)` ; le superviseur
  écrit `session.txt`, le Dashboard relancé la lit (`dash::session::Restore`). La commande `0x35` n'est traitée par aucun gestionnaire de `sub_9216B740` : le Dashboard
  démarre comme sans données de lancement. Le canal n'est ni un réglage XConfig, ni le contexte de Dashboard (`XamSetDashContext`, toujours 0), ni un réglage de profil.
- Cause du retour sur Welcome : `sub_92300258` (configuration de la page d'accueil, liste des canaux en +0x48, canal demandé en +0x58 : pointeur vers l'identifiant large)
  prend WELCOME tant que le canal n'est pas masqué (`RETAIL_FLAGS`, `& 0x8000000`) et qu'aucun canal n'est demandé ; `defaultchannelid` de `homepage.xzp` (XBOX360) ne sert
  que sans Welcome. Premier démarrage hors ligne (aucun profil) : My Xbox.
- Correctif : `dashboards/2.0.13604.0-xam/src/dash_return_channel.cpp` entoure `sub_92300258` ; si les données de lancement rendues portent `0x35`
  (`dash::session::ReturnToMyXbox`), il pose +0x58 = identifiant large « XBOX360 » du Dashboard (`0x9202B2E0`) jusqu'à ce que la liste fournisse un canal. Welcome reste dans la liste.
  `DASH_RETURN_CHANNEL=0` désactive. Banc : sans le correctif Welcome (`r2`), avec lui My Xbox (`r3`).

### Avatar (banc, 2026-11-24)
- L'avatar choisi s'affiche en couleur sur le XMB. Causes de la silhouette grise, toutes corrigées : `LDI*` (LZX) stubs (`xam_kernel_stubs.cpp`,
  `243b35e`) ; `vavguw`/`crmove`/`crnot` absents du recompilateur (`69764e99`) ; `vfetch` indexé des os ignoré par XenosRecomp (patch
  `0009-dash13604-indexed-vfetch.patch`, `105b468`) ; hauteur de texture résolue `y + destHeight` sous tuilage prédit (`ngpu_core/src/renderer.cpp`, `687ecab`).
- Option 2 (retenue) : choix d'avatar à la place de l'éditeur ; réglage `0x63E80044` (1000 octets) écrit dans `profiles/<XUID>/FFFE07D1.gpd`.
  Option 1 (éditeur complet recompilé) : retirer l'appel à `AvatarEditorOption2`.
- Carte d'ombre noire (passes de profondeur seule ignorées) : sans effet visible, pas de correctif. `XexLoadImage` refuse les XEX d'avatar non recompilés
  (sinon le Guide affichait un panneau vide).

- Mesuré le 2026-11-26 (banc) : connexion d'un profil sans avatar (Guide, MiniCreator, choix, Guide de retour), sous-menus de Customize Profile
  (image, nom, avatar), création de profil jusqu'à « Save Profile » (scène Congratulations de `createprofile.xex`, après le choix d'avatar),
  panneau du Guide après B : tout fonctionne ; la fermeture du Guide et le panneau vide venaient du MiniCreator non recompilé (voir plus haut).

- Validé sur le Steam Deck le 2026-11-27 : manette du Deck et Afterglow (Guide, clavier virtuel, bouton Guide de chaque manette, rebranchement). `XamShowGuideUI(1)` affiche le même Guide que `(0)` (profil connecté, mesuré au banc).

