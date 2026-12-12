# SPDX-License-Identifier: Zlib
# Declarative static WASI system packager (`mkWasiSystem`):
#   - store/*.wasm        : stripped + wasm-opt -Os WASI executables for compileStreaming
#   - nix/store/<pkg>/... : naked static sysroot & package trees for lazy HTTP/2 fetch
#   - license/<pkg>/...   : upstream toolchain & userland license texts
#   - system.json         : prefix-grouped VFS index, clang -E -M prefetch closure, and metadata
{ lib, pkgs, wasiPkgs }:

let
  inherit (lib) mkOption types;
  opt = type: default: mkOption { inherit type default; };
  req = type: mkOption { inherit type; };
  sub = options: types.submodule { inherit options; };
  pathOrStr = types.either types.path types.str;

  llvmStrip = "${wasiPkgs.stdenv.cc.bintools.bintools_bin}/bin/${wasiPkgs.stdenv.cc.bintools.targetPrefix}llvm-strip";
  clangHost = "${pkgs.llvmPackages_23.clang-unwrapped}/bin/clang";
  clangxxHost = "${pkgs.llvmPackages_23.clang-unwrapped}/bin/clang++";
  clangMajor = lib.versions.major pkgs.llvmPackages_23.llvm.version;

  packWasm =
    name: spec:
    pkgs.runCommand "wasi-wasm-${name}" {
      nativeBuildInputs = [ pkgs.binaryen pkgs.jq ];
    } ''
      set -euo pipefail
      wasm="${spec.package}/${spec.binPath}"
      magic="$(od -An -tx1 -N4 "$wasm" | tr -d ' \n')"
      [ "$magic" = "0061736d" ] || { echo "error: $wasm is not Wasm (magic=$magic)" >&2; exit 1; }
      cp "$wasm" input.wasm && chmod u+w input.wasm
      "${llvmStrip}" --strip-all input.wasm
      mkdir -p "$out"
      ${if spec.optimize then ''
        wasm-opt -Os --strip-debug --strip-producers \
          --enable-bulk-memory --enable-mutable-globals --enable-sign-ext \
          --enable-nontrapping-float-to-int --enable-multivalue --enable-reference-types \
          input.wasm -o "$out/${name}.wasm"'' else ''cp input.wasm "$out/${name}.wasm"''}
      raw_bytes="$(stat -c %s "$out/${name}.wasm")"
      raw_sha256="$(sha256sum "$out/${name}.wasm" | awk '{print $1}')"
      jq -n \
        --arg file "store/${name}.wasm" \
        --argjson rawBytes "$raw_bytes" \
        --arg rawSha256 "$raw_sha256" \
        --argjson preload "${if spec.preload then "true" else "false"}" \
        '{ file: $file, rawBytes: $rawBytes, rawSha256: $rawSha256, preload: $preload }' \
        > "$out/meta.json"
    '';

  baseModule.options = {
    name = opt types.str "wasi-system";
    version = opt types.str "0.2.0";
    triple = opt types.str "wasm32-unknown-wasip1";
    systemPackages = opt (types.listOf types.package) [ ];
    storePaths = opt (types.listOf types.package) [ ];
    storeSpecs = opt (types.attrsOf (sub {
      package = req types.package;
      binPath = req types.str;
      preload = opt types.bool true;
      optimize = opt types.bool true;
    })) { };
    builtinStubs = opt (types.listOf types.str) [ "sh" ];
    directories = opt (types.listOf types.str) [ "/tmp" "/work" ];
    symlinks = opt (types.attrsOf types.str) {
      "/bin/sh" = "/run/current-system/sw/bin/sh";
      "/usr/bin/env" = "/run/current-system/sw/bin/env";
    };
    environment = opt (types.attrsOf types.str) { };
    staticFiles = opt (types.attrsOf pathOrStr) { };
    toolchain = opt (types.listOf types.attrs) [ ];
    licenseGroups = opt (types.listOf (types.listOf types.attrs)) [ ];
    licenseBundle = opt (types.nullOr types.package) null;
    extraMetadata = opt (types.attrsOf types.anything) { };
    sidecars = opt (types.listOf (types.enum [ "br" "gz" ])) [ ];
    prefetch = {
      sysroot = opt (types.nullOr types.package) null;
      triples = opt (types.listOf (sub { triple = req types.str; flags = opt (types.listOf types.str) [ ]; })) [
        { triple = "wasm32-wasi"; flags = [ ]; }
        { triple = "wasm32-wasip1-threads"; flags = [ "-pthread" ]; }
      ];
      mockHeaders = opt (types.listOf types.str) [ ];
      sources = opt (types.listOf (sub {
        file = req pathOrStr;
        lang = opt (types.enum [ "c" "c++" ]) "c";
        flags = opt (types.listOf types.str) [ ];
      })) [ ];
      storePaths = opt (types.listOf types.package) [ ];
      extraPaths = opt (types.listOf types.str) [ ];
    };
  };
in
config:
let
  cfg = (lib.evalModules {
    modules = [ baseModule ] ++ (if builtins.isList config then config else [ config ]);
  }).config;
  packedStore = lib.mapAttrs packWasm cfg.storeSpecs;
  swPkgs = lib.unique (cfg.systemPackages ++ lib.mapAttrsToList (_: s: s.package) cfg.storeSpecs);
  drvName = "${cfg.name}-${cfg.version}" + lib.optionalString (cfg.sidecars != [ ]) "-precompressed-${lib.concatStringsSep "-" cfg.sidecars}";

  scanCmds = lib.optionalString (cfg.prefetch.sysroot != null && cfg.prefetch.sources != [ ]) (
    let
      sysBase = baseNameOf (toString cfg.prefetch.sysroot);
      sysDir = "$rootfs/nix/store/${sysBase}/share/wasi-sysroot";
      resDir = "$rootfs/nix/store/${sysBase}/lib/clang/${clangMajor}";
      mockFlag = lib.optionalString (cfg.prefetch.mockHeaders != [ ]) "-I$TMPDIR/mock-inc";
    in
    ''
      mkdir -p "$TMPDIR/mock-inc"
      ${lib.concatMapStringsSep "\n" (h: ''mkdir -p "$(dirname "$TMPDIR/mock-inc/${h}")" && : > "$TMPDIR/mock-inc/${h}"'') cfg.prefetch.mockHeaders}
      ${lib.concatMapStringsSep "\n" (
        t:
        lib.concatMapStringsSep "\n" (
          s:
          let cc = if s.lang == "c++" then clangxxHost else clangHost; in
          ''"${cc}" -E -M --target=${lib.escapeShellArg t.triple} --sysroot="${sysDir}" -resource-dir "${resDir}" ${mockFlag} ${lib.escapeShellArgs (t.flags ++ s.flags)} "${s.file}" >> "$deps_raw"''
        ) cfg.prefetch.sources
      ) cfg.prefetch.triples}
    ''
  );
in
pkgs.runCommand drvName {
  nativeBuildInputs =
    [ pkgs.python3 ]
    ++ lib.optional (builtins.elem "br" cfg.sidecars) pkgs.brotli
    ++ lib.optional (builtins.elem "gz" cfg.sidecars) pkgs.gzip;
  meta = { description = "Static WASI system distribution (${cfg.name} ${cfg.version})"; platforms = lib.platforms.all; };
} ''
  set -euo pipefail
  mkdir -p "$out/store" "$out/nix/store"
  ${lib.concatStringsSep "\n" (lib.mapAttrsToList (dst: src: ''mkdir -p "$(dirname "$out/${dst}")" && cp "${src}" "$out/${dst}"'') cfg.staticFiles)}
  ${lib.optionalString (cfg.licenseBundle != null) ''mkdir -p "$out/license" && cp -r "${cfg.licenseBundle}/." "$out/license/" && chmod -R u+w "$out/license"''}
  ${lib.concatStringsSep "\n" (lib.mapAttrsToList (n: drv: ''cp "${drv}/${n}.wasm" "$out/store/${n}.wasm"'') packedStore)}

  rootfs="$TMPDIR/rootfs"
  mkdir -p "$rootfs/nix/store" "$rootfs/run/current-system/sw/bin"
  ${lib.concatMapStringsSep "\n" (d: ''mkdir -p "$rootfs${d}"'') cfg.directories}
  ${lib.concatMapStringsSep "\n" (pkg: ''
    pdest="$rootfs/nix/store/$(basename "${pkg}")"; mkdir -p "$pdest"
    for sub in bin lib include share; do [ -d "${pkg}/$sub" ] && cp -a "${pkg}/$sub" "$pdest/$sub"; done
    chmod -R u+w "$pdest" && rm -rf "$pdest/share/"{man,info,doc,gettext,locale}
    rmdir "$pdest/share" 2>/dev/null || true
  '') swPkgs}
  ${lib.concatMapStringsSep "\n" (pkg: ''
    pdest="$rootfs/nix/store/$(basename "${pkg}")"
    [ -e "$pdest" ] || cp -a "${pkg}" "$pdest"; chmod -R u+w "$pdest"
  '') (lib.unique cfg.storePaths)}
  ${lib.concatStringsSep "\n" (lib.mapAttrsToList (key: spec: ''
    target="$rootfs/nix/store/$(basename "${spec.package}")/${spec.binPath}"
    [ -L "$target" ] && target="$(dirname "$target")/$(readlink "$target")"
    rm -f "$target" && printf '#!/nix/store-exec %s\n' "${key}" > "$target"
  '') cfg.storeSpecs)}
  ${lib.concatMapStringsSep "\n" (s: ''printf '#!/nix/store-exec %s\n' "${s}" > "$rootfs/run/current-system/sw/bin/${s}"'') cfg.builtinStubs}
  ${lib.concatStringsSep "\n" (lib.mapAttrsToList (dst: target: ''mkdir -p "$(dirname "$rootfs${dst}")" && ln -sfn "${target}" "$rootfs${dst}"'') cfg.symlinks)}

  deps_raw="$TMPDIR/deps.raw"; : > "$deps_raw"
  ${scanCmds}

  ROOTFS="$rootfs" OUT="$out" DEPS_RAW="$deps_raw" \
  SW_PKGS="${lib.concatMapStringsSep " " (p: baseNameOf (toString p)) swPkgs}" \
  PREFETCH_PKGS="${lib.concatMapStringsSep " " (p: baseNameOf (toString p)) cfg.prefetch.storePaths}" \
  PREFETCH_EXTRA='${builtins.toJSON cfg.prefetch.extraPaths}' \
  STORE_META='${builtins.toJSON (lib.mapAttrs (_: drv: "${drv}/meta.json") packedStore)}' \
  TOOLCHAIN='${builtins.toJSON cfg.toolchain}' LICENSE_GROUPS='${builtins.toJSON cfg.licenseGroups}' \
  EXTRA_ENV='${builtins.toJSON cfg.environment}' EXTRA_META='${builtins.toJSON cfg.extraMetadata}' \
  SYS_NAME="${cfg.name}" VERSION="${cfg.version}" TRIPLE="${cfg.triple}" \
  python3 - <<'PY'
import json, os, re, shutil

rootfs, out = os.path.realpath(os.environ["ROOTFS"]), os.environ["OUT"]

def link_tree(src_abs, dst_abs, target_prefix):
    os.makedirs(dst_abs, exist_ok=True)
    for name in sorted(os.listdir(src_abs)):
        s, d, t = os.path.join(src_abs, name), os.path.join(dst_abs, name), f"{target_prefix}/{name}"
        if os.path.islink(s) and os.readlink(s).startswith("/nix/store/") and not os.path.lexists(rootfs + os.readlink(s)):
            os.unlink(s); continue
        if not os.path.lexists(d):
            os.symlink(t, d)
        elif os.path.isdir(s) and not os.path.islink(s):
            if os.path.islink(d):
                prev = os.readlink(d); os.unlink(d); os.makedirs(d, exist_ok=True)
                link_tree(rootfs + prev, d, prev)
            link_tree(s, d, t)

for pbase in os.environ["SW_PKGS"].split():
    for sub in ("bin", "lib", "include", "share"):
        s = os.path.join(rootfs, "nix/store", pbase, sub)
        if os.path.isdir(s):
            link_tree(s, os.path.join(rootfs, "run/current-system/sw", sub), f"/nix/store/{pbase}/{sub}")

dirs, symlinks, stubs, trees, regular_vfs = [], {}, {}, {}, set()
for cur, dnames, fnames in os.walk(rootfs):
    dnames.sort(); fnames.sort()
    rel_dir = "/" + os.path.relpath(cur, rootfs) if cur != rootfs else "/"
    if rel_dir != "/": dirs.append(rel_dir)
    for d in list(dnames):
        full = os.path.join(cur, d)
        if os.path.islink(full):
            symlinks[rel_dir.rstrip("/") + "/" + d] = os.readlink(full); dnames.remove(d)
    for f in fnames:
        full, vpath = os.path.join(cur, f), rel_dir.rstrip("/") + "/" + f
        if os.path.islink(full):
            symlinks[vpath] = os.readlink(full); continue
        head = open(full, "rb").read(64)
        if head.startswith(b"#!/nix/store-exec "):
            stubs[vpath] = head.decode().splitlines()[0].split()[1]; continue
        dst = os.path.join(out, vpath.lstrip("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True); shutil.copyfile(full, dst)
        parts = vpath.split("/")
        prefix = "/" + "/".join(parts[1:4]) if vpath.startswith("/nix/store/") else "/"
        subkey = "/".join(parts[4:]) if prefix != "/" else vpath.lstrip("/")
        trees.setdefault(prefix, {})[subkey] = os.path.getsize(full); regular_vfs.add(vpath)

prefetch = set(p for p in json.loads(os.environ["PREFETCH_EXTRA"]) if p in regular_vfs)
for tok in re.split(r"[\s\\]+", open(os.environ["DEPS_RAW"]).read()):
    if not tok or tok.endswith(":"): continue
    rp = os.path.realpath(tok)
    cand = rp[len(rootfs):] if rp.startswith(rootfs + "/") else (rp if rp.startswith("/nix/store/") else "")
    if cand in regular_vfs: prefetch.add(cand)
for pbase in os.environ["PREFETCH_PKGS"].split():
    pref = f"/nix/store/{pbase}"
    prefetch.update(f"{pref}/{rel}" for rel in trees.get(pref, {}))

store = {k: json.load(open(p)) for k, p in json.loads(os.environ["STORE_META"]).items()}
license_groups = json.loads(os.environ["LICENSE_GROUPS"])
for row in license_groups:
    for item in row:
        for doc in item["docs"]:
            p = os.path.join(out, doc["url"])
            if not os.path.isfile(p) or os.path.getsize(p) == 0:
                raise SystemExit(f"error: missing or empty license file {doc['url']}")

lic_root = os.path.join(out, "license")
license_files = sorted(
    os.path.relpath(os.path.join(c, f), out)
    for c, _, fs in (os.walk(lic_root) if os.path.isdir(lic_root) else []) for f in fs
)

system_json = {
    "schema": "wasi-system-v3",
    "system": {"name": os.environ["SYS_NAME"], "version": os.environ["VERSION"], "triple": os.environ["TRIPLE"]},
    "toolchain": json.loads(os.environ["TOOLCHAIN"]),
    "environment": {"PATH": "/run/current-system/sw/bin:/bin", "SHELL": "/bin/sh", "HOME": "/work", "TMPDIR": "/tmp", **json.loads(os.environ["EXTRA_ENV"])},
    "store": store,
    "prefetch": sorted(prefetch),
    "fs": {"dirs": sorted(dirs), "symlinks": symlinks, "stubs": stubs, "trees": trees},
    "licenses": {"groups": license_groups, "files": license_files},
    **json.loads(os.environ["EXTRA_META"]),
}
with open(os.path.join(out, "system.json"), "w") as fp:
    json.dump(system_json, fp, separators=(",", ":"))
PY
  ${lib.optionalString (cfg.sidecars != [ ]) ''
    find "$out" -type f \( ! -name '*.br' ! -name '*.gz' \) | LC_ALL=C sort | while IFS= read -r f; do
      ${lib.optionalString (builtins.elem "br" cfg.sidecars) ''brotli -q 11 -k -f "$f"''}
      ${lib.optionalString (builtins.elem "gz" cfg.sidecars) ''gzip -9 -n -k -f "$f"''}
    done
  ''}
''
