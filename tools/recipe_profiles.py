#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Profil D3D d'un jeu -> en-têtes générés (tools/recipe_build.py)."""
import os
import tomllib

import d3d_match

# --------------------------------------------------------------------------------------------------
# Profil D3D -> en-tetes generes
# --------------------------------------------------------------------------------------------------
def gen_d3d_profile(rdir, recipe, dest):
    """d3d_profile.toml -> d3d_profile.generated.h (constantes) + d3d_hooks.generated.inc (crochets D3D)."""
    p = os.path.join(rdir, recipe.get("render", {}).get("profile", "d3d_profile.toml"))
    with open(p, "rb") as f:
        prof = tomllib.load(f)

    def addr(v):
        return int(v, 16) if isinstance(v, str) else int(v)
    h = ["// genere par tools/recipe_build.py depuis d3d_profile.toml : ne pas versionner",
         "#pragma once", "#include <cstdint>", "namespace xd_profile {"]
    h.append(f"constexpr uint32_t kDevice = 0x{addr(prof['device']['address']):08X}u;")
    h.append(f"constexpr uint32_t kStateSize = {prof['device'].get('state_size', 0x3400)};")
    for k, v in prof.get("functions", {}).items():
        h.append(f"constexpr uint32_t k_{k} = 0x{addr(v):08X}u;")
    for k, v in prof.get("constants", {}).items():
        if isinstance(v, int):
            h.append(f"constexpr uint32_t k_{k} = 0x{v:X}u;")
        elif isinstance(v, str):
            h.append(f"constexpr uint32_t k_{k} = 0x{addr(v):08X}u;")
    nl = prof.get("null_gpu", {})
    for k, v in nl.items():
        if isinstance(v, (int, str)):
            h.append(f"constexpr uint32_t kNull_{k} = 0x{addr(v):X}u;")
    pr = prof.get("profile", {})
    h.append("constexpr uint64_t kInterfaceVertexShaders[] = {" +
             ", ".join(f"0x{addr(x):016X}ull" for x in pr.get("interface_vertex_shaders", [])) + ", 0};")
    h.append("constexpr uint64_t kCornerVertexShaders[] = {" +
             ", ".join(f"0x{addr(x):016X}ull" for x in pr.get("corner_vertex_shaders", [])) + ", 0};")
    h.append(f"constexpr uint32_t kScenePitchMin = {pr.get('scene_pitch_min', 1024)};")
    h.append(f"constexpr uint32_t kScenePitchMax = {pr.get('scene_pitch_max', 1280)};")
    h.append("}  // namespace xd_profile")
    with open(os.path.join(dest, "d3d_profile.generated.h"), "w") as f:
        f.write("\n".join(h) + "\n")
    # crochets : chaque [[hook]] = adresse invitee -> appel du facade (avant/apres la fonction d'origine)
    inc = ["// genere par tools/recipe_build.py depuis d3d_profile.toml : ne pas versionner"]
    for hk in prof.get("hook", []):
        a = f"{addr(hk['address']):08X}"
        kind = hk.get("kind", "after")
        if kind == "after":    # appelle la fonction, puis transmet (arguments avant, r3 apres) au facade
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const PPCContext before = ctx; __imp__sub_{a}(ctx, base);"
                       f" XdFrontOnCall(0x{a}u, before, ctx.r3.u32, base); }}")
        elif kind == "before":
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ XdFrontOnCall(0x{a}u, ctx, 0, base); __imp__sub_{a}(ctx, base); }}")
    with open(os.path.join(dest, "d3d_hooks.generated.inc"), "w") as f:
        f.write("\n".join(inc) + "\n")
    return prof


# Roles dont l'appel est suivi par la facade apres la fonction d'origine (arguments d'avant, r3 apres) : methodes du peripherique
AFTER_ROLES = ["BeginVertices", "DrawIndexedVertices", "DrawVertices", "EndVertices", "Clear", "BeginTiling", "Resolve", "BeginIndexedVertices"]


def gen_generic_profile(report, dest, missing_dir):
    """Rapport de d3d_match.analyze -> d3d_profile.generated.h + d3d_hooks.generated.inc + d3d_nullgpu_hooks.generated.inc.
    Seules les fonctions retrouvees a haute confiance sont crochetees (les roles facultatifs absents n'ont pas de crochet)."""
    roles = {k: int(v["addr"], 16) for k, v in report["roles"].items()}
    off = report["offsets"]
    lay = report["layout"]
    ok = lambda r: r in report["roles"] and report["roles"][r]["confidence"] >= d3d_match.MIN_CONFIDENCE \
        and r not in report.get("optional_missing", [])
    h = ["// genere par tools/recipe_build.py (mode generique) depuis tools/d3d_match.py : ne pas versionner",
         "#pragma once", "#include <cstdint>", "namespace xd_profile {"]
    for i, r in enumerate(AFTER_ROLES, 1):
        h.append(f"constexpr uint32_t k_{r} = {i};")
    h.append(f"constexpr uint32_t k_ResolveInner = {len(AFTER_ROLES) + 1};")
    h.append(f"constexpr const char* kMissingShaderDir = \"{missing_dir}\";")
    for k in ("fence_ptr", "fence_value", "drain_ptr_word", "second_word"):
        h.append(f"constexpr uint32_t kNull_{k} = 0x{off[k]:X}u;")
    if "pending_segments" in off:   # lu dans SubmitSegment (XDK 2.0.4802) ; sans le role crochete, le decalage ne sert pas
        h.append(f"constexpr uint32_t kNull_pending_segments = 0x{off['pending_segments']:X}u;")
    # cadence demandee par le titre (native_gpu/src/frame_pace.h) ; 0 : champ introuvable, limite par defaut
    h.append(f"constexpr uint32_t kPresentIntervalOffset = {off.get('present_interval', 0)}u;")
    h.append(f"constexpr uint32_t kNull_vblank_handler = 0x{roles['VblankHandler']:08X}u;")
    # disposition de l'ombre du peripherique lue dans le code du jeu (ngpu_core/src/device_layout.h)
    for k in ("fetch_constants", "vertex_constants", "pixel_constants", "vertex_bool_constants", "pixel_bool_constants",
              "index_buffer", "pixel_shader", "vertex_shader"):
        h.append(f"constexpr uint32_t kLayout_{k} = {lay[k]};")
    h.append("constexpr uint32_t kLayout_register_groups[7] = {" + ", ".join(map(str, lay["register_groups"])) + "};")
    # objet shader de la XDK : decalage du pointeur vers sa partie physique (microcode patche par D3D)
    h.append(f"constexpr uint32_t kShader_physical_ptr = {report.get('shader_physical_ptr', 32)};")
    h.append(f"constexpr bool kDraw_indexed_base_arg = {'true' if report.get('draw_indexed_base_arg', True) else 'false'};   // false : sans sommet de base (LTCG)")
    # surfaces de scene agrandies a la resolution choisie (pitch 1024..1280, comme le Dashboard) ; aucune liste de shaders
    # d'interface : sans elargissement (SetWidth), l'agrandissement est uniforme et n'en a pas besoin
    h += ["constexpr uint64_t kInterfaceVertexShaders[] = {0};", "constexpr uint64_t kCornerVertexShaders[] = {0};",
          "constexpr uint32_t kScenePitchMin = 1024;", "constexpr uint32_t kScenePitchMax = 1280;", "}  // namespace xd_profile"]
    open(os.path.join(dest, "d3d_profile.generated.h"), "w").write("\n".join(h) + "\n")
    inc = ["// genere par tools/recipe_build.py (mode generique) : un crochet par fonction D3D retrouvee par d3d_match.py"]
    hooked = {}
    for r in AFTER_ROLES:
        if not ok(r):
            inc.append(f"// {r} : non retrouvee a haute confiance, pas de crochet")
            continue
        a = f"{roles[r]:08X}"
        hooked[r] = roles[r]
        inner = roles.get("ResolveInner")
        if r == "Resolve" and inner and inner != roles[r] and ok("ResolveInner"):
            # Le jeu appelle aussi la fonction interne directement (Kinect Adventures! : huit appelants contre trois pour l'enveloppe) :
            # les deux sont crochetees, l'appel interne imbrique dans l'enveloppe n'est pas compte deux fois.
            b = f"{inner:08X}"
            hooked["ResolveInner"] = inner
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const PPCContext before = ctx; XdFrontResolveNest(1); __imp__sub_{a}(ctx, base);"
                       f" XdFrontResolveNest(-1); XdFrontOnCall(xd_profile::k_Resolve, before, ctx.r3.u32, base); }}  // Resolve")
            inc.append(f"RT_HOOK_RAW(sub_{b}) {{ const PPCContext before = ctx; __imp__sub_{b}(ctx, base);"
                       f" if (!XdFrontResolveNested()) XdFrontOnCall(xd_profile::k_ResolveInner, before, ctx.r3.u32, base); }}  // ResolveInner")
            continue
        inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const PPCContext before = ctx; __imp__sub_{a}(ctx, base);"
                   f" XdFrontOnCall(xd_profile::k_{r}, before, ctx.r3.u32, base); }}  // {r}")
    a = f"{roles['Swap']:08X}"
    hooked["Swap"] = roles["Swap"]
    # Le peripherique (r3) est passe : un jeu peut en piloter plusieurs depuis plusieurs fils (front.cpp, DeviceRec).
    inc.append(f"RT_HOOK_RAW(sub_{a}) {{ XdFrontOnSwap(base, ctx.r3.u32); __imp__sub_{a}(ctx, base); }}  // Swap")
    if ok("GpuBeginShaderConstantF4"):   # (peripherique, pixel, premier registre, nombre) -> adresse des constantes a ecrire
        a = f"{roles['GpuBeginShaderConstantF4']:08X}"
        hooked["GpuBeginShaderConstantF4"] = roles["GpuBeginShaderConstantF4"]
        inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t device = ctx.r3.u32, pixel = ctx.r4.u32, start = ctx.r5.u32, count = ctx.r6.u32;"
                   f" __imp__sub_{a}(ctx, base); XdFrontOnGpuConstants(base, device, pixel, start, count, ctx.r3.u32); }}  // GpuBeginShaderConstantF4")
    if ok("GpuLoadVertexShaderConstantF4"):   # (peripherique, premier registre, nombre, objet tampon) : le GPU lit les constantes en memoire
        a = f"{roles['GpuLoadVertexShaderConstantF4']:08X}"
        hooked["GpuLoadVertexShaderConstantF4"] = roles["GpuLoadVertexShaderConstantF4"]
        inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t device = ctx.r3.u32, start = ctx.r4.u32, count = ctx.r5.u32, buffer = ctx.r6.u32;"
                   f" __imp__sub_{a}(ctx, base); XdFrontOnLoadVertexConstants(base, device, start, count, buffer); }}  // GpuLoadVertexShaderConstantF4")
    for kind in ("Vertex", "Pixel"):
        inner, wrap = roles.get(f"Create{kind}ShaderInner"), roles[f"Create{kind}Shader"]
        if inner and ok(f"Create{kind}ShaderInner"):   # constructeur sur place (objet = r3, &info = r5, info[0] = conteneur)
            a = f"{inner:08X}"
            hooked[f"Create{kind}ShaderInner"] = inner
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t object = ctx.r3.u32; const uint32_t container = RT_LOAD_U32(ctx.r5.u32);"
                       f" __imp__sub_{a}(ctx, base); XdFrontOnShaderCreate(base, object, container); }}  // Create{kind}ShaderInner")
        else:                                            # enveloppe publique (pFunction = r3) -> objet en r3
            a = f"{wrap:08X}"
            hooked[f"Create{kind}Shader"] = wrap
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t container = ctx.r3.u32; __imp__sub_{a}(ctx, base);"
                       f" XdFrontOnShaderCreate(base, ctx.r3.u32, container); }}  // Create{kind}Shader")
    for kind in ("Vertex", "Pixel"):   # constructeur d'objet appele par le jeu sur un objet qu'il a alloue (objet = r3, partie physique = r4)
        ip = roles.get(f"Create{kind}ShaderInPlace")
        if ip and ok(f"Create{kind}ShaderInPlace"):
            a = f"{ip:08X}"
            hooked[f"Create{kind}ShaderInPlace"] = ip
            inc.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t object = ctx.r3.u32, physical = ctx.r4.u32;"
                       f" __imp__sub_{a}(ctx, base); XdFrontOnShaderCreateInPlace(base, object, physical); }}  // Create{kind}ShaderInPlace")
    open(os.path.join(dest, "d3d_hooks.generated.inc"), "w").write("\n".join(inc) + "\n")
    ng = ["// genere par tools/recipe_build.py (mode generique) : attentes de la XDK D3D, voir null_gpu.cpp"]
    a = f"{roles['WaitFence']:08X}"
    ng.append(f"RT_HOOK_RAW(sub_{a}) {{ ngpu::NullGpuCompleteNow(base, ctx.r3.u32); __imp__sub_{a}(ctx, base); }}  // WaitFence")
    a = f"{roles['WaitDrain']:08X}"
    ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32; ngpu::NullGpuCompleteNow(base, dev);"
              f" const uint32_t idp = ngpu::Be32(base + dev + xd_profile::kNull_fence_ptr);"
              f" if (idp) ngpu::PutBe32(base + idp + xd_profile::kNull_drain_ptr_word, ctx.r4.u32); __imp__sub_{a}(ctx, base); }}  // WaitDrain")
    a = f"{roles['WaitSecond']:08X}"
    ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32; ngpu::NullGpuCompleteNow(base, dev);"
              f" const uint32_t idp = ngpu::Be32(base + dev + xd_profile::kNull_fence_ptr);"
              f" if (idp) ngpu::PutBe32(base + idp + xd_profile::kNull_second_word, ctx.r5.u32); __imp__sub_{a}(ctx, base); }}  // WaitSecond")
    if ok("SubmitSegment") and "pending_segments" in off:
        # D3D compte les segments du tampon de commandes soumis au GPU (`dev + pending_segments`, 826BB348 de Crackdown) et c'est le GPU
        # qui le ramene a zero ; BlockUntilIdle (826BB7D8) scrute ce compteur apres WaitFence. Sans lecteur de flux le GPU nul est
        # toujours a jour : le compteur est remis a zero au retour de la soumission (mesure 15/12 : sans cela le fil principal tourne a vide).
        a = f"{roles['SubmitSegment']:08X}"
        hooked["SubmitSegment"] = roles["SubmitSegment"]
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32; __imp__sub_{a}(ctx, base);"
                  f" if (!XdFrontPm4Mode()) ngpu::PutBe32(base + dev + xd_profile::kNull_pending_segments, 0); }}  // SubmitSegment")
    if ok("InsertCallback"):   # (peripherique, type, fonction, contexte) : le GPU appellerait la fonction a ce point du flux (null_gpu.cpp)
        a = f"{roles['InsertCallback']:08X}"
        hooked["InsertCallback"] = roles["InsertCallback"]
        # Peripherique sans Swap (NUI) : son travail est rendu et ses Resolve relus en memoire invitee avant le rappel (front.cpp).
        ng.append("namespace ngpu { void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context); }")
        ng.append("void XdFrontOnInsertCallback(uint8_t* base, uint32_t device);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32, type = ctx.r4.u32, fn = ctx.r5.u32, context = ctx.r6.u32;"
                  f" __imp__sub_{a}(ctx, base); XdFrontOnInsertCallback(base, dev); ngpu::NullGpuInsertCallback(type, fn, context); }}  // InsertCallback")
    if ok("RunCommandBuffer"):   # (peripherique, jeton, tampon enregistre, selecteur) : la NUI d'un jeu Kinect rejoue sa classification (nui_front.cpp)
        a = f"{roles['RunCommandBuffer']:08X}"
        hooked["RunCommandBuffer"] = roles["RunCommandBuffer"]
        ng.append("void XdFrontRunCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32, cmdbuf = ctx.r5.u32, select_hi = ctx.r6.u32;"
                  f" __imp__sub_{a}(ctx, base); XdFrontRunCommandBuffer(base, dev, cmdbuf, select_hi); }}  // RunCommandBuffer")
        if ok("BeginCommandBuffer") and ok("EndCommandBuffer"):   # les dessins enregistres ne sont pas executes a l'enregistrement (front.cpp)
            ng.append("void XdFrontCommandBufferRecording(uint32_t device, bool recording);")
            for role, on in (("BeginCommandBuffer", "true"), ("EndCommandBuffer", "false")):
                a = f"{roles[role]:08X}"
                hooked[role] = roles[role]
                ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t dev = ctx.r3.u32; __imp__sub_{a}(ctx, base);"
                          f" XdFrontCommandBufferRecording(dev, {on}); }}  // {role}")
    if ok("RunCommandBufferSync"):   # (peripherique, tampon precompile, selecteur) : decor charge avec les donnees du jeu (front.cpp). Avant l'original, qui
        a = f"{roles['RunCommandBufferSync']:08X}"   # vide les drapeaux de l'ombre et lie les surfaces de l'etat courant
        hooked["RunCommandBufferSync"] = roles["RunCommandBufferSync"]
        ng.append("void XdFrontReplayCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ XdFrontReplayCommandBuffer(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32); __imp__sub_{a}(ctx, base); }}  // RunCommandBufferSync")
    if ok("NuiSkeletonGetNextFrame"):   # (delai, trame) : journal du suivi (nui_front.cpp), resultat inchange
        a = f"{roles['NuiSkeletonGetNextFrame']:08X}"
        hooked["NuiSkeletonGetNextFrame"] = roles["NuiSkeletonGetNextFrame"]
        ng.append("void XdFrontNuiSkeletonFrame(uint8_t* base, uint32_t frame, uint32_t result);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t frame = ctx.r4.u32; __imp__sub_{a}(ctx, base);"
                  f" XdFrontNuiSkeletonFrame(base, frame, ctx.r3.u32); }}  // NuiSkeletonGetNextFrame")
    if ok("QueryIssue"):   # (requete, 1 fin / 2 debut) : la reponse que le GPU aurait ecrite (query_front.cpp)
        a = f"{roles['QueryIssue']:08X}"
        hooked["QueryIssue"] = roles["QueryIssue"]
        ng.append(f"void XdFrontOnQueryIssued(uint8_t* base, uint32_t query, uint32_t flags);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ const uint32_t query = ctx.r3.u32, flags = ctx.r4.u32; __imp__sub_{a}(ctx, base); XdFrontOnQueryIssued(base, query, flags); }}  // QueryIssue")
    if ok("CriMvDecodeFrame"):   # (decodeur d'un flux) : images de reference perdues par la bibliotheque video (cri_front.cpp)
        a = f"{roles['CriMvDecodeFrame']:08X}"
        hooked["CriMvDecodeFrame"] = roles["CriMvDecodeFrame"]
        ng.append("void XdFrontBeforeVideoDecode(uint8_t* base, uint32_t decoder);")
        ng.append(f"RT_HOOK_RAW(sub_{a}) {{ XdFrontBeforeVideoDecode(base, ctx.r3.u32); __imp__sub_{a}(ctx, base); }}  // CriMvDecodeFrame")
    open(os.path.join(dest, "d3d_nullgpu_hooks.generated.inc"), "w").write("\n".join(ng) + "\n")
    for r in ("WaitFence", "WaitDrain", "WaitSecond"):
        hooked[r] = roles[r]
    return hooked
