#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Drive the fauxmod FMOD benchmark across native 2.x and WAMR guest backends.

Requires --banks <dir> and --sdk20 <fmod_linux_sdk>; verifies cross-backend
bank event-count and event-selection parity before writing benchmark.{json,csv}.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SHIM = ROOT / "src"
DEFAULT_OUT = ROOT / "build" / "benchmark"
DEFAULT_WAMR = Path(os.environ.get("WAMR_ROOT_DIR", ROOT / "third_party" / "wamr"))
ARCH_MAP = {"aarch64": "arm64", "arm64": "arm64", "x86_64": "x86_64", "amd64": "x86_64"}


def sh(cmd):
    print("+", " ".join(str(c) for c in cmd), file=sys.stderr)
    subprocess.run([str(c) for c in cmd], check=True)


def find_sdk_lib(sdk20, sub, stem):
    arch = ARCH_MAP.get(platform.machine().lower(), platform.machine())
    libdir = sdk20 / "api" / sub / "lib" / arch
    matches = sorted(p for p in libdir.glob(f"{stem}.so.*") if p.is_file())
    if not matches:
        sys.exit(f"error: could not find {stem}.so.* under {libdir}")
    return matches[0]


def build(out, sdk20, wamr_root):
    out.mkdir(parents=True, exist_ok=True)
    libdir = out / "lib"
    libdir.mkdir(exist_ok=True)
    sonames = []
    for sub, stem in (("studio", "libfmodstudio"), ("core", "libfmod")):
        src = find_sdk_lib(sdk20, sub, stem)
        soname = ".".join(src.name.split(".")[:3])
        link = libdir / soname
        link.unlink(missing_ok=True)
        link.symlink_to(src)
        sonames.append(soname)

    inc_sdk = [f"-I{sdk20}/api/core/inc", f"-I{sdk20}/api/studio/inc"]
    inc_shim = [f"-I{ROOT / 'include'}", f"-I{ROOT / 'include/fauxmod'}", f"-I{SHIM}",
                f"-I{wamr_root / 'core/iwasm/include'}", *inc_sdk]
    cxx_flags = ["clang++", "-O2", "-std=c++20", "-fno-exceptions", "-fno-rtti",
                 "-Wall", "-Wextra", "-Wno-unused-parameter"]
    shim_flags = [*cxx_flags, "-fno-threadsafe-statics", "-fvisibility=hidden",
                  "-DWASM_DISABLE_HW_BOUND_CHECK=1", "-DWASM_ENABLE_THREAD_MGR=1"]
    cxx_srcs = [ROOT / "tools/bench_shim.cpp", SHIM / "core/runtime.cpp",
                SHIM / "core/audio_puller.cpp", SHIM / "core/wasi_preview1.cpp",
                SHIM / "abi/abi_core.cpp", SHIM / "abi/abi_studio.cpp", SHIM / "abi/abi_symbols.cpp"]

    native_obj = out / "bench_native.o"
    objs = [out / f"{s.stem}.o" for s in cxx_srcs] + [out / "fauxmod_SDL.o"]
    jobs = [[*cxx_flags, "-c", ROOT / "tools/bench_native.cpp", "-o", native_obj, *inc_sdk]]
    jobs += [[*shim_flags, "-c", s, "-o", o, *inc_shim] for s, o in zip(cxx_srcs, objs)]
    jobs.append(["clang", "-O2", "-fvisibility=hidden", "-c", SHIM / "core/fauxmod_SDL.c", "-o", objs[-1], *inc_shim])
    with ThreadPoolExecutor(max_workers=min(len(jobs), os.cpu_count() or 4)) as pool:
        list(pool.map(sh, jobs))

    links = [
        ["clang", "-O2", "-o", out / "bench_native", native_obj, f"-L{libdir}",
         *(f"-l:{n}" for n in sonames), "-Wl,-rpath,$ORIGIN/lib", "-lm"],
        ["clang", "-O2", "-o", out / "bench_shim", *objs,
         ROOT / "build/libwamr_host.a", "-lm", "-ldl", "-lpthread"],
    ]
    with ThreadPoolExecutor(max_workers=2) as pool:
        list(pool.map(sh, links))


def run_json(cmd):
    p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr[-2000:])
        sys.exit(f"benchmark failed: {' '.join(str(c) for c in cmd)}")
    doc = json.loads(p.stdout)
    if doc.get("failures"):
        sys.stderr.write(p.stderr[-2000:])
        sys.exit(f"benchmark reported {doc['failures']} failure(s): {' '.join(str(c) for c in cmd)}")
    return doc


def med(xs):
    xs = [x for x in xs if x is not None]
    return statistics.median(xs) if xs else None


def verify_parity(native_runs, shim_data):
    refs = {}
    def check(key, tag, val):
        if not val:
            sys.exit(f"parity error: {tag} reported empty {key}")
        if key not in refs:
            refs[key] = (tag, val)
        elif val != refs[key][1]:
            sys.exit(f"parity mismatch in {key}: {tag} got {val!r}, expected {refs[key][1]!r} ({refs[key][0]})")

    for i, d in enumerate(native_runs):
        for rep in d["bank_runs"]:
            check("banks", f"native[{i}].rep{rep['rep']}", [(b["name"], b["events"]) for b in rep["banks"]])
        check("api_event", f"native[{i}]", d.get("api_event"))
        check("mix_event", f"native[{i}]", d.get("mix_event"))
    for label, secs in shim_data.items():
        for i, d in enumerate(secs["load"]):
            for rep in d["bank_runs"]:
                check("banks", f"{label}[{i}].rep{rep['rep']}", [(b["name"], b["events"]) for b in rep["banks"]])
        for i, d in enumerate(secs["mix"]):
            check("api_event", f"{label}:mix[{i}]", d.get("api_event"))
            check("mix_event", f"{label}:mix[{i}]", d.get("mix_event"))
        for i, d in enumerate(secs["paced"]):
            check("mix_event", f"{label}:paced[{i}]", d.get("mix_event"))
    return refs["banks"][1], refs["api_event"][1], refs["mix_event"][1]


def rows_for(backend, sdk, engine, load_runs, mix_runs, paced_runs=None):
    rows = []
    add = lambda m, v, u: rows.append(dict(backend=backend, sdk=sdk, engine=engine, metric=m, value=v, unit=u))
    per_load, per_flush, totals = {}, {}, []
    for run in load_runs:
        for rep in run.get("bank_runs", []):
            totals.append(rep["total_ms"])
            for b in rep["banks"]:
                per_load.setdefault(b["name"], []).append(b["load_ms"])
                per_flush.setdefault(b["name"], []).append(b.get("flush_ms"))
    add("bank_load_total_ms", med(totals), "ms")
    for k, v in per_load.items():  add("bank_load__" + k.replace(" ", "_"), med(v), "ms")
    for k, v in per_flush.items(): add("bank_flush__" + k.replace(" ", "_"), med(v), "ms")
    if paced_runs is not None:
        add("bank_flush_ms", med([r["bank_runs"][-1]["flush_ms"] for r in load_runs if r["bank_runs"]]), "ms")

    api_acc = {}
    for r in mix_runs:
        for c in r.get("api_calls", []):
            api_acc.setdefault(c["name"], []).append(c["cpu_ns"])
    for k, v in api_acc.items(): add("api_cpu_ns__" + k, med(v), "ns")

    mixers = [r["mixer"] for r in mix_runs if r.get("mixer")]
    idle, active = med([m["idle"]["cpu_ns_per_block"] for m in mixers]), med([m["active"]["cpu_ns_per_block"] for m in mixers])
    add("mixer_idle_cpu_ns_per_block", idle, "ns/block")
    add("mixer_active_cpu_ns_per_block", active, "ns/block")
    add("mixer_active_minus_idle_cpu_ns_per_block", active - idle if (active is not None and idle is not None) else None, "ns/block")
    add("mixer_channels_end", med([m.get("channels_playing_end") for m in mixers]), "channels")
    add("mixer_playback_state_end", med([m.get("playback_state_end") for m in mixers]), "state")
    add("mixer_active_pcm_bytes", med([m["active"].get("pcm_bytes", m.get("capture_bytes")) for m in mixers]), "bytes")

    if paced_runs is None:
        add("paced_cpu_ns_per_block", None, "ns/block")
    else:
        ps = [r["paced"] for r in paced_runs if r.get("paced")]
        if ps:
            add("paced_cpu_ns_per_block", med([p["paced_cpu_ns_per_block"] for p in ps]), "ns/block")
            add("paced_wall_ns_per_block", med([p["paced_wall_ns_per_block"] for p in ps]), "ns/block")
            add("raw_equal_cpu_ns_per_block", med([p["raw_equal_cpu_ns_per_block"] for p in ps]), "ns/block")
            blk, calls = med([p["blocks"] for p in ps]), med([p["wrapper_calls"] for p in ps])
            add("paced_wrapper_calls_per_block", calls / blk if blk else None, "calls/block")
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--build", action="store_true", help="compile bench_native and bench_shim first")
    ap.add_argument("--quick", action="store_true", help="fast smoke benchmark (1 run/rep, 200 blocks)")
    ap.add_argument("--banks", type=Path, required=True, help="directory containing .bank files (required)")
    ap.add_argument("--sdk20", type=Path, required=True, help="FMOD 2.x Linux SDK root (required)")
    ap.add_argument("--wamr-root", type=Path, default=DEFAULT_WAMR)
    ap.add_argument("--runs", type=int)
    ap.add_argument("--reps", type=int)
    ap.add_argument("--blocks", type=int)
    ap.add_argument("--api-n", type=int)
    ap.add_argument("--paced-blocks", type=int)
    ap.add_argument("--api-event")
    ap.add_argument("--mix-event")
    args = ap.parse_args()

    banks, sdk20, out = args.banks.resolve(), args.sdk20.resolve(), args.out.resolve()
    if not banks.is_dir():
        sys.exit(f"error: --banks directory does not exist: {banks}")
    if not (sdk20 / "api" / "studio" / "inc").is_dir():
        sys.exit(f"error: --sdk20 missing api/studio/inc: {sdk20}")
    if args.build:
        build(out, sdk20, args.wamr_root.resolve())

    runs   = args.runs         if args.runs         is not None else (1 if args.quick else 3)
    reps   = args.reps         if args.reps         is not None else (1 if args.quick else 3)
    blocks = args.blocks       if args.blocks       is not None else (200 if args.quick else 2000)
    api_n  = args.api_n        if args.api_n        is not None else (2000 if args.quick else 20000)
    pblk   = args.paced_blocks if args.paced_blocks is not None else (8 if args.quick else 256)
    ev_flags = ([*(["--api-event", args.api_event] if args.api_event else []),
                 *(["--mix-event", args.mix_event] if args.mix_event else [])])

    print("== native 2.x", file=sys.stderr)
    native_runs = [run_json([out / "bench_native", "--banks", banks, "--reps", reps,
                             "--blocks", blocks, "--api-n", api_n, *ev_flags]) for _ in range(runs)]
    modules = [
        ("wamr-2.03-aot",  ROOT / "guest/build/fmod203t.aot",  "0x00020315", "2.03", "aot"),
        ("wamr-2.03-wasm", ROOT / "guest/build/fmod203t.wasm", "0x00020315", "2.03", "interp"),
        ("wamr-1.10-aot",  ROOT / "guest/build/fmod110s.aot",  "0x00011020", "1.10", "aot"),
        ("wamr-1.10-wasm", ROOT / "guest/build/fmod110s.wasm", "0x00011020", "1.10", "interp"),
    ]
    shim_data = {}
    for label, mod, ver, _, _ in modules:
        print(f"== {label}", file=sys.stderr)
        shim_data[label] = {
            sec: [run_json([out / "bench_shim", "--module", mod, "--version", ver, "--label", label,
                            "--section", sec, "--banks", banks, "--reps", reps, "--blocks", blocks,
                            "--api-n", api_n, "--paced-blocks", pblk, "--sleep-us", 1000, *ev_flags])
                  for _ in range(runs)]
            for sec in ("load", "mix", "paced")
        }

    bank_sig, api_ev, mix_ev = verify_parity(native_runs, shim_data)
    print(f"== parity ok: {len(bank_sig)} banks, api_event={api_ev}, mix_event={mix_ev}", file=sys.stderr)

    all_rows = rows_for("native", "2.03", "native", native_runs, native_runs)
    for label, _, _, sdk, eng in modules:
        d = shim_data[label]
        all_rows += rows_for(label, sdk, eng, d["load"], d["mix"], d["paced"])

    out.mkdir(parents=True, exist_ok=True)
    (out / "benchmark.json").write_text(json.dumps({
        "native": {"2.x": native_runs}, "shim": shim_data,
        "parity": {"banks": bank_sig, "api_event": api_ev, "mix_event": mix_ev},
    }, indent=2))
    with (out / "benchmark.csv").open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=["backend", "sdk", "engine", "metric", "value", "unit"])
        w.writeheader()
        w.writerows(all_rows)
    print(f"wrote {out / 'benchmark.json'} and {out / 'benchmark.csv'}", file=sys.stderr)

    summary = {"mixer_active_minus_idle_cpu_ns_per_block", "mixer_idle_cpu_ns_per_block",
               "mixer_active_cpu_ns_per_block", "paced_cpu_ns_per_block",
               "raw_equal_cpu_ns_per_block", "bank_load_total_ms",
               "mixer_channels_end", "mixer_playback_state_end"}
    for r in all_rows:
        if r["metric"] in summary:
            v = r["value"]
            print(f"{r['backend']:16s} {r['metric']:44s} {v if v is None else round(v, 1)} {r['unit']}")


if __name__ == "__main__":
    main()
