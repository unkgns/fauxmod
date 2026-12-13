# SPDX-License-Identifier: Zlib
# Toybox (0BSD) cross-compiled to wasm32-unknown-wasip1.
{
  lib,
  pkgs,
  wasiPkgs,
}:

let
  wasiSpawnH = ./wasi_spawn.h;

  applets = [
    "basename" "cat" "cmp" "cp" "cut" "dirname" "echo" "env" "false" "find"
    "head" "ln" "ls" "mkdir" "mv" "printf" "pwd" "readlink" "rm" "rmdir"
    "sed" "sleep" "sort" "tail" "test" "[" "touch" "tr" "true" "uname" "uniq" "wc"
  ];

  kconfigSwitches = lib.concatMapStringsSep "\n" (a: "CONFIG_${lib.toUpper a}=y") (
    builtins.filter (a: a != "[") applets
  );

  toyboxGenerated = pkgs.runCommand "toybox-wasi-generated-${pkgs.toybox.version}" {
    nativeBuildInputs = [
      pkgs.bash pkgs.bc pkgs.gnumake pkgs.gnugrep pkgs.gnused pkgs.stdenv.cc pkgs.which
    ];
  } ''
    set -euo pipefail
    cp -r "${pkgs.toybox.src}" src && chmod -R u+w src && cd src
    patchShebangs scripts
    cat > mini.conf <<'EOF'
CONFIG_TOYBOX=y
CONFIG_TOYBOX_NORECURSE=y
${kconfigSwitches}
EOF
    KCONFIG_ALLCONFIG=mini.conf make allnoconfig
    SKIP=true HOSTCC="$CC" CC="$CC" scripts/make.sh || true
    mkdir -p "$out/generated"
    cp -a generated/{config.h,newtoys.h,flags.h,globals.h,tags.h,help.h} "$out/generated/"
    printf 'char help_data[] = {0};\n' > "$out/generated/zhelp.h"
    TOYFILES="$(sed -n 's/^CONFIG_\([^=]*\)=y.*/\1/p' .config | xargs | tr ' ' '|')"
    grep -El "^USE_($TOYFILES)\(...TOY\(" toys/*/*.c | LC_ALL=C sort > "$out/toyfiles.txt"
  '';
in
wasiPkgs.stdenv.mkDerivation {
  pname = "toybox-wasm";
  version = pkgs.toybox.version;
  src = pkgs.toybox.src;
  patches = [ ./toybox-0.8.15-wasi.patch ];
  hardeningDisable = [ "all" ];
  dontConfigure = true;
  dontFixup = true;

  buildPhase = ''
    runHook preBuild
    mkdir -p generated wasi_inc/sys wasi_inc/net
    cp -a "${toyboxGenerated}/generated/." generated/
    cp "${wasiSpawnH}" wasi_inc/wasi_spawn.h

    cat > wasi_inc/wasi_toybox.h <<'EOF'
#ifndef WASI_TOYBOX_H
#define WASI_TOYBOX_H
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/types.h>
#define _PATH_DEVNULL "/dev/null"
#define _PATH_BSHELL "/bin/sh"
#define _PATH_TMP "/tmp/"
#define _PATH_DEFPATH "/run/current-system/sw/bin:/bin"
#define WNOHANG 1
#define WUNTRACED 2
#define WIFEXITED(s) (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (((s) & 0x7f) != 0 && ((s) & 0x7f) != 0x7f)
#define WTERMSIG(s) ((s) & 0x7f)
#define WIFSTOPPED(s) (((s) & 0xff) == 0x7f)
#define WSTOPSIG(s) WEXITSTATUS(s)
#define LOG_ERR 3
#define LOG_DAEMON (3 << 3)
#define LOG_AUTH (4 << 3)
#define LOG_PID 0x01
#define IFNAMSIZ 16
#define AI_PASSIVE 1
#define AI_NUMERICHOST 4
#define NI_NUMERICHOST 1
#define NI_NUMERICSERV 2
#define NCCS 32
#define TCSANOW 0
#define TCSAFLUSH 2
#define ISIG 0000001
#define ICANON 0000002
#define ECHO 0000010
#define ECHOE 0000020
#define ECHOK 0000040
#define ECHOCTL 0001000
#define ECHOKE 0004000
#define IEXTEN 0100000
#define OPOST 0000001
#define ONLCR 0000004
#define ICRNL 0000400
#define IXON 0002000
#define IXANY 0004000
#define IUTF8 0040000
#define BRKINT 0000002
#define INPCK 0000020
#define ISTRIP 0000040
#define CS8 0000060
#define CREAD 0000200
#define VMIN 6
#define VTIME 5
struct passwd { char *pw_name, *pw_passwd; uid_t pw_uid; gid_t pw_gid; char *pw_gecos, *pw_dir, *pw_shell; };
struct group { char *gr_name, *gr_passwd; gid_t gr_gid; char **gr_mem; };
struct statfs { long f_type, f_bsize, f_frsize; };
typedef unsigned int tcflag_t, speed_t;
typedef unsigned char cc_t;
struct termios { tcflag_t c_iflag, c_oflag, c_cflag, c_lflag; cc_t c_cc[NCCS]; };
struct addrinfo { int ai_flags, ai_family, ai_socktype, ai_protocol; socklen_t ai_addrlen; struct sockaddr *ai_addr; char *ai_canonname; struct addrinfo *ai_next; };
struct servent { char *s_name, **s_aliases; int s_port; char *s_proto; };
struct passwd *getpwuid(uid_t u); struct passwd *getpwnam(const char *n); struct passwd *getpwent(void); void setpwent(void); void endpwent(void);
int getpwuid_r(uid_t u, struct passwd *p, char *b, size_t l, struct passwd **r);
int getpwnam_r(const char *n, struct passwd *p, char *b, size_t l, struct passwd **r);
struct group *getgrgid(gid_t g); struct group *getgrnam(const char *n); struct group *getgrent(void); void setgrent(void); void endgrent(void);
int getgrgid_r(gid_t g, struct group *p, char *b, size_t l, struct group **r);
int getgrnam_r(const char *n, struct group *p, char *b, size_t l, struct group **r);
int getgroups(int s, gid_t l[]); int initgroups(const char *u, gid_t g);
pid_t wait(int *s); pid_t waitpid(pid_t p, int *s, int o);
static inline void openlog(const char *i, int o, int f) { (void)i; (void)o; (void)f; }
static inline void syslog(int p, const char *f, ...) { (void)p; (void)f; }
static inline void vsyslog(int p, const char *f, va_list a) { (void)p; (void)f; (void)a; }
static inline void closelog(void) {}
int tcgetattr(int fd, struct termios *t); int tcsetattr(int fd, int a, const struct termios *t);
int tcdrain(int fd); int tcflush(int fd, int q); int cfsetspeed(struct termios *t, speed_t s); void cfmakeraw(struct termios *t);
int getaddrinfo(const char *n, const char *s, const struct addrinfo *h, struct addrinfo **r); void freeaddrinfo(struct addrinfo *r);
const char *gai_strerror(int e); struct servent *getservbyname(const char *n, const char *p); unsigned int if_nametoindex(const char *n);
int getnameinfo(const struct sockaddr *sa, socklen_t sl, char *h, socklen_t hl, char *sv, socklen_t svl, int f);
#endif
EOF
    for h in pwd.h grp.h paths.h pty.h syslog.h termios.h netdb.h net/if.h sys/wait.h sys/mount.h; do
      printf '#include "wasi_toybox.h"\n' > "wasi_inc/$h"
    done
    cat > wasi_inc/setjmp.h <<'EOF'
#ifndef WASI_SETJMP_H
#define WASI_SETJMP_H
#include <stdlib.h>
typedef int jmp_buf[1], sigjmp_buf[1];
static inline int setjmp(jmp_buf e) { (void)e; return 0; }
static inline int sigsetjmp(sigjmp_buf e, int s) { (void)e; (void)s; return 0; }
static inline void longjmp(jmp_buf e, int v) { (void)e; _Exit(v ? v : 1); }
static inline void siglongjmp(sigjmp_buf e, int v) { (void)e; _Exit(v ? v : 1); }
#endif
EOF
    cat > wasi_inc/signal.h <<'EOF'
#ifndef WASI_SIGNAL_H
#define WASI_SIGNAL_H
#include_next <signal.h>
#include <sys/types.h>
#define SA_RESTART 0x10000000
#define SA_NOCLDSTOP 1
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
struct sigaction { void (*sa_handler)(int); unsigned long sa_flags; sigset_t sa_mask; };
int sigaction(int s, const struct sigaction *a, struct sigaction *o);
int sigemptyset(sigset_t *s); int sigfillset(sigset_t *s); int sigaddset(sigset_t *s, int g);
int sigprocmask(int h, const sigset_t *s, sigset_t *o); int kill(pid_t p, int s);
#endif
EOF
    cat > wasi_inc/sys/ioctl.h <<'EOF'
#ifndef WASI_IOCTL_H
#define WASI_IOCTL_H
#include_next <sys/ioctl.h>
#ifndef TIOCGWINSZ
#define TIOCGWINSZ 0x5413
#endif
#ifndef TIOCNOTTY
#define TIOCNOTTY 0x5422
#endif
struct winsize { unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel; };
#endif
EOF
    cat > wasi_inc/unistd.h <<'EOF'
#ifndef WASI_UNISTD_H
#define WASI_UNISTD_H
#include_next <unistd.h>
#include <sys/types.h>
uid_t getuid(void); uid_t geteuid(void); gid_t getgid(void); gid_t getegid(void);
int setuid(uid_t u); int seteuid(uid_t u); int setgid(gid_t g); int setegid(gid_t g);
pid_t setsid(void); int chroot(const char *p); int fchdir(int fd); int dup(int fd); int dup2(int a, int b); int pipe(int fd[2]);
pid_t fork(void); pid_t vfork(void);
int execv(const char *p, char *const a[]); int execvp(const char *f, char *const a[]); int execve(const char *p, char *const a[], char *const e[]);
int chown(const char *p, uid_t u, gid_t g); int fchown(int fd, uid_t u, gid_t g); int lchown(const char *p, uid_t u, gid_t g);
int fchownat(int d, const char *p, uid_t u, gid_t g, int fl);
int mkstemp(char *t); long syscall(long n, ...); void tzset(void); mode_t umask(mode_t m); int mknodat(int d, const char *p, mode_t m, dev_t dv);
ssize_t xattr_flist(int fd, char *l, size_t s); ssize_t xattr_fget(int fd, const char *n, void *v, size_t s);
ssize_t xattr_fset(int fd, const char *n, const void *v, size_t s, int f);
#endif
EOF
    cat > wasi_stubs.c <<'EOF'
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include "wasi_toybox.h"
#include "wasi_spawn.h"
extern char **environ;
__attribute__((constructor)) static void init_cwd(void) { const char *p = getenv("PWD"); if (p && p[0] == '/') (void)chdir(p); }
static struct passwd g_pw = { "root", "x", 0, 0, "root", "/work", "/bin/sh" };
static char *g_mem[] = { "root", NULL };
static struct group g_gr = { "root", "x", 0, g_mem };
struct passwd *getpwuid(uid_t u) { return u ? NULL : &g_pw; }
struct passwd *getpwnam(const char *n) { return (n && !strcmp(n, "root")) ? &g_pw : NULL; }
int getpwuid_r(uid_t u, struct passwd *p, char *b, size_t l, struct passwd **r) { (void)b; (void)l; if (!u && p) *p = g_pw; if (r) *r = (!u && p) ? p : NULL; return 0; }
int getpwnam_r(const char *n, struct passwd *p, char *b, size_t l, struct passwd **r) { return getpwuid_r((n && !strcmp(n, "root")) ? 0 : 1, p, b, l, r); }
struct passwd *getpwent(void) { return NULL; } void setpwent(void) {} void endpwent(void) {}
struct group *getgrgid(gid_t g) { return g ? NULL : &g_gr; }
struct group *getgrnam(const char *n) { return (n && !strcmp(n, "root")) ? &g_gr : NULL; }
int getgrgid_r(gid_t g, struct group *p, char *b, size_t l, struct group **r) { (void)b; (void)l; if (!g && p) *p = g_gr; if (r) *r = (!g && p) ? p : NULL; return 0; }
int getgrnam_r(const char *n, struct group *p, char *b, size_t l, struct group **r) { return getgrgid_r((n && !strcmp(n, "root")) ? 0 : 1, p, b, l, r); }
struct group *getgrent(void) { return NULL; } void setgrent(void) {} void endgrent(void) {}
int getgroups(int s, gid_t l[]) { (void)s; (void)l; return 0; } int initgroups(const char *u, gid_t g) { (void)u; (void)g; return 0; }
uid_t getuid(void) { return 0; } uid_t geteuid(void) { return 0; } gid_t getgid(void) { return 0; } gid_t getegid(void) { return 0; }
int setuid(uid_t u) { (void)u; return 0; } int seteuid(uid_t u) { (void)u; return 0; } int setgid(gid_t g) { (void)g; return 0; } int setegid(gid_t g) { (void)g; return 0; }
pid_t setsid(void) { return 1; } mode_t umask(mode_t m) { (void)m; return 0022; } void tzset(void) {}
int chown(const char *p, uid_t u, gid_t g) { (void)p; (void)u; (void)g; return 0; }
int fchown(int f, uid_t u, gid_t g) { (void)f; (void)u; (void)g; return 0; }
int lchown(const char *p, uid_t u, gid_t g) { (void)p; (void)u; (void)g; return 0; }
int fchownat(int d, const char *p, uid_t u, gid_t g, int fl) { (void)d; (void)p; (void)u; (void)g; (void)fl; return 0; }
static int nosys(void) { errno = ENOSYS; return -1; }
int chroot(const char *p) { (void)p; return nosys(); } int fchdir(int f) { (void)f; return nosys(); }
int mknod(const char *p, mode_t m, dev_t d) { (void)p; (void)m; (void)d; return nosys(); }
int mknodat(int f, const char *p, mode_t m, dev_t d) { (void)f; (void)p; (void)m; (void)d; return nosys(); }
int mkfifo(const char *p, mode_t m) { (void)p; (void)m; return nosys(); }
ssize_t xattr_flist(int f, char *l, size_t s) { (void)f; (void)l; (void)s; errno = ENOTSUP; return -1; }
ssize_t xattr_fget(int f, const char *n, void *v, size_t s) { (void)f; (void)n; (void)v; (void)s; errno = ENOTSUP; return -1; }
ssize_t xattr_fset(int f, const char *n, const void *v, size_t s, int fl) { (void)f; (void)n; (void)v; (void)s; (void)fl; errno = ENOTSUP; return -1; }
long syscall(long n, ...) { (void)n; return nosys(); }
int dup(int f) { (void)f; return nosys(); } int dup2(int a, int b) { (void)a; (void)b; return nosys(); } int pipe(int f[2]) { (void)f; return nosys(); }
pid_t fork(void) { return nosys(); } pid_t vfork(void) { return nosys(); } int kill(pid_t p, int s) { (void)p; (void)s; return nosys(); }
pid_t wait(int *s) { (void)s; errno = ECHILD; return -1; } pid_t waitpid(pid_t p, int *s, int o) { (void)p; (void)s; (void)o; errno = ECHILD; return -1; }
unsigned int alarm(unsigned int s) { (void)s; return 0; }
int sigaction(int s, const struct sigaction *a, struct sigaction *o) { (void)s; (void)a; if (o) memset(o, 0, sizeof(*o)); return 0; }
int sigemptyset(sigset_t *s) { if (s) *s = 0; return 0; } int sigfillset(sigset_t *s) { if (s) *s = (sigset_t)~0U; return 0; }
int sigaddset(sigset_t *s, int g) { (void)s; (void)g; return 0; } int sigprocmask(int h, const sigset_t *s, sigset_t *o) { (void)h; (void)s; (void)o; return 0; }
int tcgetattr(int f, struct termios *t) { (void)f; (void)t; errno = ENOTTY; return -1; }
int tcsetattr(int f, int a, const struct termios *t) { (void)f; (void)a; (void)t; errno = ENOTTY; return -1; }
int tcdrain(int f) { (void)f; return 0; } int tcflush(int f, int q) { (void)f; (void)q; return 0; }
int cfsetspeed(struct termios *t, speed_t s) { (void)t; (void)s; return 0; } void cfmakeraw(struct termios *t) { (void)t; }
int getaddrinfo(const char *n, const char *s, const struct addrinfo *h, struct addrinfo **r) { (void)n; (void)s; (void)h; if (r) *r = NULL; return -1; }
void freeaddrinfo(struct addrinfo *r) { (void)r; } const char *gai_strerror(int e) { (void)e; return "unsupported"; }
int getnameinfo(const struct sockaddr *a, socklen_t l, char *h, socklen_t hl, char *s, socklen_t sl, int f) { (void)a; (void)l; (void)h; (void)hl; (void)s; (void)sl; (void)f; return -1; }
struct servent *getservbyname(const char *n, const char *p) { (void)n; (void)p; return NULL; }
unsigned int if_nametoindex(const char *n) { (void)n; return 0; } char *ttyname(int f) { (void)f; return NULL; }
int sync(void) { return 0; } int fsync(int f) { (void)f; return 0; }
int mkstemp(char *t) { static unsigned q; size_t n = strlen(t); if (n >= 6) { unsigned v = ++q; for (int i = 5; i >= 0; i--, v >>= 4) t[n - 6 + i] = "0123456789abcdef"[v & 15]; } return open(t, O_RDWR | O_CREAT | O_TRUNC, 0600); }
int uname(struct utsname *u) { if (!u) { errno = EFAULT; return -1; } memset(u, 0, sizeof(*u)); strcpy(u->sysname, "WASI"); strcpy(u->nodename, "wasi"); strcpy(u->release, "0.1.0"); strcpy(u->version, "wasm32-wasip1"); strcpy(u->machine, "wasm32"); return 0; }
int execve(const char *p, char *const a[], char *const e[]) { char b[1024]; fflush(stdout); fflush(stderr); int32_t r = __wasi_spawn(p, (const char *const *)a, (const char *const *)e, getcwd(b, sizeof(b)), NULL, NULL, NULL, 0); if (r < 0) { errno = -r; return -1; } _exit((int)r); }
int execvp(const char *f, char *const a[]) { return execve(f, a, environ); }
int execv(const char *p, char *const a[]) { return execve(p, a, environ); }
EOF

    LIB_SRCS="lib/args.c lib/commas.c lib/dirtree.c lib/env.c lib/hash.c lib/lib.c lib/llist.c lib/portability.c lib/tty.c lib/utf8.c lib/xwrap.c"
    $CC -Os -I. -Iwasi_inc -ffunction-sections -fdata-sections -funsigned-char \
      -Wno-sign-compare -Wno-pointer-sign -Wno-string-plus-int -Wno-unused-parameter \
      -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_PROCESS_CLOCKS -D_WASI_EMULATED_GETPID \
      main.c $LIB_SRCS $(tr '\n' ' ' < "${toyboxGenerated}/toyfiles.txt") wasi_stubs.c \
      -lwasi-emulated-mman -lwasi-emulated-signal -lwasi-emulated-process-clocks -lwasi-emulated-getpid \
      -Wl,--gc-sections -Wl,--strip-all -o toybox
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p "$out/bin" && cp toybox "$out/bin/toybox" && chmod 0755 "$out/bin/toybox"
    for cmd in ${lib.escapeShellArgs applets}; do ln -s toybox "$out/bin/$cmd"; done
    runHook postInstall
  '';

  meta = {
    description = "Toybox POSIX utilities cross-compiled to wasm32-wasip1";
    license = lib.licenses.bsd0;
    platforms = lib.platforms.all;
  };
}
