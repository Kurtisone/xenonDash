# Plan

Goal: 1 version/UI (Blades 6770, NXE 9199, Kinect 13604, Metro 17559), zero variants, native (D3D + XAM recompiled), AppImage, launches recompiled games. Front: Kinect; Blades/Metro postponed (user request). State, Deck validation → `docs/REPRISE.md`.
Open items only: done → delete (git keeps it).

## Decisions

- Runtime: own `runtime/` (independent fork of ReXGlue since 18/12, no upstream tracking, `NOTICE`); XAM recompiled if full `xam.xex`, else HLE (6770).
- Every XAM export served by recompiled `xam.xex` (6770 excepted: ✗ full `xam.xex`); every `xboxkrnl` export implemented (✗ invented return value). Stubs never reached stay `STUB`; HLE XAM files kept (6770/17559 run on them).
- Native GPU (`ngpu_core`); Xenia/`xenos` = oracle.
- 28/12 (user): PM4 = native HLE of the GPU boundary, like kernel/XAM; D3D match only picks D3D hooks vs PM4, ✗ game refused.
- Optical drive empty and silent; games via `~/XenonDash/Games`.
- 17/12: XAM resident in 1 process (title swap), ✗ one process per title.
- GPL-3.0; recompiled binaries = personal use, never published.

## To-Do Kinect 13604 (priority)

Bench-provable work emptied 29/12. Checks that need the Deck → `docs/REPRISE.md`; known limits (0 occurrence in the games at hand) → `docs/ngpu_core.md` « Limits », `docs/jeux.md` « Remaining ».

- Trials Fusion rendering leftovers: `jeux_fusion.md` « Open ».
- Games in the XAM process, architecture (lib per title + facade profile, title handles closed): `xam_swap_reseau.md` « Title swap ». Precondition met 29/12 (Dashboard → game → Dashboard in bench, `jeux.md` « AppImage / e2e »).

Waiting for a decision (user):
- Per-game « Mods » entry (asked 29/12): third item of the Game page next to `Play Game` / `Delete Game` (`jeux.md` « Game options »; the X box is full, 3 buttons max), fetching per-title 60 fps / ultrawide / etc. from online sources. Proposed: declarative patches only (address → value, keyed title id + XEX hash), applied to the image before codegen (`?`) → game rebuild; ✗ downloaded code. Source `xenia-canary/game-patches` (TOML): ✗ license stated (fetch on demand, never bundle); Crackdown has no 60 fps / ultrawide there (its 60 fps = C++ hooks + physics fixes, `gitlab.com/pacific-city-recompiled/crackdown-recomp`, BSD-3, same XEX). True 32:9 (wider field of view, per program) = same mechanism.
- Trials HD: keep track times across launches (local leaderboards)? Lost today = console offline behaviour (`jeux_generique.md`).
- Trials Fusion frame rate (16-18 swaps/s, GPU): shading rate, real MSAA 4x or lighting at guest resolution → `jeux_fusion.md` « Open ».
- French UI + English voice commands? → `REPRISE.md` item 4.

## Network: decentralised Insignia (asked 30/12, not started)

Goal: players find each other and share, PC + Android, no central service. Measured today (code read): sockets real, XNet addressing fake (`XNetGetTitleXnAddr` = 127.0.0.1, MAC `CC`×6, `XnAddrToInAddr` fails), `XSessionSearch` returns nothing.

1. System Link on a LAN (bench: 2 instances, Crackdown).
2. Same over Internet: key pair per profile, DHT + volunteer bootstrap/relay nodes, NAT hole punching; the game still sees a LAN. Protocol platform-neutral (Android).
3. Signed per-XEX-hash sheets shared between peers (compatibility, `missing_functions`, settings): facts only, ✗ game code, recompiled binaries or translated shaders.
4. XSession matchmaking (Xbox LIVE menus): last.

## Postponed

P3 Blades (partial); 6770 on recompiled XAM (full `xam.xex` to find); 17559 booting by default on recompiled XAM (`DASH_XAM_MODULE` in `main.cpp`, measure); 9199 NXE port. Ideas from upstream: suspended POSIX thread tokens (d48a36c4 + `SuspendIf`), disc image/overlay mounts. Real optical drive (`\Device\CdRom0`, media from disc): contradicts « Optical drive empty and silent », only if the user asks.

## Risks

memory faults / divisions inside guest `__try` not caught; runtime stubs left (`Io*`, `ObIsTitleObject`: need an I/O manager; unknown semantics stay STUB); game recompilation time/disk; runtime parts never audited: memory manager, title input, network, XMV/WMV, DPC/priorities.
