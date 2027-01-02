# Ghidra (understanding only, nothing executed)

Built games (01/01/27): `python3 tools/ghidra/xd_ghidra.py import|decompile|edram <TitleID|word>` → `work/ghidra/jeux/xdjeux.gpr`, program `<TitleID>.img`. Starts = generated code (`*_init.cpp`, leaf functions included) + `.pdata`, names = imports + `d3d_match` roles (`analysis.json` ≥ 0.85, else comment; `references.toml`) + `symbols/jeux/<TitleID>.tsv`. Image = the build's decoded one. Measured 02/01/27: Trials Evolution 43 055 fn (`.pdata` alone 36 115), import 2 min; Crackdown 41 517 fn. ✗ needs a built game. Game imported before 02/01: `import` again.

Device (`xd_device.py`, 02/01): `D3DDevice` struct from the `layout` (register groups named by `register_table.inc`, last group cut at `0x2387`: CPU fields beyond; constant blocks, `d3d_match` fields, `render_target_surface[4]` + `depth_stencil_surface` = word `SetDepthStencilSurface` stores r4 in) → `dev->RB_COPY_DEST_BASE` instead of `param_1 + 0x…`; prototypes of D3D roles (argument registers = `front.cpp` hooks); other device functions: the register receiving the device typed only. Games AND Dashboard modules linking D3D: `dash avatar biometric` (`d3d_match`, D3D 2.0.20158, cache `<work>/d3d/<m>/`), `xam` (own D3D 2099 for the Guide: layout + 5 roles from `native_gpu/profiles/hud_xam13604.h`, `d3d_match` kept ≥ 0.85 only, its layout wrong there). Established addresses (`references.toml`, profile) win over `d3d_match`.

`edram <game|dash|avatar|biometric|xam>` (`--sans-c`: index only): functions storing EDRAM registers (`RB_SURFACE_INFO`, `RB_*_INFO`, `RB_MODECONTROL`, `RB_COPY_*`, clears, AA), direct callers, device register, + their C → `<work>/edram/<name>/index.md`. Data flow per function: branches, loops (moving pointer bounded, then `[i]`), jump tables, device + offset through copies/`add`/constants/stack spills; device passed in r3..r10 (with offset: « périphérique » column `r3+0x2D838`) followed into callees inside the D3D block (windows ±64 KB around recognized roles; outside listed apart, only functions with a constant near the register offsets).
✗ followed: device reloaded from a global or another object, offset read from a table, indirect call, device returned by a callee → such writes missed.
Measured 02/01 (functions): Trials Evolution 12 (e.g. `sub_825908E8` surface → `RB_SURFACE_INFO`/`PA_SC_AA_CONFIG`, `sub_82590978` = set render target, stores surface at `0x3210 + 4i`), `dash` 13, `avatar` 14, `biometric` 13, `xam` 13; 3-9 s.

Requires: Ghidra 12.2 (`/opt/ghidra`|`GHIDRA_INSTALL_DIR`), Java 21, `tools/xexinfo/build/xexinfo`, 13604 `generated/`, `xam.xex`+`dash.xex` from data (`--data`, default `~/.local/share/xenondash/2.0.13604.0`).

```sh
python3 tools/ghidra/xd_ghidra.py import xam|dash|signin|gamerprofile|createprofile|Guide_AvatarMiniCreator   # (also avatar, biometric, dashnui, nuihub, nuifirstuse; `--data` before the subcommand) ; xam 60 s/16474 fn, dash 100 s/32877 (02/01, device types included)
python3 tools/ghidra/xd_ghidra.py decompile xam sub_819BE610 XamFiber_Switch    # 1 .c/fn
python3 tools/ghidra/xd_ghidra.py apply xam        # after editing symbols/2.0.13604.0/xam.tsv
python3 tools/ghidra/xd_ghidra.py entries <m>      # list without Ghidra
python3 tools/re/function_inventory.py xam --find XamFiber
```
- Project `xd13604.gpr` in `work/ghidra/2.0.13604.0/` of MAIN checkout (`XD_GHIDRA_WORK`; rejects path containing `.claude`); never in repo. GUI `ghidraRun`: close before CLI (lock).
- XUI (base `90100000`, 1 program each; XEX `<données>/flash/`): `lr=0x901…` → `grep -l "lr = 0x<lr>;" dashboards/2.0.13604.0/generated/dash/*/dash_recomp.*.cpp`. `XUIS` strings (1/language, UTF-8 NUL after 12 B header, English 1st); `XuiLookupStringTableByIndex` index = dialog text.
- Names (increasing priority): Runtime (`codegen.partition.json`); `__savegprlr_/__restfpr_`; imports (16 B thunks `nop nop nop blr`, via xexinfo); 1345 XAM exports (security header table × `export_table.inc`; e.g. 772 `XamShowGuideUI`=`81898630`); `symbols/2.0.13604.0/<m>.tsv`.
- `symbols/`: our names only (✗ MS symbols), established; hypothesis → comment; empty name = comment only. Record every established name there.
- `XdApplySymbols.java` (✗ auto-analysis): Xenon vector ops Ghidra lacks (VMX128 op 5/6 + part of op 4, `lvlx/lvrx/stvlx/stvrx`) → `nop` in the program + comment `VMX <word>`, decompiled `.c` header counts them (7351 XAM, 21 592 Trials Evolution; left: zero words = data); inline register helpers (else arg r3 lost); ordinary thunks (else `XGetAVPack`→`HalGetCurrentAVPack`) 232 XAM/257 dash; `b f` = CALL_RETURN (8574 XAM).
- Landmarks: `819BE610` `XamFiberQueue_Pump` (looped before fiber fix); `XamFiber_SwitchTo` (`819BF160`) via `MmDoubleMapMemory/MmUnmapMemory` (stubs); `Dash_BuildVideoModeList` tables `9201D2D4/9201D330`.
- Limits: `PowerPC:BE:64:A2ALT-32addr`: Altivec ✓, VMX128 = `nop` (vector maths absent from C: `tools/xd desasm`; XEXLoaderWV decodes it); ✗ strings/xrefs; device types need `import` again for anything imported before 02/01; thunks without prototype; `lis` sign-extended.
- dashnui: 5600 fn (`.pdata`), 36 register helpers, 264 thunks, 52 exports; imports named `dash_ord<N>`; import ~20 s; `.text` 0x1DC81C.
