// Trace minimale d'un plantage (signal fatal) sur stderr, pour le journal de session de l'AppImage (tools/appimage/AppRun).
//
// Installée avant main() (constructeur), donc AVANT le gestionnaire d'exceptions du runtime
// (runtime/src/core/exception_handler_posix.cpp) : celui-ci garde notre gestionnaire comme « gestionnaire d'origine » et ne
// nous chaîne que les signaux qu'il ne traite pas lui-même (les fautes MMIO de l'invité restent les siennes). On écrit le signal,
// l'adresse fautive, le fil et la pile hôte (backtrace_symbols_fd : symboles exportés, sinon module+décalage, à résoudre avec
// addr2line sur le binaire non dépouillé), puis on rétablit l'action par défaut et on relève le signal (code de sortie inchangé).
// Rien n'est alloué dans le gestionnaire (backtrace() est préchargé au démarrage). DASH_CRASH_TRACE=0 : désactivé.
//
// SIGQUIT : relevé à la demande des piles hôtes de TOUS les fils (gel), le processus continue. Le veilleur de tools/appimage/AppRun
// l'envoie quand le journal du Dashboard ne bouge plus ; à la main : `kill -QUIT <pid>`.

#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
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

// Piles à la demande. Signal temps réel libre (le runtime prend SIGRTMIN + n, runtime/src/core/threading_posix.cpp).
int DumpSignal() { return SIGRTMAX - 2; }
int g_dumped = 0;   // fil interrogé : pile écrite
int g_dumping = 0;  // un seul relevé à la fois

void DumpSelf() {
  char name[17] = {};
  prctl(PR_GET_NAME, name);
  PutStr("*** fil ");
  PutDec(static_cast<long>(syscall(SYS_gettid)));
  PutStr(" (");
  PutStr(name);
  PutStr(")\n");
  void* frames[48];
  const int n = backtrace(frames, 48);
  backtrace_symbols_fd(frames, n, 2);
}

void OnThreadDump(int) {
  const int e = errno;
  DumpSelf();
  __atomic_store_n(&g_dumped, 1, __ATOMIC_SEQ_CST);
  errno = e;
}

// Le fil qui reçoit SIGQUIT écrit sa pile puis fait écrire la sienne à chaque autre fil, l'un après l'autre (200 ms au plus : un fil
// en attente non interruptible ne répond pas). Appels système seuls : un fil gelé peut tenir le verrou de malloc ou du journal.
void OnQuit(int) {
  if (__atomic_exchange_n(&g_dumping, 1, __ATOMIC_SEQ_CST)) return;
  const int e = errno;
  const long pid = getpid(), self = static_cast<long>(syscall(SYS_gettid));
  PutStr("\n*** XenonDash : piles hôtes de tous les fils (SIGQUIT)\n");
  DumpSelf();
  const int dir = open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  alignas(8) char buf[1024];
  struct Entry {  // linux_dirent64
    uint64_t ino;
    int64_t off;
    unsigned short reclen;
    unsigned char type;
    char name[1];
  };
  for (long n; dir >= 0 && (n = syscall(SYS_getdents64, dir, buf, sizeof(buf))) > 0;) {
    for (long pos = 0; pos < n;) {
      const Entry* d = reinterpret_cast<const Entry*>(buf + pos);
      pos += d->reclen;
      long tid = 0;
      for (const char* c = d->name; *c >= '0' && *c <= '9'; ++c) tid = tid * 10 + (*c - '0');
      if (!tid || tid == self) continue;
      __atomic_store_n(&g_dumped, 0, __ATOMIC_SEQ_CST);
      if (syscall(SYS_tgkill, pid, tid, DumpSignal()) != 0) continue;  // fil fini entre-temps
      const timespec ms{0, 1000000};
      for (int i = 0; i < 200 && !__atomic_load_n(&g_dumped, __ATOMIC_SEQ_CST); ++i) nanosleep(&ms, nullptr);
      if (!__atomic_load_n(&g_dumped, __ATOMIC_SEQ_CST)) {
        PutStr("*** fil ");
        PutDec(tid);
        PutStr(" : pas de réponse\n");
      }
    }
  }
  if (dir >= 0) close(dir);
  PutStr("*** fin des piles (addr2line -e <binaire> <décalage> pour les adresses sans nom)\n");
  __atomic_store_n(&g_dumping, 0, __ATOMIC_SEQ_CST);
  errno = e;
}

// Core dump : le journal porte déjà la pile, et l'écriture de plusieurs Go dans systemd-coredump laissait une fenêtre noire figée
// que l'on prenait pour un gel (Deck 23/12). RLIMIT_CORE = 1 : aucun core, même à travers un tube (0 n'y suffit pas).
// DASH_CORE=1 : core gardé, sans la mémoire partagée de l'invité (coredump_filter 0x31).
void LimitCoreDump() {
  const char* keep = std::getenv("DASH_CORE");
  if (keep && keep[0] == '1') {
    const int fd = open("/proc/self/coredump_filter", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
      (void)!write(fd, "0x31", 4);
      close(fd);
    }
    return;
  }
  rlimit limit;
  if (getrlimit(RLIMIT_CORE, &limit) != 0 || limit.rlim_max < 1) return;
  limit.rlim_cur = 1;
  setrlimit(RLIMIT_CORE, &limit);
}

__attribute__((constructor)) void InstallCrashTrace() {
  const char* off = std::getenv("DASH_CRASH_TRACE");
  if (off && off[0] == '0') return;
  LimitCoreDump();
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
  // Relevé des piles : appels interrompus repris (SA_RESTART), le processus n'en voit rien.
  struct sigaction dump;
  std::memset(&dump, 0, sizeof(dump));
  dump.sa_flags = SA_RESTART | SA_ONSTACK;
  sigemptyset(&dump.sa_mask);
  dump.sa_handler = OnThreadDump;
  sigaction(DumpSignal(), &dump, nullptr);
  dump.sa_handler = OnQuit;
  sigaction(SIGQUIT, &dump, nullptr);
}

}  // namespace
