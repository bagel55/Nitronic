/* mstack.so: with waste-counters.so preloaded after it (LD_PRELOAD="mstack.so waste-counters.so"),
 * records the main thread's malloc/calloc stacks between waste_begin and waste_end and
 * writes $WASTE_OUT/<window>.stacks, one ;-joined "lib!symbol+off@liboffset" stack per line.
 * Symbolize static functions with mstack-sym.py. Build: gcc -O1 -fPIC -shared -o mstack.so mstack.c -ldl */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
extern void *__libc_malloc (size_t);
extern void *__libc_calloc (size_t, size_t);
#define D 28
#define N 40000
static void *stacks[N][D]; static int depth[N]; static int n; static int on; static __thread int in;
static int is_main (void) { return syscall (SYS_gettid) == getpid (); }
static void rec (void) {
  if (!on || in || n >= N || !is_main ()) return;
  in = 1; depth[n] = backtrace (stacks[n], D); n++; in = 0;
}
void *malloc (size_t s) { rec (); return __libc_malloc (s); }
void *calloc (size_t a, size_t b) { rec (); return __libc_calloc (a, b); }
void waste_begin (const char *name) {
  static void (*r) (const char *); if (!r) r = dlsym (RTLD_NEXT, "waste_begin");
  void *tmp[4]; backtrace (tmp, 4);
  if (r) r (name); n = 0; on = 1;
}
void waste_end (const char *name) {
  static void (*r) (const char *); if (!r) r = dlsym (RTLD_NEXT, "waste_end");
  on = 0;
  char path[512]; snprintf (path, sizeof path, "%s/%s.stacks", getenv ("WASTE_OUT") ?: "/tmp", name);
  FILE *f = fopen (path, "w");
  for (int i = 0; i < n; i++) {
    for (int j = 1; j < depth[i]; j++) {
      Dl_info di; const char *lib = "?", *sym = "?"; unsigned long off = 0, loff = 0;
      if (dladdr (stacks[i][j], &di)) { lib = di.dli_fname ? strrchr (di.dli_fname, '/') ? strrchr (di.dli_fname, '/') + 1 : di.dli_fname : "?";
        if (di.dli_sname) { sym = di.dli_sname; off = (char *) stacks[i][j] - (char *) di.dli_saddr; }
        loff = (char *) stacks[i][j] - (char *) di.dli_fbase; }
      fprintf (f, "%s%s!%s+0x%lx@0x%lx", j > 1 ? ";" : "", lib, sym, off, loff);
    }
    fputc ('\n', f);
  }
  fclose (f);
  if (r) r (name);
}
