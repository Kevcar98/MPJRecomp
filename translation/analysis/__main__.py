"""python -m translation.analysis --dump <dump> --work <work> [--only main]

Function discovery for every module. Writes analysis/<module>.json and
analysis/summary.json to the work dir; prints counts only.
"""

import argparse
import collections
import glob
import json
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor

from translation.loader import module, pipeline

from .worker import job


def main(argv=None):
    ap = argparse.ArgumentParser(prog="translation.analysis")
    ap.add_argument("--dump", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--only", action="append", help="analyse only these modules")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    a = ap.parse_args(argv)

    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    work = os.path.abspath(a.work)
    if os.path.commonpath([repo, work]) == repo:
        sys.exit(f"refusing: work dir {work} is inside the repo")
    try:
        pipeline.load_all(a.dump)      # version + NRR checks
    except pipeline.LoadError as e:
        sys.exit(f"refusing: {e}")
    out_dir = os.path.join(work, "analysis")
    os.makedirs(out_dir, exist_ok=True)

    jobs = [("nso", os.path.join(a.dump, "exefs", n), n, out_dir) for n in ("rtld", "main", "subsdk0", "sdk")]
    for p in sorted(glob.glob(os.path.join(a.dump, "romfs", "nro", "**", "*.nro"), recursive=True)):
        jobs.append(("nro", p, os.path.splitext(os.path.basename(p))[0], out_dir))
    if a.only:
        jobs = [j for j in jobs if j[2] in a.only]
    # biggest first for better packing
    jobs.sort(key=lambda j: -os.path.getsize(j[1]))

    t0 = time.time()
    results = {}
    with ProcessPoolExecutor(max_workers=a.jobs) as ex:
        for name, stats, gaps, secs in ex.map(job, jobs):
            results[name] = (stats, gaps, secs)
    print(f"analysed {len(results)} modules in {time.time() - t0:.1f}s")

    cols = ["functions", "functions_fde", "functions_loose", "secondary_entries", "fde_only",
            "fde_with_lsda", "landing_pads", "br_jump_table_pattern", "br_other", "blr"]
    print(f"{'module':10} " + " ".join(f"{c[:12]:>12}" for c in cols) + f" {'cover%':>7} {'gap code?':>9}")

    def row(name, st):
        cov = 100 * st["covered_bytes"] / max(st["text_bytes"], 1)
        return (f"{name:10} " + " ".join(f"{st.get(c, 0):12,}" for c in cols) +
                f" {cov:7.3f} {st.get('gap_code?_bytes', 0):9,}")

    for n in ("rtld", "main", "subsdk0", "sdk"):
        if n in results:
            print(row(n, results[n][0]))
    nro_tot = collections.Counter()
    for n, (st, _, _) in results.items():
        if n not in ("rtld", "main", "subsdk0", "sdk"):
            nro_tot.update(st)
    if nro_tot:
        print(row(f"NRO x{sum(1 for n in results if n not in ('main', 'subsdk0', 'sdk'))}", nro_tot))
    total = collections.Counter()
    for st, _, _ in results.values():
        total.update(st)
    print(row("TOTAL", total))

    print("\nseed sources (TOTAL):", {k[6:]: total[k] for k in sorted(total) if k.startswith("seeds_")})
    print("mid-FDE seeds (TOTAL):", {k[8:]: total[k] for k in sorted(total) if k.startswith("mid_fde_")})
    print("gaps (TOTAL bytes):", {k[4:-6]: total[k] for k in sorted(total) if k.startswith("gap_") and k.endswith("_bytes")},
          "| code? ranges:", total["gap_code_ranges"])
    other = {k: total[k] for k in ("fde_outside_text", "fde_overlaps", "lsda_parse_errors", "bl_outside_text",
                                   "adr_jump_table_bases", "reloc_code_pointers", "br_outside_functions")}
    print("other:", other)
    worst = sorted(((st.get("gap_code?_bytes", 0), n) for n, (st, _, _) in results.items()), reverse=True)[:5]
    print("most unexplained gap bytes:", worst)
    with open(os.path.join(out_dir, "summary.json"), "w") as f:
        json.dump({n: st for n, (st, _, _) in results.items()}, f, indent=1)


if __name__ == "__main__":
    main()
