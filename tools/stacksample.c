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
#include <linux/perf_event.h>
#include <linux/hw_breakpoint.h>
#include <sys/ioctl.h>

#define MAXF 96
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
static unsigned g_hits[256]; static int g_nh; static int g_scanned;
static unsigned rd32(unsigned a){ unsigned v=*(volatile unsigned*)(g_base+a); return __builtin_bswap32(v); }
static void peek(FILE* o);
static void peek_series(const char* out) {
  char f[600]; snprintf(f, sizeof f, "%s.series", out); FILE* o = fopen(f, "a"); if (!o) return;
  peek(o); fclose(o);
}
static void peek(FILE* o) {
  const char* spec = getenv("XD_SS_PEEK"); if (!spec) return;
  char buf[2048]; strncpy(buf, spec, sizeof buf - 1); buf[sizeof buf - 1] = 0;
  fprintf(o, "peek t=%ld\n", (long)time(0));
  for (char* it = strtok(buf, ";"); it; it = strtok(0, ";")) {
    char label[64], type; char addr[64]; unsigned len = 0;
    if (sscanf(it, "%63[^=]=%c@%63[^:]:%u", label, &type, addr, &len) < 3) continue;
    unsigned a; char* p = addr; int deref = 0;
    if (strchr(p, '>')) {   // chaine : hex>+N>+M : a = hex ; puis a = [a] + N a chaque maillon
      char* ctx2; char* tok = strtok_r(p, ">", &ctx2);
      if (tok[0] == 'h') { int hi = atoi(tok + 1); char* sg = strpbrk(tok + 1, "+-"); a = (hi < g_nh ? g_hits[hi] : 0) + (sg ? (int)strtol(sg, 0, 10) : 0); }   // h<n>+-off : n-ieme resultat du scan
      else a = (unsigned)strtoul(tok, 0, 16);
      while ((tok = strtok_r(0, ">", &ctx2))) a = rd32(a) + (unsigned)strtoul(tok[0] == '+' ? tok + 1 : tok, 0, 10);
    } else {
    if (*p == '*') { deref = 1; ++p; }
    unsigned off = 0; char* plus = strchr(p, '+'); if (plus) { *plus = 0; off = (unsigned)strtoul(plus + 1, 0, 10); }
    a = (unsigned)strtoul(p, 0, 16); if (deref) a = rd32(a); a += off;
    }
    if (type == 'b') fprintf(o, "  %s @%08X = %u\n", label, a, *(volatile unsigned char*)(g_base + a));
    else if (type == 'w') fprintf(o, "  %s @%08X = %08X\n", label, a, rd32(a));
    else if (type == 'f') { unsigned v = rd32(a); float f; memcpy(&f, &v, 4); fprintf(o, "  %s @%08X = %g\n", label, a, f); }
    else if (type == 'n') {   // nom RTTI de l'objet pointe par [a] : vtable -> COL -> TypeDescriptor
      unsigned obj = rd32(a), vt = obj ? rd32(obj) : 0, col = vt ? rd32(vt - 4) : 0, td = col ? rd32(col + 12) : 0;
      fprintf(o, "  %s obj=%08X vt=%08X name=%.60s\n", label, obj, vt, td ? (const char*)(g_base + td + 8) : "?"); }
    else if (type == 'S') {   // stats de demi-mots 16 bits signes BE sur len octets a partir de a : par canal (pair/impair) min max nonzero
      int mn[2] = {32767, 32767}, mx[2] = {-32768, -32768}; unsigned nz[2] = {0, 0}, n[2] = {0, 0};
      for (unsigned i = 0; i + 1 < len; i += 2) { unsigned short h = __builtin_bswap16(*(volatile unsigned short*)(g_base + a + i)); int v = (short)h, c = (i / 2) & 1;
        if (v < mn[c]) mn[c] = v; if (v > mx[c]) mx[c] = v; if (v) nz[c]++; n[c]++; }
      fprintf(o, "  %s @%08X ch0 min %d max %d nz %u/%u | ch1 min %d max %d nz %u/%u\n", label, a, mn[0], mx[0], nz[0], n[0], mn[1], mx[1], nz[1], n[1]); }
    else if (type == 'x') { fprintf(o, "  %s @%08X =", label, a); for (unsigned i = 0; i < (len ? len : 16); ++i) fprintf(o, "%s%02X", (i % 4 == 0) ? " " : "", *(volatile unsigned char*)(g_base + a + i)); fprintf(o, "\n"); }
  }
}
static float rdf(unsigned a){ unsigned v=rd32(a); float f; memcpy(&f,&v,4); return f; }
static void scan(const char* file) {
  FILE* f = fopen(file, "r"); if (!f) return;
  float x, y, z, tol; char first[32]; unsigned want[32]; int nw = 0;
  if (fscanf(f, "%31s", first) != 1) { fclose(f); return; }
  if (!strcmp(first, "u")) { char tk[128]; while (nw < 32 && fscanf(f, "%127s", tk) == 1) {
      if (tk[0] == '@') { char* c2; char* t2 = strtok_r(tk + 1, ">", &c2); unsigned a2 = (unsigned)strtoul(t2, 0, 16); while ((t2 = strtok_r(0, ">", &c2))) a2 = rd32(a2) + (unsigned)strtoul(t2[0] == '+' ? t2 + 1 : t2, 0, 10); want[nw++] = a2; }
      else want[nw++] = (unsigned)strtoul(tk, 0, 16); }
    x = y = z = tol = 0; }
  else { rewind(f); if (fscanf(f, "%f %f %f %f", &x, &y, &z, &tol) != 4) { fclose(f); return; } }
  fclose(f); g_scanned = 1; g_nh = 0; { char n2[512]; snprintf(n2, sizeof n2, "%s.done", file); rename(file, n2); }
  static unsigned char page[4096];
  unsigned ranges[][2] = {{0x00010000u,0x10000000u},{0x30000000u,0x50000000u},{0x70000000u,0x80000000u},{0x82000000u,0x84000000u}};
  for (unsigned r = 0; r < 4; ++r)
    for (unsigned long a = ranges[r][0]; a < ranges[r][1] && g_nh < 256; a += 4096) {
      struct iovec l = {page, 4096}, rm = {(void*)(g_base + a), 4096};
      if (process_vm_readv(getpid(), &l, 1, &rm, 1, 0) != 4096) continue;
      if (nw) { for (unsigned o = 0; o + 4 <= 4096 && g_nh < 256; o += 4) { unsigned v = __builtin_bswap32(*(unsigned*)(page + o)); for (int k = 0; k < nw; ++k) if (v == want[k]) g_hits[g_nh++] = (unsigned)a + o; } continue; }
      for (unsigned o = 0; o + 12 <= 4096 && g_nh < 256; o += 4) {
        unsigned v0 = __builtin_bswap32(*(unsigned*)(page + o)); float a0; memcpy(&a0, &v0, 4);
        if (!(fabsf(a0 - x) <= tol)) continue;
        unsigned v1 = __builtin_bswap32(*(unsigned*)(page + o + 4)); float a1; memcpy(&a1, &v1, 4);
        unsigned v2 = __builtin_bswap32(*(unsigned*)(page + o + 8)); float a2; memcpy(&a2, &v2, 4);
        if (fabsf(a1 - y) <= tol && fabsf(a2 - z) <= tol) g_hits[g_nh++] = (unsigned)a + o;
      }
    }
}
// --- watchpoint materiel en ecriture sur un champ invite (XD_SS_WATCH=hex>+N>+M, arme quand le fichier <XD_SS_OUT>.watch existe) ---
#define WRING 512
static void* w_fr[WRING][40]; static int w_n[WRING]; static atomic_int w_idx; static int w_armed_tids[4096]; static int w_narmed; static int w_on;
static unsigned long w_addr; static int w_ok, w_fail, w_errno;
#include <errno.h>
static void trap(int sig, siginfo_t* si, void* uc) {
  (void)sig; (void)si; (void)uc;
  int i = atomic_fetch_add(&w_idx, 1) % WRING;
  w_n[i] = backtrace(w_fr[i], 40);
}
static void arm_all(void) {
  DIR* d = opendir("/proc/self/task"); struct dirent* de;
  while (d && (de = readdir(d))) {
    int tid = atoi(de->d_name); if (!tid) continue;
    int known = 0; for (int k = 0; k < w_narmed; ++k) if (w_armed_tids[k] == tid) known = 1;
    if (known || w_narmed >= 4096) continue;
    struct perf_event_attr at; memset(&at, 0, sizeof at);
    at.type = PERF_TYPE_BREAKPOINT; at.size = sizeof at; at.bp_type = HW_BREAKPOINT_W; at.bp_addr = w_addr; at.bp_len = HW_BREAKPOINT_LEN_4;
    at.sample_period = 1; at.sigtrap = 1; at.remove_on_exec = 1; at.exclude_kernel = 1; at.exclude_hv = 1; at.disabled = 0; at.wakeup_events = 1;
    { long fd = syscall(SYS_perf_event_open, &at, tid, -1, -1, 0); if (fd >= 0) ++w_ok; else { ++w_fail; w_errno = errno; } }
    w_armed_tids[w_narmed++] = tid;
  }
  if (d) closedir(d);
}
static void watch_report(FILE* o) {
  int total = atomic_load(&w_idx); fprintf(o, "watch writes %d (perf ok %d echec %d errno %d)\n", total, w_ok, w_fail, w_errno);
  static char keys[WRING][1024]; static int cnt[WRING]; int nk = 0;
  for (int i = 0; i < WRING && i < total; ++i) {
    char** names = backtrace_symbols(w_fr[i], w_n[i]); char key[1024] = {0}; int kept = 0;
    for (int j = 0; j < w_n[i] && kept < 8; ++j) { const char* q = names ? strstr(names[j], "sub_") : 0; if (!q) continue; size_t l = strcspn(q, ")+ "); char t[40]; snprintf(t, sizeof t, " %.*s", (int)(l > 30 ? 30 : l), q); if (strlen(key) + strlen(t) < sizeof key - 1) strcat(key, t); ++kept; }
    free(names);
    int k; for (k = 0; k < nk; ++k) if (!strcmp(keys[k], key)) break;
    if (k == nk) { strcpy(keys[nk], key); cnt[nk] = 0; ++nk; }
    cnt[k]++;
  }
  for (int k = 0; k < nk; ++k) fprintf(o, "  w %5d |%s\n", cnt[k], keys[k]);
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
        peek(o); peek_series(out);
        { const char* ws = getenv("XD_SS_WATCH"); char wf[600]; snprintf(wf, sizeof wf, "%s.watch", out);
          if (ws && !w_on && access(wf, F_OK) == 0) {
            char b[256]; strncpy(b, ws, 255); b[255] = 0; char* c2; char* tok = strtok_r(b, ">", &c2); unsigned a = (unsigned)strtoul(tok, 0, 16);
            while ((tok = strtok_r(0, ">", &c2))) a = rd32(a) + (unsigned)strtoul(tok[0] == '+' ? tok + 1 : tok, 0, 10);
            w_addr = g_base + a; w_on = 1;
            struct sigaction st; memset(&st, 0, sizeof st); st.sa_sigaction = trap; st.sa_flags = SA_SIGINFO; sigaction(SIGTRAP, &st, 0);
            fprintf(o, "watch arme guest %08X\n", a);
          }
          if (w_on) { arm_all(); watch_report(o); } }
        if (getenv("XD_SS_SCANFILE")) scan(getenv("XD_SS_SCANFILE"));
        if (getenv("XD_SS_HITDUMP")) { int lim = g_nh < 6 ? g_nh : 6; for (int h = 0; h < lim; ++h) { fprintf(o, "  hitdump %08X :", g_hits[h]); for (int w = -4; w < 84; ++w) fprintf(o, "%s%08X", (w + 4) % 8 == 0 ? "\n     " : " ", rd32(g_hits[h] + 4 * w)); fprintf(o, "\n"); } }
        for (int h = 0; h < g_nh; ++h) fprintf(o, "  hit %08X = %g %g %g | next %g %g %g\n", g_hits[h], rdf(g_hits[h]), rdf(g_hits[h]+4), rdf(g_hits[h]+8), rdf(g_hits[h]+12), rdf(g_hits[h]+16), rdf(g_hits[h]+20));
        fprintf(o, "total %ld\n", total);
        for (int i = 0; i < g_ne; ++i) fprintf(o, "%6d | %-18s |%s\n", g_e[i].count, g_e[i].comm, g_e[i].key);
        fclose(o);
      }
    }
    {   // remplissage force : XD_SS_FILL='chaine:len;chaine:len' + fichier <out>.fillval (mot hexa ecrit tel quel, ordre memoire invite) -> ecrit a chaque cycle
      const char* fl = getenv("XD_SS_FILL"); char vf[600]; snprintf(vf, sizeof vf, "%s.fillval", out ? out : "/dev/null");
      FILE* vfp = fl ? fopen(vf, "r") : 0;
      if (vfp) {
        unsigned val = 0; int ok = fscanf(vfp, "%x", &val); fclose(vfp);
        if (ok == 1) {
          char b[1024]; strncpy(b, fl, 1023); b[1023] = 0; char* c3;
          for (char* it = strtok_r(b, ";", &c3); it; it = strtok_r(0, ";", &c3)) {
            char* col = strrchr(it, ':'); if (!col) continue; *col = 0; unsigned len = (unsigned)strtoul(col + 1, 0, 10);
            char* c4; char* tk = strtok_r(it, ">", &c4); unsigned a;
            if (tk[0] == 'h') { int hi = atoi(tk + 1); char* sg = strpbrk(tk + 1, "+-"); a = (hi < g_nh ? g_hits[hi] : 0) + (sg ? (int)strtol(sg, 0, 10) : 0); } else a = (unsigned)strtoul(tk, 0, 16);
            while ((tk = strtok_r(0, ">", &c4))) a = rd32(a) + (unsigned)strtoul(tk[0] == '+' ? tk + 1 : tk, 0, 10);
            if (a < 0x1000) continue;
            unsigned w = __builtin_bswap32(val);
            for (unsigned i = 0; i + 4 <= len; i += 4) *(volatile unsigned*)(g_base + a + i) = w;
          }
        }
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
