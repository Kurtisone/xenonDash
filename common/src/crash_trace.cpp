// Trace minimale d'un plantage (signal fatal) sur stderr, pour le journal de session de l'AppImage (tools/appimage/AppRun).
//
// Installée avant main() (constructeur), donc AVANT le gestionnaire d'exceptions du runtime
// (runtime/src/core/exception_handler_posix.cpp) : celui-ci garde notre gestionnaire comme « gestionnaire d'origine » et ne
// nous chaîne que les signaux qu'il ne traite pas lui-même (les fautes MMIO de l'invité restent les siennes). On écrit le signal,
// l'adresse fautive, le fil et la pile hôte (backtrace_symbols_fd : symboles exportés, sinon module+décalage, à résoudre avec
// addr2line sur le binaire non dépouillé), puis on rétablit l'action par défaut et on relève le signal (code de sortie inchangé).
// Rien n'est alloué dans le gestionnaire (backtrace() est préchargé au démarrage). DASH_CRASH_TRACE=0 : désactivé.

#include <execinfo.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace {

void PutStr(const char* s) {
  if (s) (void)!write(2, s, std::strlen(s));
}

void PutHex(uintptr_t v) {
  char buf[19];
  buf[0] = '0';
  buf[1] = 'x';
  for (int i = 0; i < 16; ++i) buf[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 0xF];
  buf[18] = 0;
  PutStr(buf);
}

void PutDec(long v) {
  char tmp[24], out[24];
  int n = 0;
  const bool neg = v < 0;
  unsigned long u = neg ? 0ul - static_cast<unsigned long>(v) : static_cast<unsigned long>(v);
  do {
    tmp[n++] = static_cast<char>('0' + u % 10);
    u /= 10;
  } while (u && n < 22);
  if (neg) tmp[n++] = '-';
  for (int i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
  out[n] = 0;
  PutStr(out);
}

const char* SigName(int sig) {
  switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "?";
  }
}

long g_owner = 0;  // fil qui écrit la trace

void OnFatal(int sig, siginfo_t* info, void* /*uctx*/) {
  const long self = static_cast<long>(syscall(SYS_gettid));
  long owner = 0;
  if (!__atomic_compare_exchange_n(&g_owner, &owner, self, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && owner != self) {
    // Un autre fil a planté juste avant : le laisser finir sa trace (il relève ensuite le signal, qui termine le processus).
    for (;;) pause();
  }
  if (owner == 0) {  // sinon : faute pendant l'écriture de la trace, on termine
    PutStr("\n*** XenonDash : plantage, signal ");
    PutDec(sig);
    PutStr(" (");
    PutStr(SigName(sig));
    PutStr("), adresse ");
    PutHex(info ? reinterpret_cast<uintptr_t>(info->si_addr) : 0);
    PutStr(", code ");
    PutDec(info ? info->si_code : 0);
    PutStr(", fil ");
    PutDec(self);
    PutStr("\n*** pile hôte :\n");
    void* frames[64];
    const int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, 2);
    PutStr("*** fin de la trace (addr2line -e <binaire> <décalage> pour les adresses sans nom)\n");
  }
  struct sigaction dfl;
  std::memset(&dfl, 0, sizeof(dfl));
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigaction(sig, &dfl, nullptr);
  raise(sig);
}

__attribute__((constructor)) void InstallCrashTrace() {
  const char* off = std::getenv("DASH_CRASH_TRACE");
  if (off && off[0] == '0') return;
  void* warm[2];
  (void)backtrace(warm, 2);  // charge libgcc_s maintenant : ni dlopen ni malloc dans le gestionnaire
  // Pile de secours du fil principal : sans elle, un débordement de pile tue le processus sans trace. Les fils du runtime ont la leur
  // (runtime/src/core/threading_posix.cpp).
  static char stack[64 * 1024];
  stack_t alt;
  std::memset(&alt, 0, sizeof(alt));
  alt.ss_sp = stack;
  alt.ss_size = sizeof(stack);
  sigaltstack(&alt, nullptr);
  struct sigaction sa;
  std::memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = OnFatal;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
}

}  // namespace
