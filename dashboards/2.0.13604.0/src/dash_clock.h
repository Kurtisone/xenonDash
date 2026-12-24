#pragma once

namespace dash::clock {
// Au lancement : reapplique a l'horloge invitee l'ecart regle par l'utilisateur (<DataRoot>/horloge.txt, en 100 ns).
// L'horloge de l'hote n'est jamais modifiee.
void Restore();
}  // namespace dash::clock
