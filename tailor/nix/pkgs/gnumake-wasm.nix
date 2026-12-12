# SPDX-License-Identifier: Zlib
{ lib, pkgs, wasiPkgs }:

let
  wasiSpawnH = ./wasi_spawn.h;
in
wasiPkgs.stdenv.mkDerivation {
  pname = "gnumake-wasm";
  version = pkgs.gnumake.version;
  src = pkgs.gnumake.src;
  patches = [ ./gnumake-4.4.1-wasi.patch ];
  hardeningDisable = [ "all" ];
  dontFixup = true;

  configureFlags = [
    "--disable-job-server" "--disable-load" "--disable-nls" "--without-guile"
    "ac_cv_func_fork=no" "ac_cv_func_vfork=no"
    "ac_cv_func_working_fork=no" "ac_cv_func_working_vfork=no"
    "ac_cv_func_posix_spawn=no" "ac_cv_func_pipe=no" "ac_cv_func_pselect=no"
    "ac_cv_func_sigaction=no" "ac_cv_func_sigprocmask=no" "ac_cv_func_getloadavg=no"
    "ac_cv_func_umask=no" "ac_cv_func_waitpid=no" "ac_cv_func_wait3=no"
    "ac_cv_func_dup2=no" "ac_cv_func_eaccess=no" "ac_cv_func_kill=no"
    "ac_cv_func_setrlimit=no" "ac_cv_func_getrlimit=no"
    "ac_cv_func_ttyname=no" "ac_cv_func_getlogin=no"
    "ac_cv_func_mkstemp=yes" "ac_cv_type_mode_t=yes"
  ];

  env = {
    CFLAGS = lib.concatStringsSep " " [
      "-Os" "-ffunction-sections" "-fdata-sections"
      "-D_WASI_EMULATED_MMAN" "-D_WASI_EMULATED_SIGNAL"
      "-D_WASI_EMULATED_PROCESS_CLOCKS" "-D_WASI_EMULATED_GETPID" "-DHAVE_STRERROR=1"
    ];
    LDFLAGS = lib.concatStringsSep " " [
      "-lwasi-emulated-mman" "-lwasi-emulated-signal"
      "-lwasi-emulated-process-clocks" "-lwasi-emulated-getpid"
      "-Wl,--gc-sections" "-Wl,--strip-all"
    ];
  };

  postPatch = ''
    cp "${wasiSpawnH}" src/wasi_spawn.h

    # Minimal pwd.h stub for GNU Make's bundled lib/glob.c under WASI
    cat > lib/pwd.h <<'EOF'
#ifndef WASI_PWD_H
#define WASI_PWD_H
#include <stddef.h>
struct passwd { char *pw_name; char *pw_dir; };
static inline struct passwd *getpwnam(const char *n) { (void)n; return NULL; }
static inline int getpwnam_r(const char *n, struct passwd *p, char *b, size_t l, struct passwd **r) {
  (void)n; (void)p; (void)b; (void)l; if (r) *r = NULL; return 0;
}
#endif
EOF

    # Lightweight WASI stubs for unused POSIX symbols referenced by GNU Make
    cat > src/wasi_compat.h <<'EOF'
#ifdef __wasi__
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <sys/types.h>
#include "wasi_spawn.h"

static inline int wasi_kill(pid_t p, int s) { (void)p; (void)s; errno = ENOSYS; return -1; }
static inline int wasi_pipe(int fd[2]) { (void)fd; errno = ENOSYS; return -1; }
static inline int wasi_dup(int fd) { (void)fd; errno = ENOSYS; return -1; }
int dup2(int old, int new);
static inline pid_t wasi_fork(void) { errno = ENOSYS; return -1; }
mode_t umask(mode_t mask);
static inline pid_t wasi_wait(int *s) { (void)s; errno = ECHILD; return -1; }
static inline pid_t wasi_waitpid(pid_t p, int *s, int o) { (void)p; (void)s; (void)o; errno = ECHILD; return -1; }
static inline int wasi_mkstemp(char *tmpl) {
  static unsigned int seq = 0;
  size_t n = 0;
  while (tmpl[n]) n++;
  if (n >= 6) {
    unsigned int v = ++seq;
    for (int i = 5; i >= 0; i--) {
      tmpl[n - 6 + i] = "0123456789abcdef"[v & 0xf];
      v >>= 4;
    }
  }
  return open(tmpl, O_RDWR | O_CREAT | O_TRUNC, 0600);
}
static inline int wasi_execvp(const char *f, char *const a[]) {
  return __wasi_spawn(f, (const char *const *)a, NULL, NULL, NULL, NULL, NULL, 0);
}
static inline char *wasi_ttyname(int fd) { (void)fd; return NULL; }
static inline unsigned int wasi_alarm(unsigned int s) { (void)s; return 0; }
#ifndef F_GETFD
#define F_GETFD 1
#endif
#ifndef F_SETFD
#define F_SETFD 2
#endif
#ifndef F_SETLKW
#define F_SETLKW 7
#endif
#ifndef F_WRLCK
#define F_WRLCK 1
#endif
#ifndef F_UNLCK
#define F_UNLCK 2
#endif
#ifndef SIG_BLOCK
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
typedef unsigned long wasi_sigset_t;
#define sigset_t wasi_sigset_t
static inline int sigemptyset(sigset_t *s) { if (s) *s = 0; return 0; }
static inline int sigaddset(sigset_t *s, int sig) { if (s) *s |= (1UL << (sig & 31)); return 0; }
static inline int sigprocmask(int h, const sigset_t *s, sigset_t *o) { (void)h; (void)s; if (o) *o = 0; return 0; }
#endif
#define kill wasi_kill
#define pipe wasi_pipe
#define dup wasi_dup
#define fork wasi_fork
#define mkstemp wasi_mkstemp
#define wait wasi_wait
#define waitpid wasi_waitpid
#define execvp wasi_execvp
#define ttyname wasi_ttyname
#define alarm wasi_alarm
#ifndef WEXITSTATUS
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#endif
#ifndef WIFSIGNALED
#define WIFSIGNALED(s) (0)
#endif
#ifndef WTERMSIG
#define WTERMSIG(s) (0)
#endif
#ifndef WCOREDUMP
#define WCOREDUMP(s) (0)
#endif
#endif
EOF

    # Include wasi_compat.h after config.h and system headers in src/makeint.h,
    # and skip the fallback typedef int mode_t when HAVE_UMASK is unset.
    sed -i '/#include "gnumake.h"/i #include "wasi_compat.h"' src/makeint.h
    sed -i 's/^typedef int mode_t;$/#ifndef __wasi__\ntypedef int mode_t;\n#endif/' src/makeint.h
    printf '\nchar *getlogin(void) { return 0; }\n' >> src/version.c
  '';

  meta = {
    description = "GNU Make cross-compiled to wasm32-wasip1 with env.wasi_spawn support";
    platforms = lib.platforms.all;
  };
}
