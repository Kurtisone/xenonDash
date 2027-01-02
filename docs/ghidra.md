# Ghidra (understanding only, nothing executed)

Built games (01/01/27): `python3 tools/ghidra/xd_ghidra.py import|decompile|edram <TitleID|word>` → `work/ghidra/jeux/xdjeux.gpr`, program `<TitleID>.img`. Starts = generated code (`*_init.cpp`, leaf functions included) + `.pdata`, names = imports + `d3d_match` roles (`analysis.json` ≥ 0.85, else comment; `references.toml`) + `symbols/jeux/<TitleID>.tsv`. Image = the build's decoded one. Measured 02/01/27: Trials Evolution 43 055 fn (`.pdata` alone 36 115), import 2 min; Crackdown 41 517 fn. ✗ needs a built game. Game imported before 02/01: `import` again.

Device (`xd_device.py`, 02/01): `D3DDevice` struct from the `layout` (register groups named by `register_table.inc`, last group cut at `0x2387`: CPU fields beyond; constant blocks, `d3d_match` fields, `render_target_surface[4]` + `depth_stencil_surface` = word `SetDepthStencilSurface` stores r4 in) → `dev->RB_COPY_DEST_BASE` instead of `param_1 + 0x…`; prototypes of D3D roles (argument registers = `front.cpp` hooks); other device functions: the register receiving the device typed only. Games AND Dashboard modules linking D3D: `dash avatar biometric` (`d3d_match`, D3D 2.0.20158, cache `<work>/d3d/<m>/`), `xam` (own D3D 2099 for the Guide: layout + 5 roles from `native_gpu/profiles/hud_xam13604.h`, `d3d_match` kept ≥ 0.85 only, its layout wrong there). Established addresses (`references.toml`, profile) win over `d3d_match`.

`edram <game|dash|avatar|biometric|xam>` (`--sans-c`: index only): functions storing EDRAM registers (`RB_SURFACE_INFO`, `RB_*_INFO`, `RB_MODECONTROL`, `RB_COPY_*`, clears, AA), direct callers, device pointer origin, + their C → `<work>/edram/<name>/index.md`. Data flow on every function: branches, loops (moving pointer bounded, then `[i]`), jump tables, unreached code, device + offset through copies/`add`/constants/stack spills; device passed in r3..r10 (with offset: `r3+0x2D838`) followed into callees, and through constant-target `bctrl`, `.rdata` offset tables, globals and function returns that carry it. r3 presumed = device inside the D3D block only (±64 KB around recognized roles); certain = r3 of an established role, or anything a role receives as device.

3 parts in `index.md`:
1. device established/presumed;
2. possible writes: same offset through a pointer not established (`r3` outside D3D, object field, global, return, indirect-call return) or lost (masked, unknown term added: first 64 KB unmapped → not a fixed address), often another object. Guarantee: a store at an EDRAM register offset constant within its function is in 1 or 2 (stack and fixed addresses excluded);
3. not covered: offset loaded from memory without readable table (listed), register address stored in memory (listed), computed offset in the target of an unresolved indirect call, interior pointer device+k of unknown origin, registers set by PM4 in the command buffer (no device write).

Measured 02/01 (functions, part 1 / part 2): Trials Evolution 12/1, Trials Fusion 11/4, Kinect Adventures 13/10, Crackdown 13/3, `5841095A` 12/9, `dash` 13/3, `avatar` 14/0, `biometric` 13/2, `xam` 13/2; checked: every raw `stw`/`stwu` at those offsets not in 1|2 has a fixed-address base (or rA = 0). 20-240 s per target (all functions analysed; `import` pays it too). e.g. Trials Evolution `sub_825908E8` surface → `RB_SURFACE_INFO`/`PA_SC_AA_CONFIG`, `sub_82590978` = set render target, stores surface at `0x3210 + 4i`.

## C++ classes, strings, xrefs (02/01/27, every module and game, nothing per target)

`classes <m|TitleID>` (no Ghidra) → `<work>/classes/<m>/index.md`: hierarchy, size, vtable, methods, messages, members. `import` applies it: 1 struct per class (`/XenonDash/classes`, vtable struct of function names), r3 = `self` in its functions.

`xd_classes.py` (XUI classes only; no RTTI in images but `std::`):
- registration = call with r3 → stack `XUIClass`: name +4, base +8; ObjectProc/CreateInstance/DestroyInstance at +16 then props +28, count +32 (13604, `sub_921BC448`), or +12 then +24/+28 (older XDK, Crackdown). Prop entry 48 B: offset +8, name +16, type +20.
- size = `li r3,N` before the allocation; vtable = constructor store at +0 (framework controls: none, C structs).
- MsgProc = vtbl[0] → usually `lwz r11,0(r3); lwz r11,4(r11); bctr` → vtbl[1]; or ObjectProc `mr r3,r5; b f`. Switch on message id (word +4) → `Class_OnMsg_N`.
- non-virtual methods = functions receiving `this` at every call, called only by the class → `Class_sub_X`.
- member names: properties; `(…, L"Id", this+off)` (= `XuiElementGetChildById`) → `Id`; CreateInstance's r3 → `hObj`.
- function names replace `sub_` only (symbols, imports, exports, D3D roles win).

`xd_image.py`: section rights (`.rdata` read-only), cited strings, `.rdata`/`.data` pointers, code→data references; parameters receiving constant strings typed `wchar16*`|`char*` (→ `L"GridPanel"` in C); import thunks get as many parameters as call sites fill (`*printf*` variadic).

| measured 02/01 | classes | with vtable | members: element / `hObj` / property |
|---|---|---|---|
| `dash` | 403 | 362 | 753 / 399 / 249 |
| `xam` | 82 | 47 | 52 / 81 / 173 |
| `avatar` | 166 | 128 | 114 / 165 / 220 |
| `signin` | 12 | 12 | 15 / 12 / 0 |
| `5841095A` | 117 | 73 | 321 / 116 / 122 |
| Crackdown | 53 | 3 | 13 / 34 / 92 |

0 class, correct (no `.xur`, no XUI class name in the image): Trials Evolution, Trials Fusion, `45410813`, `4D5308ED`.
`dash` import: 3548 functions named, 2423 typed `self`, 304 string parameters, 4 min 30, 0 failure.

Requires: Ghidra 12.2 (`/opt/ghidra`|`GHIDRA_INSTALL_DIR`), Java 21, `tools/xexinfo/build/xexinfo`, 13604 `generated/`, `xam.xex`+`dash.xex` from data (`--data`, default `~/.local/share/xenondash/2.0.13604.0`).

```sh
python3 tools/ghidra/xd_ghidra.py import xam|dash|signin|gamerprofile|createprofile|Guide_AvatarMiniCreator   # (also avatar, biometric, dashnui, nuihub, nuifirstuse; `--data` before the subcommand) ; dash 4 min 30/32877 fn, signin 7 s (02/01, types and classes included)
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
- Limits: `PowerPC:BE:64:A2ALT-32addr`: Altivec ✓, VMX128 = `nop` (vector maths absent from C: `tools/xd desasm`; XEXLoaderWV decodes it); strings and xrefs only those `xd_image.py` finds (constants built within one function); member not named by the above = `field_0x…`; size not found = no struct (Crackdown 18/53; measured on `game_scene`: custom allocator through a virtual call); XUI API statically linked in `dash` stays `sub_`; non-XUI C++ classes ✗; device types need `import` again for anything imported before 02/01; thunks without prototype; `lis` sign-extended.
- dashnui: 5600 fn (`.pdata`), 36 register helpers, 264 thunks, 52 exports; imports named `dash_ord<N>`; import ~20 s; `.text` 0x1DC81C.
