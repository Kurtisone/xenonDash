#pragma once
// Navigation demandée au Dashboard par XAM recompilé : XNotifyBroadcast 0x80040016 (src_xam_patch/xam_notify_patch.cpp la rediffuse
// au HLE). À la notification, dash.xex relit les données de lancement (XamLoaderGetLaunchData, lr 9216F058) ; celles déposées par une
// application système de XAM (Kinect Tuner du Guide) sont dans l'état du chargeur de XAM, pas dans le HLE. Drapeau partagé (en-tête
// seul : dash_xam et xenondash_common sont deux bibliothèques) : vrai entre la rediffusion et la relecture suivante.
#include <atomic>

namespace dash {
inline std::atomic<bool>& XamNavigatePending() {
  static std::atomic<bool> pending{false};
  return pending;
}
}  // namespace dash
