# dash 2.0.13604.0 (Dashboard Kinect) avec XAM 13604 recompilé (modules Runtime) : seule variante 13604 depuis le 2026-11-26
# (l'ancienne variante sans XAM, dont celle-ci était une copie, est supprimée ; ses overrides de dash.xex sont ici).
#
# Le boilerplate du runtime est dans generated/runtime.cmake (écrit par `runtime codegen`), après cmake/xenondash_runtime.cmake.

cmake_minimum_required(VERSION 3.25)
project(dash LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Cohérence generated/ <-> entrées du codegen : tools/regen_xam_modules.py écrit generated/inputs.sha256 (empreinte du manifeste,
# des overrides et des XEX listés). Si les entrées ont changé depuis la génération, le code généré est périmé : on arrête le
# configure au lieu de compiler un mélange. Même calcul que inputs_digest() de l'outil (lignes « chemin:sha256 » triées).
# Contournement ponctuel : -DXD_SKIP_GENERATED_CHECK=ON. Régénération : python3 tools/regen_xam_modules.py.
if(NOT XD_SKIP_GENERATED_CHECK)
    set(_xd_stamp ${CMAKE_CURRENT_SOURCE_DIR}/generated/inputs.sha256)
    if(EXISTS ${_xd_stamp})
        file(READ ${CMAKE_CURRENT_SOURCE_DIR}/dash_manifest.toml _xd_man)
        string(REGEX MATCHALL "(^|\n)file_path = \"[^\"]+\"" _xd_fp "${_xd_man}")
        set(_xd_rels dash_manifest.toml dash_overrides.toml overrides.toml)
        foreach(_m ${_xd_fp})
            string(REGEX REPLACE "^\n?file_path = \"([^\"]+)\"" "\\1" _r "${_m}")
            list(APPEND _xd_rels "${_r}")
        endforeach()
        file(GLOB _xd_ov RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/*overrides.toml ${CMAKE_CURRENT_SOURCE_DIR}/overrides/*.toml)
        list(APPEND _xd_rels ${_xd_ov})
        list(REMOVE_DUPLICATES _xd_rels)
        list(SORT _xd_rels)
        set(_xd_text "")
        foreach(_r ${_xd_rels})
            if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_r})
                file(SHA256 ${CMAKE_CURRENT_SOURCE_DIR}/${_r} _h)
            else()
                set(_h absent)
            endif()
            string(APPEND _xd_text "${_r}:${_h}\n")
        endforeach()
        string(SHA256 _xd_now "${_xd_text}")
        file(STRINGS ${_xd_stamp} _xd_then LIMIT_COUNT 1)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_xd_stamp} ${CMAKE_CURRENT_SOURCE_DIR}/dash_manifest.toml)
        if(NOT _xd_now STREQUAL _xd_then)
            message(FATAL_ERROR "generated/ périmé : les entrées du codegen (manifeste, overrides, XEX) ont changé depuis la "
                                "dernière génération (empreinte ${_xd_then}, actuelle ${_xd_now}). Lancer "
                                "python3 tools/regen_xam_modules.py puis relancer le configure (ou -DXD_SKIP_GENERATED_CHECK=ON).")
        endif()
    else()
        message(WARNING "generated/inputs.sha256 absent : cohérence generated/ <-> entrées non vérifiée "
                        "(python3 tools/regen_xam_modules.py l'écrit).")
    endif()
endif()

# Runtime du dépôt (runtime/) : construit ou reconstruit automatiquement quand ses sources changent (cmake/xenondash_runtime.cmake).
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/xenondash_runtime.cmake)
include(generated/runtime.cmake)

# Module XAM (cible dash_xam, créée par generated/dash/dll_targets.cmake) : le gabarit du codegen (runtime/, commit e28335b) ne
# range plus {projet}_register.cpp dans les sources : RuntimeModule_Register / RuntimeModule_GetImageInfo manquaient dans la DLL
# (« RuntimeModule_Register not found »). On ajoute le fichier généré à la cible. À retirer quand le gabarit le rétablit
# (docs/xam_recompile.md).
if(TARGET dash_xam)
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/generated/xam/dash_register.cpp)
endif()

# Module hud.xex (cible dash_hud, palier G) : même contournement du registre, plus les imports XAM routés vers XAM
# recompilé (src_hud/hud_xam_imports.cpp, produit par tools/gen_module_xam_imports.py).
if(TARGET dash_hud)
    target_sources(dash_hud PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/generated/dash/hud/dash_register.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src_hud/hud_xam_imports.cpp)
    target_include_directories(dash_hud PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src)
endif()

# Modules XUI du HUD de XAM (palier N3) : vk.xex (clavier virtuel), ..., Guide.AvatarMiniCreator.xex (cible nommée par le codegen
# d'après le fichier : Guide_AvatarMiniCreator). Même procédé que dash_hud ; imports `xam.xex`
# produits par tools/gen_module_xam_imports.py dans src_xui/<nom>_xam_imports.cpp.
# Guide.AvatarMiniCreator.xex n'est pas versionné (fichier Microsoft) : sans lui, le module d'avatar n'est pas généré et XAM
# refuse la création d'avatar (XexLoadImage refusé : module non recompilé). On le signale au lieu de l'omettre en silence.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/Guide.AvatarMiniCreator.xex)
    message(WARNING "assets/sep/Guide.AvatarMiniCreator.xex absent : module d'avatar (dash_Guide_AvatarMiniCreator) non "
                    "construit, création d'avatar indisponible. Copier le fichier depuis la mise à jour (dossier $SystemUpdate) "
                    "puis relancer tools/regen_xam_modules.py.")
elseif(NOT TARGET dash_Guide_AvatarMiniCreator)
    message(WARNING "assets/sep/Guide.AvatarMiniCreator.xex présent mais module d'avatar non généré : relancer tools/regen_xam_modules.py")
endif()
foreach(xui_mod vk signin createprofile gamerprofile deviceselector ximecore Guide_AvatarMiniCreator dashnui nuihud dash_nuihub Dash_NuiTroubleshooter dash_NuiFirstUse dash_natalpregame dash_firstuse Guide_NuiTroubleshooter
        Dash_FieldCalibration Dash_Kiosk Dash_AttractionScreen dash_ExtraAVCodecs Dash_MP_Offline livepack Xam_Community Xam_LiveMessenger Xam_WordRegister natalsu)
    if(TARGET dash_${xui_mod})
        target_sources(dash_${xui_mod} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/generated/dash/${xui_mod}/dash_register.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/${xui_mod}_xam_imports.cpp)
        target_include_directories(dash_${xui_mod} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src)
    endif()
endforeach()

# dashnui.xex (runtime NUI de Kinect, chargé par dash.xex) : fichier non versionné (assets/sep/dashnui.xex, copie de 20352400/dashnui.xex de la
# mise à jour). Ses 100 imports par ordinal de dash.xex (D3D du Dashboard) sont définis dans src_xui/dashnui_dash_imports.cpp (produit par
# tools/gen_nui_dash_imports.py) : ils appellent dash::nui::CallDashExport (common/src/kernel_nui_imports.cpp).
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/dashnui.xex)
    message(WARNING "assets/sep/dashnui.xex absent : module NUI (dash_dashnui) non construit, pas de Kinect dans le Dashboard.")
endif()
if(TARGET dash_dashnui)
    target_sources(dash_dashnui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/dashnui_dash_imports.cpp)
endif()

# nuihud.xex (fenêtres du Guide Kinect, chargé par XAM pour XamShowNuiGuideUI) et dash.nuihub.xex (Kinect Hub, chargé par dash.xex) : fichiers
# non versionnés (assets/sep/, copies de 20352400/ de la mise à jour). Les imports de dash.xex (132) et de dashnui.xex (5) de dash.nuihub.xex sont
# définis dans src_xui/dash_nuihub_dash_imports.cpp (tools/gen_nui_dash_imports.py ; dash::nui::CallDashExport / CallModuleExport).
foreach(nui_xex nuihud dash.nuihub)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/${nui_xex}.xex)
        message(WARNING "assets/sep/${nui_xex}.xex absent : module ${nui_xex} non construit (Guide Kinect / Kinect Hub indisponibles).")
    endif()
endforeach()
# Guide.NuiTroubleshooter.xex (Kinect Tuner, chargé par XAM pour XamShowNuiTroubleshooterUI) : aucun import hors xam.xex / noyau.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/Guide.NuiTroubleshooter.xex)
    message(WARNING "assets/sep/Guide.NuiTroubleshooter.xex absent : module Guide_NuiTroubleshooter non construit (Kinect Tuner indisponible).")
endif()
if(TARGET dash_dash_nuihub)
    target_sources(dash_dash_nuihub PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/dash_nuihub_dash_imports.cpp)
endif()
# Dash.NuiTroubleshooter.lex (calibration audio du Kinect Tuner, chargé par dash.xex via XdfLoadXexFromCache) : assets/sep/, non versionné.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/Dash.NuiTroubleshooter.lex)
    message(WARNING "assets/sep/Dash.NuiTroubleshooter.lex absent : calibration audio du Kinect Tuner indisponible (retour à l'accueil).")
endif()
if(TARGET dash_Dash_NuiTroubleshooter)
    target_sources(dash_Dash_NuiTroubleshooter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/Dash_NuiTroubleshooter_dash_imports.cpp)
endif()
# dash.NuiFirstUse.xex et dash.natalpregame.xex (OOBE Kinect, applications du Dashboard) : assets/sep/, non versionnés ; imports de dash.xex
# (et de dashnui.xex) par ordinal : src_xui/<module>_dash_imports.cpp (tools/gen_nui_dash_imports.py).
foreach(fu_xex dash.NuiFirstUse dash.natalpregame dash.firstuse)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/sep/${fu_xex}.xex)
        message(WARNING "assets/sep/${fu_xex}.xex absent : module ${fu_xex} non construit (OOBE Kinect indisponible).")
    endif()
endforeach()
foreach(fu_mod dash_NuiFirstUse dash_natalpregame dash_firstuse)
    if(TARGET dash_${fu_mod})
        target_sources(dash_${fu_mod} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/${fu_mod}_dash_imports.cpp)
    endif()
endforeach()

# Autres extensions et applications du Dashboard (partition système étendue) : imports de dash.xex par ordinal.
foreach(sep_mod Dash_FieldCalibration Dash_Kiosk Dash_AttractionScreen dash_ExtraAVCodecs Dash_MP_Offline livepack)
    if(TARGET dash_${sep_mod})
        target_sources(dash_${sep_mod} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xui/${sep_mod}_dash_imports.cpp)
    endif()
endforeach()

# Crochets D3D de XAM (palier N2) : définitions fortes des sub_<adresse> de la bibliothèque D3D liée dans xam.xex ;
# elles appellent hudd3d_call (exécutable : src/hud_d3d_trace.cpp, puis native_gpu/src/hud_front.cpp).
if(TARGET dash_xam)
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_d3d/xam_d3d_hooks.cpp)
    target_include_directories(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_d3d)
endif()

# Correctifs de comportement de XAM recompilé (palier N4) : définitions fortes de sub_<adresse> (même mécanisme que les crochets D3D).
if(TARGET dash_xam)
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_input_patch.cpp)
    # Diagnostic de la boucle d'image du HUD (DASH_HUD_LOOP_TRACE=1), sans effet sinon.
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_hud_trace.cpp)
    # Changement de fibre interne de XAM (sub_819BF2E0) : bascule réelle de pile hôte (ucontext, pile mmap avec page de garde).
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_fiber_switch.cpp)
    # Notifications de XAM que le Dashboard attend sur le HLE (navigation vers les bibliothèques du Guide).
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_notify_patch.cpp)
    # Police de XAM contenant le glyphe Gamerscore (« <score> G » du Guide et des succès).
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_font_patch.cpp)
    # Légende X des boîtes de message de l'hôte (boîte « recompilation recommandée »).
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src_xam_patch/xam_box_legend.cpp)
    # Conteneurs video du lecteur hote (.mkv, .webm...) ajoutes a la liste du navigateur de medias de XAM.
    target_sources(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src/dash_media_extensions.cpp)
    target_include_directories(dash_xam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src)
endif()

# Code partagé entre versions (bibliothèque OBJECT : tous les hooks sont liés)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../common xenondash_common)

# Sources propres à la version : main.cpp, plus tout autre src/*.cpp (stubs d'imports, hooks de diagnostic...)
file(GLOB DASH_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)

# Imports de dash.xex sans accroche de common/ : routage vers XAM recompilé, sauf la liste xam_hle.txt (docs/xam_recompile.md).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(XD_DASH_IMPORTS ${CMAKE_CURRENT_BINARY_DIR}/dash_xam_imports.cpp)
file(GLOB XD_DASH_GENERATED CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/generated/dash/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/generated/dash/*.h)
# Éditeur d'avatar chargé dans le processus (swap de titre, par défaut) : ses imports sont routés avec ceux de dash.xex.
set(XD_AVATAR_GEN ${CMAKE_CURRENT_SOURCE_DIR}/avatar/generated/avatar)
set(XD_AVATAR_ROUTE)
set(XD_AVATAR_ROUTE_DEPENDS)
if(EXISTS ${XD_AVATAR_GEN}/sources.cmake)
    set(XD_AVATAR_ROUTE --aussi ${XD_AVATAR_GEN})
    file(GLOB XD_AVATAR_ROUTE_DEPENDS CONFIGURE_DEPENDS ${XD_AVATAR_GEN}/*.cpp ${XD_AVATAR_GEN}/*.h)
endif()
add_custom_command(
    OUTPUT ${XD_DASH_IMPORTS}
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_title_xam_imports.py
            ${CMAKE_CURRENT_SOURCE_DIR}/generated/dash ${XD_DASH_IMPORTS} --dashboard ${CMAKE_CURRENT_SOURCE_DIR}/xam_hle.txt
            ${XD_AVATAR_ROUTE}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/gen_title_xam_imports.py ${CMAKE_CURRENT_SOURCE_DIR}/xam_hle.txt
            ${XD_DASH_GENERATED} ${XD_AVATAR_ROUTE_DEPENDS}
    VERBATIM)
list(APPEND DASH_SOURCES ${XD_DASH_IMPORTS})

if(WIN32)
    add_executable(dash WIN32 ${DASH_SOURCES})
else()
    add_executable(dash ${DASH_SOURCES})
endif()

target_link_libraries(dash PRIVATE xenondash_common)
# Lecteur multimedia hote (adresses propres a 13604), sous l'interface de lecture d'origine.
target_sources(dash PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src/dash_media_player.cpp)
target_include_directories(dash PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src)

# Rendu natif D3D : Dashboard par native_gpu/front_profile.cpp, HUD de XAM par native_gpu/src/hud_front.cpp (palier N2).
# Le rendu natif est le seul chemin (le repli présentateur du runtime / ImGui a été retiré).
set(NGPU_PROFILE 13604 CACHE STRING "Version du D3D invité (native_gpu/CMakeLists.txt)" FORCE)
set(NGPU_HUD ON CACHE BOOL "Facade du HUD de XAM" FORCE)
# Éditeur d'avatar en processus (swap de titre) : façade avatar13604 compilée pour libdash_avatar.so si son code est généré (avatar/).
if(EXISTS ${XD_AVATAR_GEN}/sources.cmake)
    set(NGPU_AVATAR_MODULE ON CACHE BOOL "Façade avatar13604 pour libdash_avatar.so" FORCE)
else()
    set(NGPU_AVATAR_MODULE OFF CACHE BOOL "Façade avatar13604 pour libdash_avatar.so" FORCE)
endif()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../native_gpu xenondash_native_gpu)
target_link_libraries(dash PRIVATE xenondash_native_gpu)
target_compile_definitions(dash PRIVATE DASH_NATIVE_GPU=1)
# Le module XAM (DLL chargée par dlopen) appelle des fonctions de l'exécutable (accroches [[midasm_hook]] de
# overrides/xam_overrides.toml, src/xam_neutralize.cpp) : leurs symboles doivent figurer dans la table dynamique de l'exécutable.
set_target_properties(dash PROPERTIES ENABLE_EXPORTS ON)
runtime_setup_target(dash)
# libruntime.so à côté de dash (et des libdash_*.so) : lancement sans LD_LIBRARY_PATH.
xd_runtime_beside(dash)

# Éditeur d'avatar recompilé comme module (cible dash_avatar) : chargé à la place de dash.xex par le swap de titre
# (common/src/dash_title_swap.cpp, par défaut). Code = celui du projet avatar/ (`runtime codegen avatar_manifest.toml`, fait par
# tools/xd build avant ce configure) ; façade D3D = native_gpu profil avatar13604 liée dans la bibliothèque. -Bsymbolic : les symboles
# sub_92xxxxxx de l'éditeur et ceux de dash.xex (même base 0x92000000) portent les mêmes noms ; chacun doit se lier à son propre code.
if(TARGET xenondash_native_gpu_avatar)
    set(_xd_av_saved ${GENERATED_SOURCES})
    include(${XD_AVATAR_GEN}/sources.cmake)
    set(XD_AVATAR_SOURCES ${GENERATED_SOURCES})
    set(GENERATED_SOURCES ${_xd_av_saved})
    set_source_files_properties(${XD_AVATAR_SOURCES} PROPERTIES COMPILE_OPTIONS "${RUNTIME_RECOMP_OPTIONS}")
    add_library(dash_avatar SHARED ${XD_AVATAR_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src_avatar/avatar_module.cpp
        ${XD_AVATAR_GEN}/avatar_register.cpp)  # RuntimeModule_Register : absent de sources.cmake (comme dash_xam)
    target_include_directories(dash_avatar PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${XD_AVATAR_GEN})
    target_link_libraries(dash_avatar PRIVATE runtime::runtime xenondash_native_gpu_avatar)
    runtime_apply_recomp_settings(dash_avatar "${XD_AVATAR_GEN}/avatar_pch.h")
    set_target_properties(dash_avatar PROPERTIES CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
    target_link_options(dash_avatar PRIVATE -Wl,-Bsymbolic -Wl,--exclude-libs,ALL)
    runtime_configure_module_target(dash_avatar HOST dash)
endif()
