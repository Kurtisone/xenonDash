# XenonDash

X360 dashboards → native Linux: `dash.xex`+`xam.xex`+XUI modules recompiled to C++ (own runtime `runtime/`, independent fork of ReXGlue, see `NOTICE`), native D3D on Vulkan (`ngpu_core`), shaders translated by `xenosrecomp/`, AppImage (Steam Deck).
Front: Kinect 2.0.13604 (`dashboards/2.0.13604.0`), native Kinect sensor, recompiled games. Blades/Metro postponed.
Resume: this file + `docs/REPRISE.md`; `PLAN.md` and rest on demand.

Doc notation: `→` gives/then; ⚠ trap; `?` unmeasured hypothesis; ✓ done; ✗ absent/not done; `a/b{x,y}` = expansion; addresses = guest hex.
Docs (except `README.md` = French user prose) in telegraphic English: facts, addresses, variables, causes; no narrative, intro or summary, no repetition across files. Keep French: log strings/UI text quoted in backticks, labels « palier X » and « CAUSE N » (code refers to them).

## Rules

- Commits: `git -c user.name=Kurtisone -c user.email=104103601+Kurtisone@users.noreply.github.com commit`, messages in FRENCH, NEVER Co-Authored-By nor Claude-Session.
- Repo: no Microsoft/game/firmware file, key, capture, translated shader, binary (`generated/ out/ work/ assets/` ignored). No fabricated key.
- Native, zero emulation: Xenia and `--gpu_plugin=xenos` = oracle only. Optical drive empty and silent.
- 1 branch `main`, 0 tags, 0 permanent worktree (isolated: `tools/xd worktree`, end: `tools/xd sync`). Confirm before force-push/deletion/publishing.
- Hypothesis measured before claimed; visual result = capture looked at (log alone insufficient).
- Agents (`.claude/agents/`): `xd-mecanique` (Haiku: build, test, bench, extraction, dictated doc), `xd-re` (Sonnet high: causes, RE); Opus if stuck; broad read-only search = `Explore`; short briefs (rules in definition); parent = plan, judges captures, commits; max 1 heavy build; ✗ `pgrep -f`/`pkill -f`.
- Tokens: doc > 15 KB (`jeux_fusion.md`, `technique.md`, `xam_services.md`, `ngpu_core.md`, `xam_swap_reseau.md`, `kinect_ui.md`, `jeux_generique.md`, `jeux.md`, `kinect_skeleton.md`) read by section (`grep -n '^## '` then bounded read) or targeted `grep`; logs/build output filtered (`tail`, `grep`, `tools/xd log`), never whole; captures: only the one to judge; ✗ `generated/` `runtime/thirdparty/` in broad search; new fact = 1 file only (memory = preferences/decisions, not state or log).
- ✗ touch `work/ firmware/ ~/XenonDash` (user data) unless asked.

## `tools/xd <cmd>` (`help`, `<cmd> -h`)

| cmd | effect |
|---|---|
| `doctor` | what is missing to build from this clone (tools, submodules, assets, built outputs) + fix command; exit 1 if blocking |
| `status` | git, branches, worktrees, runtime fingerprint, disk, test processes |
| `build` | runtime (+ codegen of all modules if missing or inputs/codegen changed, `tools/codegen_reuse.py`) + Dashboard 13604 + avatar editor (`avatar/`, `AvatarEditor.xex` linked from data) (preset `linux-amd64-relwithdebinfo`; `ccache` used if installed, shared across worktrees) |
| `runtime [--force]` | `tools/runtime.py ensure` |
| `appimage [--no-build]` | build + `make_appimage.sh` → `~/XenonDash/XenonDash-Kinect.AppImage`, size, sha256 |
| `test` | fast Python; `--suite [premiere menus squelette]` bench (default `menus` ~4 min); `--tout` all (~10 min); `--runtime` catch2 |
| `banc …` | manual try: `essai n [--etat E] [--capteur rec6]` → `joue n mots…` → `fin n`; `liste donnees refs shaders` |
| `run [nom] --secs N --env K=V --keep` | Xvfb+lavapipe, data copy, PNG |
| `radv [nom] --secs N --audio --env K=V --out f.png` | weston headless + RADV (real GPU), RSS/CPU per thread, PNG; `--audio`: real audio into private PulseAudio null sink → `audio.wav` analysed (nothing leaves the machine); `--appimage [f]`: tests the built AppImage (`--checklist`, session log, record); `--installe`: weston+pulseaudio → `~/.cache/xenondash/radv` (Arch, gpgv-checked, auto at 1st run; no system install, no service) |
| `png in out` | PPM/XWD → PNG (`tools/ppm2png.py`) |
| `log f` | Deck log summary: errors, freezes, skeletons, presents, Kinect/mics/launches/modules |
| `deck-report f` | Deck checklist: session log → report (`AppImage --checklist` writes it); report `.json` → `REPRISE.md` « Deck validation » table (`--apply` writes) |
| `kinect-check [args]` | `tools/kinect/kinect_probe.cpp` built in `out/kinect_probe` (default `check`; `audio [s] [f.wav]`, `info`…), no Dashboard |
| `clean` | test processes, temp files, worktree `out/` |
| `sync` | needs clean tree (else refused; main checkout not clean = local main not advanced); reminds of the bench if rendering/runtime changed; runs `test` before pushing (failure = no push); `push origin HEAD:main`, ff local main, purge merged branches/worktrees (a worktree with uncommitted work is kept) |
| `worktree n` | throwaway worktree + assets (hardlinks) + submodules + main checkout's built runtime and generated code (copies) |

`-q` (or `XD_QUIET=1`): tool output to `out/xd/*.log`, screen = 1 line + errors/end on failure (agents' default). `--dry-run`: `build appimage run clean sync worktree`. Cold: runtime 3-10 min, codegen ~10 s, Dashboard + avatar ~14 (ccache 32 %). Required: `dashboards/2.0.13604.0/assets/` (outside repo).
`test`: fast Python tests, incl. `test_docs.py` (docs ↔ code consistency); worktree: XEX decoder and `firmware/` borrowed from main checkout.

## Map

| file | content |
|---|---|
| `docs/REPRISE.md` | state, major traps, next session |
| `PLAN.md` | decisions, phases, To-Do, risks |
| `docs/technique.md` | tree, build, runtime, container, porting, game launch, controls, AppImage, Deck, versions |
| `docs/xam_recompile.md` | XAM/XUI modules, loading, avatar, `DASH_*`, pitfalls, open; split: `xam_redirection.md` (Dashboard import redirection), `xam_swap_reseau.md` (title swap, virtual NIC, stub coverage), `xam_services.md` (HUD, input, profile/storage, partition, Guide, Media) |
| `docs/ngpu_core.md` | native rendering, D3D facades, addresses, shaders, parity, `DASH_NGPU_*` |
| `docs/jeux.md` | library, formats, recipes, licence, e2e; split: `jeux_generique.md` (generic recompiler, d3d_match), `jeux_ka.md` (Kinect Adventures!: rendering, videos, player, UE3), `jeux_fusion.md` (Fusion PM4, Trials, hand-over) |
| `docs/kinect.md` | sensor index, facts, variables, open; split: `kinect_hle.md` (kernel, dashnui), `kinect_skeleton.md` (black view, CAUSES, cadence), `kinect_ui.md` (gestures, Hub, Tuner, OOBE), `kinect_voice.md` (mics, voice, USB access) |
| `docs/banc.md` | bench, diagnostics, all traps |
| `docs/ghidra.md` | decompilation, symbols |
| `docs/historique/` | ARCHIVE (dated narratives, French): ✗ read unless needed |
