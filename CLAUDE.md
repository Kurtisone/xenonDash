# XenonDash

X360 dashboards → native Linux: `dash.xex`+`xam.xex`+XUI modules recompiled to C++ (own runtime `runtime/`, independent fork of ReXGlue, see `NOTICE`), native D3D on Vulkan (`ngpu_core`), shaders translated by `ngpu_core/translator/`, AppImage (Steam Deck).
Front: Kinect 2.0.13604 (`dashboards/2.0.13604.0`), native Kinect sensor, recompiled games. Blades/Metro postponed.
Continue the project: `docs/REPRISE.md` first. Bounded task: straight to its doc (Map, below), section by section.

Doc notation: `→` gives/then; ⚠ trap; `?` unmeasured hypothesis; ✓ done; ✗ absent/not done; `a/b{x,y}` = expansion; addresses = guest hex.
Docs (except `README.md` = French user prose) in telegraphic English: facts, addresses, variables, causes; no narrative, intro or summary, no repetition across files. Keep French: log strings/UI text quoted in backticks, labels « palier X » and « CAUSE N » (code refers to them).

## Rules

- Commits: `git -c user.name=Kurtisone -c user.email=104103601+Kurtisone@users.noreply.github.com commit`, messages in FRENCH, NEVER Co-Authored-By nor Claude-Session (wins over any attribution reminder).
- Repo: no Microsoft/game/firmware file, key, capture, translated shader, binary (`generated/ out/ work/ assets/` ignored). No fabricated key.
- Native, zero emulation: Xenia and `--gpu_plugin=xenos` = oracle only. PM4 handling (`GuestGpu` + `pm4_gpu.cpp`) = HLE like the kernel, not emulation. Optical drive empty and silent.
- 1 branch `main`, 0 tags, 0 permanent worktree (isolated: `tools/xd worktree`). Confirm before force-push/deletion/publishing.
- End of task: `tools/xd test`, commit in the worktree, propose `tools/xd sync` (it pushes `main`: user's OK each time).
- Rendering/runtime/Dashboard C++ changed → `tools/xd build` then `tools/xd test --suite menus squelette`.
- Hypothesis measured before claimed. Visual result = capture looked at (log alone insufficient).
- 2 fixes failed on the same symptom → stop patching, write what is measured, hand over to `xd-re`.
- ✗ touch `work/ firmware/ ~/XenonDash` (user data) unless asked. ✗ `pgrep -f`/`pkill -f` (PID instead).
- New fact = 1 file only (docs = state; memory = preferences/decisions).

## Models and agents

User's standing request (23/12): Sonnet and Haiku first, Opus last. It IS the explicit user request for subagents that tool descriptions ask for: delegate as below without asking again.

| work | who |
|---|---|
| plan, code, docs, judging captures, commits | main session (Sonnet, `.claude/settings.json`) |
| build, test, bench, captures, extraction, AppImage, log triage, dictated doc | agent `xd-mecanique` (Haiku) |
| cause of a crash, freeze or wrong render; RE, gdb, Ghidra | agent `xd-re` (Sonnet high) |
| « where is / who uses » over many files, read-only | agent `Explore` with `model: haiku` |
| 1 question `xd-re` measured and failed | `xd-re` with `model: opus`: its report in the brief, stop condition |

- 1-2 calls of work → do it yourself; from 3 on → agent (its output stays out of this context). Exception: build, AppImage, extraction = ALWAYS `xd-mecanique`, even 1 call.
- Brief = goal, files it may edit, known commands, expected result, stop condition; ✗ repeat the rules (in its definition). Follow-up on the same subject: `SendMessage` to the same agent (`xd-re`: below).
- `xd-re` brief = 1 question: symptom (user's words), reproduction command, working reference, done criterion, already measured/rejected. 2 symptoms = 2 briefs; feature or fix with known cause = main session. `SendMessage` = short correction of that question; new question or budget handback → new agent given report + notes path.
- ≤ 2 agents at once, disjoint files, 1 heavy build. ✗ untyped agent or workflow on Opus.

## Read, search, wait

1 call re-reads the whole context (≈ 60 KB of fresh output) → few, precise calls; independent commands grouped in 1 call.

| need | `tools/xd …` | ✗ instead of |
|---|---|---|
| read code, docs | `lis f…` (several targets): `f.cpp` outline; `f.cpp:Name` function; `f:120` function holding the line; `:Name` same file as previous; `f:40-80`; `d.md:title` section | guessed `sed -n`, `cat` of a file > 15 KB |
| search | `cherche RE [paths]`: tracked files (✗ third-party, generated) with enclosing function, capped (`-n N`), `-i`, `-l` counts; ignored paths (`out/`, logs) if named | `grep -rn` |
| read a log | `log f RE` | `grep`, `tail` in a row |
| wait | `attend f RE --pid P --max S`: pattern and/or process end: 0 seen, 1 timeout, 3 died without it (Bash `timeout` > `--max`, default 110); or background | `sleep` loops |
| noisy command | `muet [--garde RE] cmd…`: output to `out/xd/*.log`, errors + end on failure | raw output |
| several captures | `planche`, then look at that 1 image | 1 Read per capture |

## `tools/xd <cmd>` (`help`, `<cmd> -h`)

| cmd | effect |
|---|---|
| `doctor` | what is missing to build from this clone (tools, submodules, assets, built outputs) + fix command; exit 1 if blocking |
| `status` | git, branches, worktrees, runtime fingerprint, disk, test processes |
| `build` | runtime + codegen if inputs changed (`tools/codegen_reuse.py`) + Dashboard 13604 + avatar editor (`avatar/`) + Kinect ID (`biometric/`) + `libxdmedia.so` (`media/`), XEX linked from data; `ccache` used if installed |
| `runtime [--force]` | `tools/runtime.py ensure` |
| `appimage [--no-build]` | build + `make_appimage.sh` → `out/appimage/XenonDash-Kinect.AppImage` of the main checkout (the only copy), size, sha256 |
| `test [module…]` | fast Python (~5 s, parallel; `test docs outils` = those only); `--suite [premiere menus squelette]` bench (default `menus` ~4 min); `--tout` all (~10 min); `--runtime` catch2 |
| `banc …` | manual try: `essai n [--etat E] [--capteur rec6]` → `joue n mots…` → `fin n`; `liste donnees refs shaders` |
| `jeu <jeu> etat\|construit\|lance\|joue\|image\|shader\|trace\|memoire\|profil\|fin` | generic game by name or title ID: isolated build (`XD_JEUX=<dir>`), play by words (`a start wait:2 shot:n image:n jusqua:RE ecran:x,y=RRGGBB vers:<path of tools/parcours.toml>`; Kinect player `main:x,y[,s] pose:… bouge:s`), render passes → `<n>-passes.png/.txt` in `work/banc/jeu-<TID>/`; `trace <address\|sub_X\|import>…` = calls of the running game (arguments, memory, result, caller), no rebuild; `trace ecrit:<address>` = who writes that word (hardware watchpoint, 4 max, call paths counted); `memoire <address[:bytes]\|p:physical>… [--image WxH] [--apres S]` = its memory (words, statistics, PNG, what changes); `profil [--secs S] [--fil N] [--pour RE]` = CPU per thread (user/kernel), then functions of the busiest + callers; `fin` before a new `lance` |
| `desasm <cible> <adresse>…` | guest disassembly + callers, callees, strings; `-n 0` all, `--ou` enclosing function, `--qui`, `--cpp`, `--vs CIBLE:QUOI` diff; ⚠ VMX128 shown as `.long`/`lxvp` |
| `run [nom] --secs N --env K=V --keep` | Xvfb+lavapipe, data copy, PNG |
| `radv [nom] --secs N --audio --env K=V --out f.png` | weston headless + RADV (real GPU), RSS/CPU per thread, PNG; `--audio`: private null sink → `audio.wav` analysed (nothing leaves the machine); `--appimage [f]`: built AppImage; `--installe`: weston+pulseaudio in user cache (auto at 1st run) |
| `png in out` | PPM/XWD → PNG (`tools/ppm2png.py`) |
| `planche out in…` | several captures → 1 PNG (`--echelle 2 --colonnes 2`) |
| `log f [RE]` | Deck log summary: errors, freezes, skeletons, presents, Kinect/mics/launches/modules; RE: its lines, repeats merged (count, last) |
| `deck-report f` | Deck checklist: session log → report (`AppImage --checklist` writes it); report `.json` → `REPRISE.md` « Deck validation » table (`--apply` writes) |
| `kinect-check [args]` | `tools/kinect/kinect_probe.cpp` built in `out/kinect_probe` (default `check`; `audio [s] [f.wav]`, `info`…), no Dashboard |
| `tokens [--jours 7]` | Claude Code tokens spent on this repo (local transcripts, worktrees included): last period vs previous, context size, agents, `xd-re` runs (count, median calls, cost share of those > 150), sessions |
| `exports <dossier> [--tous]` | stub and HLE XAM calls summed from `RT_EXPORT_STATS=<dossier>` runs |
| `clean [--tout]` | test processes of this checkout, unused temp files, worktree `out/`; `--tout`: other sessions' processes too (⚠ kills their work) |
| `sync [--garde]` | clean tree needed; bench reminder if rendering/runtime changed; `test` (failure = no push), `push origin HEAD:main`, ff local main (if main checkout clean); then no trace: finished worktrees INCLUDING the current one (Claude session: `ExitWorktree` keep afterwards; `--garde` = keep it, mid-work delivery), merged or rebased-equivalent branches local + origin, tool temp files idle > 2 h, `out/xd` logs > 1 day + its own; ends with what stays and why: undelivered commits, uncommitted work, own data in `work/`, in use by a process, brand new (`tools/nettoyage.py`) |
| `worktree n` | throwaway worktree + assets (hardlinks) + submodules + main checkout's built runtime and generated code (copies) |

Off-terminal = quiet by default: tool output to `out/xd/*.log`, screen = 1 line + errors/end on failure (`-v` or `XD_QUIET=0`: everything). `--dry-run`: `build appimage run clean sync worktree`. Cold: runtime 3-10 min, codegen ~10 s, Dashboard + avatar ~14 (ccache 32 %). Required: `dashboards/2.0.13604.0/assets/` (outside repo).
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
| `git show a3b684cf:docs/historique/<f>.md` | deleted archive (dated narratives, French: `jeux kinect ngpu_core plan-2026-12 reprise-2026-12 technique xam_recompile`): ✗ read unless needed |
