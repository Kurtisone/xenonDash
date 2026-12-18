// xenondash common - accès à la fonction du runtime qu'un RT_HOOK_RAW de l'exécutable remplace.
//
// Sous Linux, libruntime.so référence ses propres exports par la GOT : la table de registre du runtime
// (runtime::ppc::FindPPCFuncByName) pointe sur le hook de l'exécutable (interposition ELF) et un repli par cette table
// s'appellerait lui-même. dlsym(RTLD_NEXT) depuis l'exécutable renvoie la définition suivante, celle du runtime. Sous
// Windows, les DLL ne s'interposent pas : la table de registre suffit.
#pragma once

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>

namespace dash {

inline PPCFunc* RuntimeFunction(const char* sym) {
#if defined(_WIN32)
  return runtime::ppc::FindPPCFuncByName(sym);
#else
  return reinterpret_cast<PPCFunc*>(dlsym(RTLD_NEXT, sym));
#endif
}

}  // namespace dash
