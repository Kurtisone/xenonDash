// tools/stacksample.c : guest stack sampler + guest memory peek/scan, LD_PRELOAD shim (no rebuild). Usage in docs/banc.md.
// gcc -O1 -shared -fPIC -o stacksample.so tools/stacksample.c -lpthread -lm
// LD_PRELOAD : echantillonne les piles hotes (donc les sub_XXXX invitees) des threads dont le nom contient XD_SS_MATCH.
// XD_SS_OUT=<fichier>, XD_SS_MS=<periode>, XD_SS_DEPTH=<frames gardees>, XD_SS_PROC=<comm du processus>
#define _GNU_SOURCE
#include <execinfo.h>
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <sys/uio.h>
#include <math.h>

#define MAXF 48
static void* g_frames[MAXF];
static atomic_int g_n, g_ready;

static void handler(int sig) {
  (void)sig;
  g_n = backtrace(g_frames, MAXF);
  atomic_store(&g_ready, 1);
}

typedef struct { char key[1024]; char comm[32]; int count; } Entry;
static Entry g_e[4096];
static int g_ne;

static unsigned long g_base = 0x100000000UL;
static unsigned rd32(unsigned a){ unsigned v=*(volatile unsigned*)(g_base+a); return __builtin_bswap32(v); }
static void peek(FILE* o) {
  const char* spec = getenv("XD_SS_PEEK"); if (!spec) return;
  char buf[2048]; strncpy(buf, spec, sizeof buf - 1); buf[sizeof buf - 1] = 0;
  fprintf(o, "peek t=%ld\n", (long)time(0));
  for (char* it = strtok(buf, ";"); it; it = strtok(0, ";")) {
    char label[64], type; char addr[64]; unsigned len = 0;
    if (sscanf(it, "%63[^=]=%c@%63[^:]:%u", label, &type, addr, &len) < 3) continue;
    unsigned a; char* p = addr; int deref = 0;
    if (*p == '*') { deref = 1; ++p; }
    unsigned off = 0; char* plus = strchr(p, '+'); if (plus) { *plus = 0; off = (unsigned)strtoul(plus + 1, 0, 10); }
    a = (unsigned)strtoul(p, 0, 16); if (deref) a = rd32(a); a += off;
    if (type == 'b') fprintf(o, "  %s @%08X = %u\n", label, a, *(volatile unsigned char*)(g_base + a));
    else if (type == 'w') fprintf(o, "  %s @%08X = %08X\n", label, a, rd32(a));
    else if (type == 'f') { unsigned v = rd32(a); float f; memcpy(&f, &v, 4); fprintf(o, "  %s @%08X = %g\n", label, a, f); }
    else if (type == 'x') { fprintf(o, "  %s @%08X =", label, a); for (unsigned i = 0; i < (len ? len : 16); ++i) fprintf(o, "%s%02X", (i % 4 == 0) ? " " : "", *(volatile unsigned char*)(g_base + a + i)); fprintf(o, "\n"); }
  }
}
static unsigned g_hits[256]; static int g_nh; static int g_scanned;
static float rdf(unsigned a){ unsigned v=rd32(a); float f; memcpy(&f,&v,4); return f; }
static void scan(const char* file) {
  FILE* f = fopen(file, "r"); if (!f) return;
  float x, y, z, tol; if (fscanf(f, "%f %f %f %f", &x, &y, &z, &tol) != 4) { fclose(f); return; }
  fclose(f); g_scanned = 1; g_nh = 0; { char n2[512]; snprintf(n2, sizeof n2, "%s.done", file); rename(file, n2); }
  static unsigned char page[4096];
  unsigned ranges[][2] = {{0x00010000u,0x10000000u},{0x30000000u,0x50000000u},{0x70000000u,0x80000000u},{0x82000000u,0x84000000u}};
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned long a = ranges[r][0]; a < ranges[r][1] && g_nh < 256; a += 4096) {
      struct iovec l = {page, 4096}, rm = {(void*)(g_base + a), 4096};
      if (process_vm_readv(getpid(), &l, 1, &rm, 1, 0) != 4096) continue;
      for (unsigned o = 0; o + 12 <= 4096 && g_nh < 256; o += 4) {
        unsigned v0 = __builtin_bswap32(*(unsigned*)(page + o)); float a0; memcpy(&a0, &v0, 4);
        if (!(fabsf(a0 - x) <= tol)) continue;
        unsigned v1 = __builtin_bswap32(*(unsigned*)(page + o + 4)); float a1; memcpy(&a1, &v1, 4);
        unsigned v2 = __builtin_bswap32(*(unsigned*)(page + o + 8)); float a2; memcpy(&a2, &v2, 4);
        if (fabsf(a1 - y) <= tol && fabsf(a2 - z) <= tol) g_hits[g_nh++] = (unsigned)a + o;
      }
    }
}
static void* run(void* arg) {
  (void)arg;
  const char* match = getenv("XD_SS_MATCH"); if (getenv("XD_SS_BASE")) g_base = strtoul(getenv("XD_SS_BASE"), 0, 16);
  const char* out = getenv("XD_SS_OUT");
  int ms = getenv("XD_SS_MS") ? atoi(getenv("XD_SS_MS")) : 20;
  int depth = getenv("XD_SS_DEPTH") ? atoi(getenv("XD_SS_DEPTH")) : 12;
  void* warm[4]; backtrace(warm, 4);
  struct sigaction sa = {0}; sa.sa_handler = handler; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_RESTART;
  int sig = SIGRTMIN + 3;
  sigaction(sig, &sa, 0);
  sleep(2);
  long total = 0; time_t last = time(0);
  for (;;) {
    DIR* d = opendir("/proc/self/task");
    struct dirent* de;
    while (d && (de = readdir(d))) {
      int tid = atoi(de->d_name); if (!tid) continue;
      char p[64], comm[64] = {0}; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
      FILE* f = fopen(p, "r"); if (!f) continue; if (!fgets(comm, sizeof comm, f)) comm[0] = 0; fclose(f);
      comm[strcspn(comm, "\n")] = 0;
      if (!match || !strstr(comm, match)) continue;
      atomic_store(&g_ready, 0);
      syscall(SYS_tgkill, getpid(), tid, sig);
      for (int i = 0; i < 200 && !atomic_load(&g_ready); ++i) usleep(50);
      if (!atomic_load(&g_ready)) continue;
      int n = g_n; void* fr[MAXF]; memcpy(fr, g_frames, sizeof(void*) * n);
      char** names = backtrace_symbols(fr, n);
      char key[1024] = {0}; int kept = 0;
      for (int i = 0; i < n && kept < depth; ++i) {
        const char* s = names ? strstr(names[i], "sub_") : 0;
        if (!s) continue;
        size_t l = strcspn(s, ")+ "); char t[40]; snprintf(t, sizeof t, " %.*s", (int)(l > 30 ? 30 : l), s);
        if (strlen(key) + strlen(t) < sizeof key - 1) strcat(key, t);
        ++kept;
      }
      free(names);
      if (!kept) strcpy(key, " (aucun sub_)");
      int k;
      for (k = 0; k < g_ne; ++k) if (!strcmp(g_e[k].key, key) && !strcmp(g_e[k].comm, comm)) break;
      if (k == g_ne && g_ne < 4096) { strcpy(g_e[k].key, key); strncpy(g_e[k].comm, comm, 31); g_ne++; }
      if (k < g_ne) g_e[k].count++;
      ++total;
    }
    if (d) closedir(d);
    if (time(0) - last >= 5 && out) {
      last = time(0);
      FILE* o = fopen(out, "w");
      if (o) {
        peek(o);
        if (getenv("XD_SS_SCANFILE")) scan(getenv("XD_SS_SCANFILE"));
        for (int h = 0; h < g_nh; ++h) fprintf(o, "  hit %08X = %g %g %g | next %g %g %g\n", g_hits[h], rdf(g_hits[h]), rdf(g_hits[h]+4), rdf(g_hits[h]+8), rdf(g_hits[h]+12), rdf(g_hits[h]+16), rdf(g_hits[h]+20));
        fprintf(o, "total %ld\n", total);
        for (int i = 0; i < g_ne; ++i) fprintf(o, "%6d | %-18s |%s\n", g_e[i].count, g_e[i].comm, g_e[i].key);
        fclose(o);
      }
    }
    usleep(ms * 1000);
  }
  return 0;
}

__attribute__((constructor)) static void init(void) {
  char comm[64] = {0}; FILE* f = fopen("/proc/self/comm", "r");
  if (f) { if (!fgets(comm, sizeof comm, f)) comm[0] = 0; fclose(f); }
  comm[strcspn(comm, "\n")] = 0;
  const char* want = getenv("XD_SS_PROC");
  if (!want || strcmp(comm, want)) return;
  pthread_t t; pthread_create(&t, 0, run, 0); pthread_detach(t);
}
