# Ghidra (comprendre seulement, rien exécuté)

Requis : Ghidra 12.2 (`/opt/ghidra`|`GHIDRA_INSTALL_DIR`), Java 21, `tools/xexinfo/build/xexinfo`, `generated/` de 13604, `xam.xex`+`dash.xex` des données (`--data`, défaut `~/.local/share/xenondash/2.0.13604.0`).

```sh
python3 tools/ghidra/xd_ghidra.py import xam|dash|signin|gamerprofile|createprofile|Guide_AvatarMiniCreator   # (aussi dashnui, nuihub, nuifirstuse) ; xam 35 s/16 474 fn, dash 68 s/32 877
python3 tools/ghidra/xd_ghidra.py decompile xam sub_819BE610 XamFiber_Switch    # 1 .c/fn
python3 tools/ghidra/xd_ghidra.py apply xam        # après édition symbols/2.0.13604.0/xam.tsv
python3 tools/ghidra/xd_ghidra.py entries <m>      # liste sans Ghidra
python3 tools/re/function_inventory.py xam --find XamFiber
```
- Projet `xd13604.gpr` dans `work/ghidra/2.0.13604.0/` de la copie PRINCIPALE (`XD_GHIDRA_WORK` ; refuse un chemin avec `.claude`) ; jamais au dépôt. GUI `ghidraRun` : fermer avant CLI (verrou).
- XUI (base `90100000`, 1 programme chacun ; XEX `<données>/flash/`) : `lr=0x901…` → `grep -l "lr = 0x<lr>;" dashboards/2.0.13604.0/generated/dash/*/dash_recomp.*.cpp`. Chaînes `XUIS` (1/langue, UTF-8 NUL après en-tête 12 o, anglais en 1er) ; index `XuiLookupStringTableByIndex` = texte de boîte.
- Noms (priorité croissante) : ReXGlue (`codegen.partition.json`) ; `__savegprlr_/__restfpr_` ; imports (thunks 16 o `nop nop nop blr`, via xexinfo) ; 1345 exports XAM (table de l'en-tête sécurité × `export_table.inc` ; ex 772 `XamShowGuideUI`=`81898630`) ; `symbols/2.0.13604.0/<m>.tsv`.
- `symbols/` : nos noms seulement (✗ symboles MS), établis ; hypothèse → commentaire ; nom vide = commentaire seul. Y consigner tout nom établi.
- `XdApplySymbols.java` (✗ auto-analyse) : aides registres inline (sinon arg r3 perdu) ; thunks ordinaires (sinon `XGetAVPack`→`HalGetCurrentAVPack`) 232 XAM/257 dash ; `b f` = CALL_RETURN 8470/18127.
- Repères : `819BE610` `XamFiberQueue_Pump` (bouclait avant fix fibres) ; `XamFiber_SwitchTo` (`819BF160`) via `MmDoubleMapMemory/MmUnmapMemory` (stubs) ; `Dash_BuildVideoModeList` tables `9201D2D4/9201D330`.
- Limites : `PowerPC:BE:64:A2ALT-32addr` : Altivec ✓, VMX128 ✗ (`halt_baddata`) (XEXLoaderWV l'a) ; ✗ chaînes/xrefs/types ; thunks sans prototype ; `lis` étendu en signe.
- dashnui : 5600 fn (`.pdata`), 36 aides de registres, 264 thunks, 52 exports ; imports nommés `dash_ord<N>` ; import ~20 s ; `.text` 0x1DC81C.
