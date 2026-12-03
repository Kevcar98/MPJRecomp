"""python -m translation.lifter {census|difftest|emit} --dump <dump> --work <work> [--only NAME ...] [--jobs N]

emit also writes <work>/gen/build.ninja; add --build to run ninja on it."""

import argparse
import collections
import glob
import json
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor

from translation.loader import layout, pipeline

from . import driver


def main(argv=None):
    ap = argparse.ArgumentParser(prog="translation.lifter")
    ap.add_argument("cmd", choices=["census", "difftest", "emit"])
    ap.add_argument("--build", action="store_true", help="emit: run ninja afterwards")
    ap.add_argument("--opt", default="-O2", help="emit: optimisation flag for generated C")
    ap.add_argument("--resample", action="store_true", help="difftest: resample instruction shapes")
    ap.add_argument("--dump", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--only", action="append")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    a = ap.parse_args(argv)

    if a.cmd == "difftest":
        from . import difftest_run
        sys.exit(difftest_run.main(a.dump, a.work, a.resample))
    try:
        exefs, nros, order, _ = pipeline.load_all(a.dump)
    except pipeline.LoadError as e:
        sys.exit(f"refusing: {e}")
    bases = layout.assign(exefs, nros, order)
    jobs = [("nso", os.path.join(a.dump, "exefs", n), n, bases[n], a.work) for n in ("rtld", "main", "subsdk0", "sdk")]
    for p in sorted(glob.glob(os.path.join(a.dump, "romfs", "nro", "**", "*.nro"), recursive=True)):
        n = os.path.splitext(os.path.basename(p))[0]
        jobs.append(("nro", p, n, bases[n], a.work))
    if a.only:
        jobs = [j for j in jobs if j[2] in a.only]
    jobs.sort(key=lambda j: -os.path.getsize(j[1]))

    if a.cmd == "emit":
        sys.exit(run_emit(a, jobs))

    t0 = time.time()
    total = collections.Counter()
    examples = {}
    forms = collections.Counter()
    per = []
    with ProcessPoolExecutor(max_workers=a.jobs) as ex:
        for name, nfun, insns, reasons, exs, secs in ex.map(driver.census_job, jobs):
            per.append((name, nfun, insns, sum(reasons.values()), secs))
            total.update(reasons)
            for k, v in exs.pop("_forms").items():
                forms[k] += v
            for k, v in exs.items():
                examples.setdefault(k, (name,) + tuple(v))
            total["_functions"] += nfun
            total["_insns"] += insns
    print(f"lifted {total['_functions']:,} functions, {total['_insns']:,} instructions "
          f"in {len(per)} modules, {time.time() - t0:.0f}s wall")
    for name, nfun, insns, bad, secs in sorted(per, key=lambda r: -r[2])[:5]:
        print(f"  {name:10} {nfun:8,} functions {insns:11,} insns  {bad:6,} not translated  {secs:6.1f}s")
    bad = {k: v for k, v in total.items() if not k.startswith("_")}
    print(f"not translated: {sum(bad.values()):,} in {len(bad)} reasons")
    for why, n in sorted(bad.items(), key=lambda kv: -kv[1]):
        mod, off, w = examples[why]
        print(f"  {why:40} {n:9,}   e.g. {mod}+{off:#x} ({driver.mnemonic(w)})")
    print("by form (reason|mnemonic):")
    for k, v in forms.most_common(60):
        print(f"  {k:40} {v:7,}")
    out = os.path.join(a.work, "lift_census.json")
    with open(out, "w") as f:
        json.dump({"total": total, "modules": per, "forms": forms}, f, indent=1)


def run_emit(a, jobs):
    import shutil
    import subprocess
    from . import emit
    t0 = time.time()
    rows = []
    with ProcessPoolExecutor(max_workers=a.jobs) as ex:
        for r in ex.map(emit.emit_job, jobs):
            rows.append(r)
    tot = collections.Counter()
    for r in rows:
        tot.update({k: v for k, v in r.items() if isinstance(v, (int, float)) and k != "seconds"})
    print(f"emitted {len(rows)} modules in {time.time() - t0:.0f}s: {tot['functions']:,} functions "
          f"({tot['extra']:,} added by fall-through), {tot['insns']:,} instructions, {tot['files']:,} C files "
          f"({tot['changed']:,} written), not translated {tot['bad']:,}, overridden SDK functions {tot['overrides']}")
    print(f"  landing pads {tot['pads']:,}, resume entries {tot['resume']:,}, functions entered through nro_catch_call {tot['catchers']:,}")
    for r in sorted(rows, key=lambda r: -r["insns"])[:4]:
        print(f"  {r['module']:10} {r['functions']:8,} functions {r['insns']:11,} insns {r['files']:4} files {r['seconds']:6.1f}s")
    clang = os.environ.get("MPJ_CLANG") or shutil.which("clang")
    if not clang:
        try:                                            # a developer checkout: llvm-mingw in this PC's tools folder
            from tools import localpaths
            clang = localpaths.clang()
        except ImportError:
            clang = "clang"
    names = sorted(os.listdir(os.path.join(a.work, "gen")))
    names = [n for n in names if os.path.isdir(os.path.join(a.work, "gen", n)) and n not in ("obj", "bin", "stub")]
    emit.write_ninja(a.work, names, clang, a.opt)
    shutil.copyfile(driver.OVERRIDES_FILE, os.path.join(a.work, "gen", "overrides.txt"))   # read by mpj.exe
    print(f"resolved {driver.write_hle_keys(a.dump, a.work)} keys of the game's own functions and data (gen/hle_keys.txt)")
    print(f"wrote {os.path.join(a.work, 'gen', 'build.ninja')} for {len(names)} modules")
    if a.build:
        ninja = shutil.which("ninja") or os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Links\ninja.exe")
        t1 = time.time()
        r = subprocess.run([ninja, "-C", os.path.join(a.work, "gen"), "-k", "0"], capture_output=True, text=True)
        tail = "\n".join(r.stdout.splitlines()[-15:])
        print(tail)
        print(f"ninja exit {r.returncode} in {time.time() - t1:.0f}s")
        return r.returncode
    return 0


if __name__ == "__main__":
    main()
