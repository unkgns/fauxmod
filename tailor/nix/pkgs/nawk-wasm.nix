# SPDX-License-Identifier: Zlib
{ lib, pkgs, wasiPkgs }:

let
  nawkGenerated = pkgs.runCommand "nawk-generated-${pkgs.nawk.version}" {
    nativeBuildInputs = [ pkgs.bison pkgs.stdenv.cc ];
  } ''
    cp -r "${pkgs.nawk.src}/." .
    chmod -R u+w .
    bison -d awkgram.y
    cc -O2 maketab.c -o maketab
    ./maketab awkgram.tab.h > proctab.c
    mkdir -p "$out"
    cp awkgram.tab.c awkgram.tab.h proctab.c "$out/"
  '';
in
wasiPkgs.stdenv.mkDerivation {
  pname = "nawk-wasm";
  version = pkgs.nawk.version;
  src = pkgs.nawk.src;
  hardeningDisable = [ "all" ];
  dontConfigure = true;
  dontFixup = true;

  postPatch = ''
    cp "${nawkGenerated}"/awkgram.tab.c "${nawkGenerated}"/awkgram.tab.h "${nawkGenerated}"/proctab.c .

    # Minimal WASI stubs for SIGFPE setjmp/longjmp, sys/wait.h, and popen/system
    mkdir -p wasi_inc/sys
    cat > wasi_inc/setjmp.h <<'EOF'
#ifndef WASI_SETJMP_H
#define WASI_SETJMP_H
#include <stdlib.h>
typedef int jmp_buf[1];
#define setjmp(env) ((void)(env), 0)
#define longjmp(env, val) ((void)(env), (void)(val), abort())
#endif
EOF
    cat > wasi_inc/sys/wait.h <<'EOF'
#ifndef WASI_SYS_WAIT_H
#define WASI_SYS_WAIT_H
#define WIFEXITED(s) (1)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (0)
#define WTERMSIG(s) (0)
#endif
EOF
    cat > wasi_stubs.h <<'EOF'
#ifdef __wasi__
#include <errno.h>
#include <stdio.h>
static inline FILE *wasi_popen(const char *c, const char *m) { (void)c; (void)m; errno = ENOSYS; return NULL; }
static inline int wasi_pclose(FILE *f) { (void)f; errno = ENOSYS; return -1; }
static inline int wasi_system(const char *c) { (void)c; errno = ENOSYS; return -1; }
#define popen wasi_popen
#define pclose wasi_pclose
#define system wasi_system
#endif
EOF
    sed -i '1i #include "wasi_stubs.h"' run.c
  '';

  buildPhase = ''
    runHook preBuild
    "$CC" \
      -Os \
      -Iwasi_inc \
      -ffunction-sections \
      -fdata-sections \
      -D_WASI_EMULATED_SIGNAL \
      -lwasi-emulated-signal \
      -lm \
      -Wl,--gc-sections \
      -Wl,--strip-all \
      awkgram.tab.c b.c main.c parse.c proctab.c tran.c lib.c run.c lex.c math.c \
      -o awk
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    mkdir -p "$out/bin"
    cp awk "$out/bin/awk"
    ln -s awk "$out/bin/nawk"
    runHook postInstall
  '';

  meta = {
    description = "One True Awk (nawk) cross-compiled to wasm32-wasip1";
    platforms = lib.platforms.all;
  };
}
