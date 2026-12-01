// dash - clavier → manette adapté au Dashboard.
//
// Le pilote "mnk" du runtime est réglé pour un jeu de tir (ZQSD = stick gauche, flèches = stick
// droit, Maj+flèches = croix). Le Dashboard se pilote surtout à la croix et avec A/B :
// on active le pilote par défaut et on remplace chaque raccourci QUI A ENCORE SA VALEUR
// D'ORIGINE (une valeur passée en ligne de commande, --keybind_a=..., est respectée).
//
// Les noms de touches désignent des positions physiques QWERTY (scancodes) : sur un clavier
// AZERTY, "Q" est la touche A, "W" la touche Z, etc.

#pragma once

#include <cstdlib>
#include <string>

#include <rex/cvar.h>
#include <rex/input/flags.h>

REXCVAR_DECLARE(bool, mnk_mode);
REXCVAR_DECLARE(std::string, keybind_a);
REXCVAR_DECLARE(std::string, keybind_b);
REXCVAR_DECLARE(std::string, keybind_x);
REXCVAR_DECLARE(std::string, keybind_y);
REXCVAR_DECLARE(std::string, keybind_left_shoulder);
REXCVAR_DECLARE(std::string, keybind_right_shoulder);
REXCVAR_DECLARE(std::string, keybind_left_trigger);
REXCVAR_DECLARE(std::string, keybind_right_trigger);
REXCVAR_DECLARE(std::string, keybind_dpad_up);
REXCVAR_DECLARE(std::string, keybind_dpad_down);
REXCVAR_DECLARE(std::string, keybind_dpad_left);
REXCVAR_DECLARE(std::string, keybind_dpad_right);
REXCVAR_DECLARE(std::string, keybind_rstick_up);
REXCVAR_DECLARE(std::string, keybind_rstick_down);
REXCVAR_DECLARE(std::string, keybind_rstick_left);
REXCVAR_DECLARE(std::string, keybind_rstick_right);
REXCVAR_DECLARE(std::string, keybind_back);
REXCVAR_DECLARE(std::string, keybind_start);
REXCVAR_DECLARE(std::string, keybind_guide);

namespace dash::input {

inline void Rebind(std::string& bind, const char* runtime_default, const char* dash_value) {
  if (bind == runtime_default) bind = dash_value;
}

// Disposition Dashboard (positions QWERTY) :
//   flèches = croix            Entrée / Espace = A      Échap / Retour arrière = B
//   X = X    Y = Y             Q / E = LB / RB (changer d'onglet)
//   1 / 3 = LT / RT            Tab = Back               P = Start
//   WASD = stick gauche        Maj+flèches = stick droit
inline void ApplyDashKeyboardLayout() {
  REXCVAR_SET(mnk_mode, true);
  Rebind(REXCVAR_GET(keybind_dpad_up), "Shift+Up", "Up");
  Rebind(REXCVAR_GET(keybind_dpad_down), "Shift+Down", "Down");
  Rebind(REXCVAR_GET(keybind_dpad_left), "Shift+Left", "Left");
  Rebind(REXCVAR_GET(keybind_dpad_right), "Shift+Right", "Right");
  Rebind(REXCVAR_GET(keybind_rstick_up), "Up", "Shift+Up");
  Rebind(REXCVAR_GET(keybind_rstick_down), "Down", "Shift+Down");
  Rebind(REXCVAR_GET(keybind_rstick_left), "Left", "Shift+Left");
  Rebind(REXCVAR_GET(keybind_rstick_right), "Right", "Shift+Right");
  Rebind(REXCVAR_GET(keybind_a), "Semicolon,Space", "Return,Space");
  Rebind(REXCVAR_GET(keybind_b), "Quote,Backspace", "Escape,Backspace");
  Rebind(REXCVAR_GET(keybind_x), "L", "X");
  Rebind(REXCVAR_GET(keybind_y), "P", "Y");
  Rebind(REXCVAR_GET(keybind_left_shoulder), "1", "Q");
  Rebind(REXCVAR_GET(keybind_right_shoulder), "3", "E");
  Rebind(REXCVAR_GET(keybind_left_trigger), "Q,I", "1");
  Rebind(REXCVAR_GET(keybind_right_trigger), "E,O", "3");
  Rebind(REXCVAR_GET(keybind_back), "Z,Tab", "Tab");
  Rebind(REXCVAR_GET(keybind_start), "X,Return", "P");
  // Bouton Guide (lame Xbox) : G. Le runtime le laisse VIDE par defaut
  // (REXCVAR_DEFINE_STRING(keybind_guide, "", ...)), ce qui rend le Guide inatteignable au clavier
  // sans option. On le lie ici pour qu'il fonctionne des le premier lancement.
  Rebind(REXCVAR_GET(keybind_guide), "", "G");
}

// Bouton Guide des manettes : le pilote SDL du runtime l'ignore tant que `guide_button` est faux (valeur par défaut), si bien que le
// bouton Xbox d'une manette (« guide » du mappage SDL, aussi « misc1 » du Steam Deck et le pavé tactile PlayStation) n'arrivait jamais
// au Dashboard : seule la touche G ouvrait le Guide. Actif par défaut ; DASH_GUIDE_BUTTON=0 le retire (diagnostic).
inline void ApplyDashGuideButton() {
  const char* e = std::getenv("DASH_GUIDE_BUTTON");
  REXCVAR_SET(guide_button, !(e && e[0] == '0'));
}

}  // namespace dash::input
