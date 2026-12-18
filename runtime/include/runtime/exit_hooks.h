#pragma once
// Fonctions hôte à appeler avant la sortie du processus. Le runtime sort par std::_Exit (pas d'atexit ni de destructeurs
// statiques) : un périphérique hôte laissé actif le reste après la fin du processus (Kinect : projecteur IR et LED allumés,
// mesuré sur Steam Deck le 2026-12-05). Chaque fonction doit être bornée dans le temps ; RunExitHooks ne les exécute qu'une fois.
// Jamais appelées par le chien de garde de sortie forcée (aucun verrou ni allocation permis là).
#include <atomic>
#include <mutex>
#include <vector>

namespace runtime {

using ExitHook = void (*)();

namespace detail {
inline std::mutex& ExitHooksMutex() {
  static std::mutex m;
  return m;
}
inline std::vector<ExitHook>& ExitHooks() {
  static std::vector<ExitHook> v;
  return v;
}
inline std::atomic<bool>& ExitHooksRan() {
  static std::atomic<bool> ran{false};
  return ran;
}
}  // namespace detail

inline void AddExitHook(ExitHook hook) {
  std::lock_guard<std::mutex> l(detail::ExitHooksMutex());
  detail::ExitHooks().push_back(hook);
}

inline void RunExitHooks() {
  if (detail::ExitHooksRan().exchange(true)) return;
  std::vector<ExitHook> hooks;
  {
    std::lock_guard<std::mutex> l(detail::ExitHooksMutex());
    hooks = detail::ExitHooks();
  }
  for (ExitHook h : hooks) h();
}

}  // namespace runtime
