// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - ce que le noyau de rendu doit savoir d'un jeu (le « profil de rendu » d'une recette).
//
// Dans Skate1Native ces valeurs etaient des constantes du renderer (liste de vertex shaders d'interface, plage de pitch
// de la scene) ; elles sont ici des donnees fournies par le profil du jeu. Un profil vide convient a un jeu qui n'a
// ni image elargie ni echelle de rendu (Dashboard).

#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace native_gpu {

struct Profile {
  // Cles de microcode des vertex shaders de l'interface : leur place 16:9 est gardee sur une image plus large.
  std::vector<uint64_t> interface_vertex_shaders;
  // Parmi eux, ceux dont l'element vit dans le coin haut droit (minicarte) : ils suivent le bord de l'ecran.
  std::vector<uint64_t> corner_vertex_shaders;
  // Les surfaces dont le pitch est dans cette plage sont « la scene » : echelle de rendu et elargissement
  // (SetRenderScale / SetWidth) ne s'appliquent qu'a elles ; les passes plus petites gardent leur taille.
  uint32_t scene_pitch_min = 1024;
  uint32_t scene_pitch_max = 1280;
  // Frontal PM4 : surfaces MSAA 4x tenues comme une grille d'echantillons (Renderer::MsaaGrid). Jeux recompiles seulement : les
  // calculs de dashnui (Kinect) passent par des surfaces 4x et lisent la position du pixel, que la grille double (aucun squelette).
  bool msaa_grid = false;
  // Les bits d'une cible couleur 32 bits passent a la cible d'un autre format posee sur les memes tuiles EDRAM (au lieu de l'effacer) :
  // distorsion pleine resolution d'Unreal Engine 3, accumulee en 8_8_8_8 par-dessus la scene 7e3 que le jeu reprend ensuite.
  bool edram_color_bits = false;
  // Nombre de dessins apres lequel la liste de commandes part au GPU sans attendre la fin de l'image (0 : une seule soumission par
  // image). Le noyau alterne les files entre deux soumissions, jamais pendant : le suivi du joueur (autre peripherique, nui_front.cpp)
  // attendait la fin de l'image entiere (Kinect Adventures! : 13,5 -> 18 squelettes/s, images/s inchangees, 23/12).
  uint32_t split_draws = 0;

  bool IsInterface(uint64_t key) const {
    return std::find(interface_vertex_shaders.begin(), interface_vertex_shaders.end(), key) !=
           interface_vertex_shaders.end();
  }
  bool IsCornerWidget(uint64_t key) const {
    return std::find(corner_vertex_shaders.begin(), corner_vertex_shaders.end(), key) != corner_vertex_shaders.end();
  }
};

}  // namespace native_gpu
