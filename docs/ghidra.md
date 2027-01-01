# Ghidra (understanding only, nothing executed)

Built games (01/01/27): `python3 tools/ghidra/xd_ghidra.py import|decompile <TitleID|word>` → `work/ghidra/jeux/xdjeux.gpr`, program `<TitleID>.img`. Starts = `.pdata`, names = imports + `d3d_match` roles (`analysis.json` ≥ 0.85, else comment; `references.toml`) + `symbols/jeux/<TitleID>.tsv`. Image = the build's decoded one. Measured: 6/6 games (`entries`), 25-40 roles named; Trials Evolution import 2 min, 36 115 fn. ✗ needs a built game.

Requires: Ghidra 12.2 (`/opt/ghidra`|`GHIDRA_INSTALL_DIR`), Java 21, `tools/xexinfo/build/xexinfo`, 13604 `generated/`, `xam.xex`+`dash.xex` from data (`--data`, default `~/.local/share/xenondash/2.0.13604.0`).

```sh
python3 tools/ghidra/xd_ghidra.py import xam|dash|signin|gamerprofile|createprofile|Guide_AvatarMiniCreator   # (also avatar, biometric, dashnui, nuihub, nuifirstuse; `--data` before the subcommand) ; xam 35 s/16474 fn, dash 68 s/32877
python3 tools/ghidra/xd_ghidra.py decompile xam sub_819BE610 XamFiber_Switch    # 1 .c/fn
python3 tools/ghidra/xd_ghidra.py apply xam        # after editing symbols/2.0.13604.0/xam.tsv
python3 tools/ghidra/xd_ghidra.py entries <m>      # list without Ghidra
python3 tools/re/function_inventory.py xam --find XamFiber
```
- Project `xd13604.gpr` in `work/ghidra/2.0.13604.0/` of MAIN checkout (`XD_GHIDRA_WORK`; rejects path containing `.claude`); never in repo. GUI `ghidraRun`: close before CLI (lock).
- XUI (base `90100000`, 1 program each; XEX `<données>/flash/`): `lr=0x901…` → `grep -l "lr = 0x<lr>;" dashboards/2.0.13604.0/generated/dash/*/dash_recomp.*.cpp`. `XUIS` strings (1/language, UTF-8 NUL after 12 B header, English 1st); `XuiLookupStringTableByIndex` index = dialog text.
- Names (increasing priority): Runtime (`codegen.partition.json`); `__savegprlr_/__restfpr_`; imports (16 B thunks `nop nop nop blr`, via xexinfo); 1345 XAM exports (security header table × `export_table.inc`; e.g. 772 `XamShowGuideUI`=`81898630`); `symbols/2.0.13604.0/<m>.tsv`.
- `symbols/`: our names only (✗ MS symbols), established; hypothesis → comment; empty name = comment only. Record every established name there.
- `XdApplySymbols.java` (✗ auto-analysis): inline register helpers (else arg r3 lost); ordinary thunks (else `XGetAVPack`→`HalGetCurrentAVPack`) 232 XAM/257 dash; `b f` = CALL_RETURN 8470/18127.
- Landmarks: `819BE610` `XamFiberQueue_Pump` (looped before fiber fix); `XamFiber_SwitchTo` (`819BF160`) via `MmDoubleMapMemory/MmUnmapMemory` (stubs); `Dash_BuildVideoModeList` tables `9201D2D4/9201D330`.
- Limits: `PowerPC:BE:64:A2ALT-32addr`: Altivec ✓, VMX128 ✗ (`halt_baddata`) (XEXLoaderWV has it); ✗ strings/xrefs/types; thunks without prototype; `lis` sign-extended.
- dashnui: 5600 fn (`.pdata`), 36 register helpers, 264 thunks, 52 exports; imports named `dash_ord<N>`; import ~20 s; `.text` 0x1DC81C.
