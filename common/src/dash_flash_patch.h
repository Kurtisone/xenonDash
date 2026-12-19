#pragma once
#include <cstdint>
#include <vector>

namespace dash::xamrt {
// Remplace, dans l'image invitée de dash.xex, les libellés de la ligne « Reference Levels » (Console Settings > Display) par le choix du
// mode de fenêtre (fenêtré / sans bordures / plein écran), dans toutes les langues du Dashboard. À appeler avant que le Dashboard ne
// lise ses ressources. Retourne le nombre d'archives modifiées. Rien n'est écrit sur disque.
int PatchResidentArchives(uint8_t* membase, uint32_t base, uint32_t size);

// Applique les remplacements à une archive consoles (octets) ; vide si le format est inattendu.
std::vector<uint8_t> PatchConsolesXzp(const std::vector<uint8_t>& xzp);
}  // namespace dash::xamrt
