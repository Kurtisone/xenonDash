// xenondash common - suivi des clients audio inscrits par le titre (kernel_audio_guard.cpp).
#pragma once

namespace dash::audioguard {

// Désinscrit les clients audio inscrits par des fils du titre et jamais désinscrits (le runtime n'en gère que 8 : un titre
// rechargé par swap en laisse un de plus à chaque fois, le 9e FindFreeClient() = -1 plante RegisterClient). Renvoie le nombre
// désinscrit. À appeler fil du titre arrêté.
int UnregisterTitleClients();

}  // namespace dash::audioguard
