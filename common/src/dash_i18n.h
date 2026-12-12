// Textes du Dashboard hôte (boîtes et notifications de construction/lancement) dans la langue de la console
// (XConfig 3/0x0009, dash::xconfig::Language) ; anglais si la langue n'a pas de traduction.
#pragma once

#include <string>
#include <string_view>

namespace dash::i18n {

enum class Msg {
  kProgress,       // « {pourcentage} »
  kStep,           // « {index}/{total} »
  kStartFirst,
  kStartEta,       // « {minutes} »
  kStartLong,
  kStartAuto,
  kStartNotify,
  kStatusHead,
  kElapsed,        // « {minutes} »
  kLog,            // « {chemin} »
  kHide,
  kOk,
  kFailHead,
  kFailUnsupported,
  kFailUnusable,
  kFailToolchain,  // « {outils} »
  kFailTimeout,
  kFailBuild,
  kFailDetails,
  kReady,          // « {jeu} »
  kCount
};

// Texte du message (gabarit fmt : {} remplacés par Format).
const char* Text(Msg m);
std::string Format(Msg m, std::string_view a = {}, std::string_view b = {});
// Nom affiché d'une étape de tools/recipe_build.py (identify, prepare, extract, scaffold, codegen, shaders, compile, bootstrap).
std::string StageName(std::string_view stage);
// Phrase de la cause d'un échec (kind : unsupported, unusable, toolchain, timeout, build ; detail = outils manquants).
std::string FailReason(std::string_view kind, std::string_view detail);

}  // namespace dash::i18n
