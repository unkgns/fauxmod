#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Minimal WASM binary inspector: sections, imports, exports, producer, features.
Usage: wasmscan.py <file.wasm> [--exports-only]
"""
from collections import Counter
import os
import re
import struct
import sys

SEC_NAMES = ("custom", "type", "import", "function", "table", "memory", "global",
             "export", "start", "elem", "code", "data", "datacount")
VALTYPE = {0x7F: "i32", 0x7E: "i64", 0x7D: "f32", 0x7C: "f64",
           0x7B: "v128", 0x70: "funcref", 0x6F: "externref"}
RE_PREFIX = re.compile(rb"[\xfc\xfd\xfe]")


def uleb(b, i):
    r = s = 0
    while True:
        x = b[i]; i += 1
        r |= (x & 0x7F) << s
        if not (x & 0x80):
            return r, i
        s += 7


def rstr(b, i):
    n, i = uleb(b, i)
    return b[i:i + n].decode("utf8", "replace"), i + n


def rlim(b, i):
    fl = b[i]
    mn, i = uleb(b, i + 1)
    mx, i = uleb(b, i) if (fl & 1) else (None, i)
    return (mn, mx), i


def scan(path, exports_only=False):
    b = open(path, "rb").read()
    if b[:4] != b"\x00asm":
        sys.exit(f"not a wasm binary: {path}")
    ver, i, n = struct.unpack("<I", b[4:8])[0], 8, len(b)
    sections, types, imports, exports, mems, tables = [], [], [], [], [], []
    nfuncs = nglobals = elem_cnt = 0
    start = producers = None
    feats = set()

    while i < n:
        sid = b[i]
        size, i = uleb(b, i + 1)
        end = i + size
        sections.append((SEC_NAMES[sid] if sid < len(SEC_NAMES) else f"sec{sid}", size))
        if exports_only and sid != 7:
            i = end
            continue
        j = i
        if sid == 0:
            sn, j = rstr(b, j)
            if sn == "producers":
                producers = b[j:end].hex()[:200]
        elif sid == 1:
            cnt, j = uleb(b, j)
            for _ in range(cnt):
                assert b[j] == 0x60
                np, j = uleb(b, j + 1); ps = [VALTYPE.get(x, hex(x)) for x in b[j:j + np]]
                nr, j = uleb(b, j + np); rs = [VALTYPE.get(x, hex(x)) for x in b[j:j + nr]]; j += nr
                types.append((ps, rs))
        elif sid == 2:
            cnt, j = uleb(b, j)
            for _ in range(cnt):
                mod, j = rstr(b, j); fld, j = rstr(b, j); kind = b[j]; j += 1
                if kind == 0:   ti, j = uleb(b, j); imports.append((mod, fld, "func", ti))
                elif kind == 1: et = VALTYPE.get(b[j], hex(b[j])); lim, j = rlim(b, j + 1); imports.append((mod, fld, "table", (et, *lim)))
                elif kind == 2: lim, j = rlim(b, j); imports.append((mod, fld, "memory", lim))
                elif kind == 3: imports.append((mod, fld, "global", (VALTYPE.get(b[j], hex(b[j])), b[j + 1]))); j += 2
        elif sid == 3: nfuncs, _ = uleb(b, j)
        elif sid == 4:
            cnt, j = uleb(b, j)
            for _ in range(cnt):
                et = VALTYPE.get(b[j], hex(b[j])); lim, j = rlim(b, j + 1); tables.append((et, *lim))
        elif sid == 5:
            cnt, j = uleb(b, j)
            for _ in range(cnt): lim, j = rlim(b, j); mems.append(lim)
        elif sid == 6: nglobals, _ = uleb(b, j)
        elif sid == 7:
            cnt, j = uleb(b, j)
            for _ in range(cnt):
                fld, j = rstr(b, j); kind = b[j]; idx, j = uleb(b, j + 1)
                exports.append((fld, kind, idx))
            if exports_only:
                break
        elif sid == 8: start, _ = uleb(b, j)
        elif sid == 9: elem_cnt, _ = uleb(b, j)
        elif sid == 10:
            for m in RE_PREFIX.finditer(b, j, end):
                op = b[m.start()]
                if op == 0xFD: feats.add("simd(0xFD)")
                elif m.start() + 1 < end:
                    sub, _ = uleb(b, m.start() + 1)
                    if sub < 256: feats.add(f"0x{op:02X}:{sub}")
        i = end
    return dict(ver=ver, sections=sections, types=types, imports=imports, exports=exports,
                nfuncs=nfuncs, mems=mems, tables=tables, nglobals=nglobals, start=start,
                elem_cnt=elem_cnt, producers=producers, feats=sorted(feats))


def main():
    if len(sys.argv) < 2:
        sys.exit(f"usage: {sys.argv[0]} <file.wasm> [--exports-only]")
    path, exp_only = sys.argv[1], "--exports-only" in sys.argv[2:]
    r = scan(path, exports_only=exp_only)
    if exp_only:
        for fld, _, _ in r["exports"]: print(fld)
        return
    print("version", hex(r["ver"]), "size", os.path.getsize(path))
    print("sections", r["sections"])
    print("types", len(r["types"]), "funcs", r["nfuncs"], "mems", r["mems"], "tables", r["tables"],
          "globals", r["nglobals"], "elems", r["elem_cnt"], "start", r["start"])
    print("producers", r["producers"])
    print("feature hints", r["feats"])
    print(f"imports: {len(r['imports'])}")
    for mod, cnt in Counter(m for m, _, _, _ in r["imports"]).most_common():
        print(f"  module {mod!r}: {cnt}")
    print(f"exports: {len(r['exports'])}")
    print("  export kinds", dict(Counter(k for _, k, _ in r["exports"])))


if __name__ == "__main__":
    main()
