#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Audit FMOD P/Invoke symbols of a .NET assembly (or ilspycmd --ilcode dump)
against the fauxmod host shim and guest wire exports.

Usage:
  tools/symbol_inventory.py --consumer /path/to/App.dll
      [--log /path/to/run.log ...] [--json symbol-inventory.json]
      [--require FMOD_Studio_System_GetBankCount ...]
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHIM_SOURCES = {"core": "abi/abi_core.cpp", "studio": "abi/abi_studio.cpp", "sdl": "core/fauxmod_SDL.c"}
DEFAULT_MODULES = {
    "1.10": os.path.join(ROOT, "guest/build/fmod110s.faux.exports"),
    "2.02": os.path.join(ROOT, "guest/build/fmod202s.faux.exports"),
    "2.03": os.path.join(ROOT, "guest/build/fmod203st.faux.exports"),
    "2.04": os.path.join(ROOT, "guest/build/fmod204st.faux.exports"),
}
FMOD_LIBS = ("fmod", "fmodstudio", "fmod_SDL")
RE_ENTRY    = re.compile(r"^FMOD5?_[A-Za-z0-9_]+$")
RE_SHIM_SYM = re.compile(r"(?:\bF_API\b|\bFAUX_PUBLIC\s+FMOD_RESULT|\bFAUX_SDL_EXPORT\s+void)\s+(FMOD5?_[A-Za-z0-9_]+)\s*\(")
RE_MACRO    = re.compile(r"#define\s+([A-Z_][A-Z0-9_]*)\s*\(")
RE_CALL     = re.compile(r"\b(FMOD5?_[A-Za-z0-9_]+)\(")
RE_PINVOKE  = re.compile(r'pinvokeimpl\("([^"]+)"(?:\s+as\s+"([^"]+)")?')
RE_IL_METH  = re.compile(r"'?([A-Za-z_][A-Za-z0-9_.]*)'?\s*\(")
RE_BIN_FMOD = re.compile(rb"FMOD[5_][A-Za-z0-9_]*")
RE_OBS_MISS = re.compile(r"(?:FMOD API not provided by the shim:\s*\S+::|pinvoke MISS:.*entry=)(FMOD5?_\w+)")


def read_text(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def _body_has_reject(text, pos):
    pdepth, i, n = 0, pos, len(text)
    while i < n:
        pdepth += (text[i] == "(") - (text[i] == ")")
        if pdepth == 0:
            break
        i += 1
    else:
        return False
    j = text.find("{", i)
    if j < 0:
        return False
    depth = 0
    for k in range(j, n):
        depth += (text[k] == "{") - (text[k] == "}")
        if depth == 0:
            return "Reject(" in text[j:k + 1]
    return False


RE_CORE_SUBS = re.compile(r"#define\s+FAUX_CORE_SUBS\(X\)(.*?)\n\n", re.S)
RE_SUB_ITEM  = re.compile(r"X\(\s*([A-Za-z0-9_]+)\s*\)")


def parse_shim(shim_dir):
    syms = {}
    for table, rel in SHIM_SOURCES.items():
        text = read_text(os.path.join(shim_dir, rel))
        rmacros = [
            m.group(1) for m in RE_MACRO.finditer(text)
            if "Reject(" in text[m.end():m.end() + 600].split("\n\n", 1)[0]
        ]
        macro_rej = set()
        if rmacros:
            pat = re.compile(r"\b(?:" + "|".join(map(re.escape, rmacros)) + r")\s*\(\s*(FMOD5?_[A-Za-z0-9_]+)\b")
            macro_rej.update(m.group(1) for m in pat.finditer(text))
        calls = {}
        if "Reject(" in text:
            for m in RE_CALL.finditer(text):
                calls.setdefault(m.group(1), m.end() - 1)

        found = [m.group(1) for m in RE_SHIM_SYM.finditer(text)] + sorted(macro_rej)
        if m := RE_CORE_SUBS.search(text):
            subs = RE_SUB_ITEM.findall(m.group(1)) + re.findall(r"FAUX_FMOD5_ALIAS\(\s*([A-Za-z0-9_]+)\s*\)", text)
            for sub in subs:
                if sub != "sub":
                    found.extend((f"FMOD_{sub}", f"FMOD5_{sub}"))

        for name in found:
            e = syms.setdefault(name, {"table": table, "reject": False})
            e["table"] = table
            base = "FMOD_" + name[6:] if name.startswith("FMOD5_") else name
            if (name in macro_rej or base in macro_rej or
                    (not e["reject"] and base in calls and _body_has_reject(text, calls[base]))):
                e["reject"] = True
    return syms


def parse_il_pinvokes(text):
    out, lines = {}, text.splitlines()
    for i, line in enumerate(lines):
        m = RE_PINVOKE.search(line)
        if not m:
            continue
        lib, name = m.group(1), m.group(2)
        if not name:
            for cand in lines[i + 1:i + 6]:
                if "cil managed" not in cand and "pinvokeimpl" not in cand:
                    if mm := RE_IL_METH.search(cand):
                        name = mm.group(1)
                        break
        if name:
            out.setdefault(name, lib)
    return out


def consumer_pinvokes(assemblies, keep_il):
    result, ilspy = {}, shutil.which("ilspycmd")
    guess = lambda n: "fmod_SDL" if n.startswith("FMOD_SDL_") else ("fmodstudio" if "_Studio_" in n else "fmod")
    for asm in assemblies:
        if not os.path.exists(asm):
            print(f"warning: consumer assembly not found: {asm}", file=sys.stderr)
            continue
        blob = open(asm, "rb").read()
        parsed = None
        if not blob.startswith(b"MZ") and b"pinvokeimpl(" in blob:
            parsed = parse_il_pinvokes(blob.decode("utf-8", "replace"))
        elif ilspy:
            try:
                dump = subprocess.run([ilspy, "--ilcode", asm], stdout=subprocess.PIPE,
                                      stderr=subprocess.DEVNULL, check=True).stdout.decode("utf-8", "replace")
                parsed = parse_il_pinvokes(dump)
                if keep_il:
                    open(f"{keep_il}.{os.path.basename(asm)}.il", "w").write(dump)
            except Exception as exc:  # noqa: BLE001
                print(f"warning: ilspycmd failed on {asm} ({exc})", file=sys.stderr)
        if not parsed:
            names = {s for b in RE_BIN_FMOD.findall(blob)
                     if (s := b.decode("ascii")).startswith(("FMOD_", "FMOD5_"))}
            parsed = {n: guess(n) for n in names}
        result.update(parsed)
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--consumer", action="append", default=[],
                    help="consumer .NET assembly or ilspycmd dump (required, repeatable; e.g. /path/to/App.dll)")
    ap.add_argument("--shim-dir", default=os.path.join(ROOT, "src"))
    ap.add_argument("--module", action="append", default=[], metavar="VERSION=PATH",
                    help="guest export list (default: guest/build/fmod{110s,202s,203st,204st}.faux.exports)")
    ap.add_argument("--log", action="append", default=[])
    ap.add_argument("--json", help="write the full inventory as JSON")
    ap.add_argument("--keep-il", help="also write ilspycmd dumps")
    ap.add_argument("--list", choices=["absent", "unsupported", "guest-only", "implemented"])
    ap.add_argument("--require", action="append", default=[])
    ap.add_argument("--fail-on-absent", action="store_true")
    args = ap.parse_args()
    if not args.consumer:
        ap.error("--consumer is required (specify one or more .NET assemblies or ilspycmd dumps)")

    modules = {**DEFAULT_MODULES, **dict(s.partition("=")[::2] for s in args.module)}
    shim = parse_shim(args.shim_dir)
    def norm_export(s):
        return ("FMOD_" + s[10:]) if s.startswith("faux_wire_") else s

    guests = {v: ({l.strip() for l in read_text(p).splitlines() if l.strip()} if p and os.path.exists(p) else set())
              for v, p in modules.items()}
    guest_fmod = {v: {norm_export(s) for s in ex} for v, ex in guests.items()}
    consumer = consumer_pinvokes(args.consumer, args.keep_il)
    observed = {m for p in args.log if p and os.path.exists(p) for m in RE_OBS_MISS.findall(read_text(p))}

    g11, g20 = guest_fmod.get("1.10", set()), guest_fmod.get("2.03", set())
    rows = []
    for name, lib in sorted(consumer.items()):
        if lib not in FMOD_LIBS:
            continue
        if name in shim:
            kind, guest = ("unsupported" if shim[name]["reject"] else "implemented"), None
        else:
            kind = "absent"
            base = "FMOD_" + name[6:] if name.startswith("FMOD5_") else name
            i1, i2 = base in g11, base in g20
            guest = "both" if (i1 and i2) else ("1.10 only" if i1 else ("2.03 only" if i2 else "none"))
        rows.append({"symbol": name, "lib": lib, "kind": kind, "guest": guest,
                     "reached_missing_in_logs": name in observed,
                     "shim_table": shim.get(name, {}).get("table")})

    by_kind = {k: [r for r in rows if r["kind"] == k] for k in ("implemented", "unsupported", "absent")}
    guest_only = sorted({n for ex in guest_fmod.values() for n in ex if RE_ENTRY.match(n)} - set(shim))

    print("FMOD shim symbol inventory")
    print("  consumer assemblies :", ", ".join(os.path.relpath(p, ROOT) if os.path.exists(p) else p for p in args.consumer))
    print("  shim              : %s (%d symbols: %s)" % (
        os.path.relpath(args.shim_dir, ROOT), len(shim),
        ", ".join(f"{t}={sum(v['table'] == t for v in shim.values())}" for t in sorted(SHIM_SOURCES))))
    for ver in sorted(guests):
        print(f"  guest module {ver:<6s}: {len(guests[ver])} exports")
    print(f"  consumer surface    : {len(rows)} FMOD entry points")
    print(f"    implemented by the shim ....... {len(by_kind['implemented'])}")
    print(f"    present, honestly UNSUPPORTED .. {len(by_kind['unsupported'])}")
    print(f"    absent (P/Invoke would throw) ... {len(by_kind['absent'])}")
    for tag in ("both", "1.10 only", "2.03 only", "none"):
        if n := sum(r["guest"] == tag for r in by_kind["absent"]):
            print(f"        {('no vendor export' if tag == 'none' else 'guest supports: ' + tag):<30s} . {n}")
    print(f"    guest exports with no shim entry (unmarshalled): {len(guest_only)}")
    if observed:
        print("  entry points observed missing in logs:", ", ".join(sorted(observed)))

    def dump(title, items, extra=lambda r: ""):
        print(f"\n== {title} ({len(items)})")
        for r in items:
            print(f"   {r['symbol']:<66s} {r['lib']:<10s} {extra(r)}")

    abs_ex = lambda r: f"guest={r['guest']}{'  REACHED-IN-LOGS' if r['reached_missing_in_logs'] else ''}"
    if args.list == "guest-only":
        print(f"\n== guest exports with no shim entry ({len(guest_only)})")
        for n in guest_only: print(f"   {n}")
    elif args.list in ("absent", "implemented", "unsupported"):
        titles = {"absent": "absent consumer symbols", "implemented": "implemented", "unsupported": "honestly unsupported"}
        dump(titles[args.list], by_kind[args.list], abs_ex if args.list == "absent" else (lambda r: ""))
    else:
        dump("absent consumer symbols", by_kind["absent"], abs_ex)
        dump("honestly unsupported (return FMOD_ERR_UNSUPPORTED)", by_kind["unsupported"])

    if args.json:
        open(args.json, "w").write(json.dumps({
            "consumer": args.consumer, "rows": rows,
            "shim": {k: {"table": v["table"], "reject": v["reject"]} for k, v in sorted(shim.items())},
            "guest_exports": {k: sorted(v) for k, v in guests.items()},
            "guest_only": guest_only, "observed_missing": sorted(observed),
        }, indent=1))
        print(f"\nwrote {args.json}")

    by_name = {r["symbol"]: r for r in rows}
    failed = False
    for want in args.require:
        row = by_name.get(want)
        if not row or row["kind"] != "implemented":
            print(f"REQUIRED SYMBOL NOT IMPLEMENTED: {want} ({row['kind'] if row else 'unknown'})", file=sys.stderr)
            failed = True
    if args.fail_on_absent and by_kind["absent"]:
        print(f"ABSENT CONSUMER SYMBOLS: {len(by_kind['absent'])}", file=sys.stderr)
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
