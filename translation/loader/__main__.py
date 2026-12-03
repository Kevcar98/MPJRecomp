"""python -m translation.loader --dump <dump> --work <work>

Loads exefs NSOs and romfs NROs, checks they are v2.2.0, assigns fixed guest
bases, runs the reference link, writes ELFs (base 0, unrelocated) and
layout.json into the work directory, and prints a metadata-only report.
Nothing is written inside the repository.
"""

import argparse
import collections
import json
import os
import sys
import time

from . import elf, layout, link, pipeline
from .pipeline import EXPECTED_MAIN_BUILD_ID


def main(argv=None):
    ap = argparse.ArgumentParser(prog="translation.loader")
    ap.add_argument("--dump", required=True, help="folder holding exefs/ and romfs/")
    ap.add_argument("--work", required=True, help="output folder, outside the repo")
    ap.add_argument("--no-elf", action="store_true", help="skip writing ELF files")
    a = ap.parse_args(argv)

    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    work = os.path.abspath(a.work)
    if os.path.commonpath([repo, work]) == repo:
        sys.exit(f"refusing: work dir {work} is inside the repo")
    t0 = time.time()

    try:
        exefs, nros, nro_order, nrr_count = pipeline.load_all(a.dump)
    except pipeline.LoadError as e:
        sys.exit(f"refusing: {e}")

    # ---- layout + link
    bases = layout.assign(exefs, nros, nro_order)
    modules = {**exefs, **nros}
    boot_scope, full_scope = pipeline.scopes(exefs, nros, bases)
    t1 = time.time()
    res = link.link(modules, bases, boot_scope, full_scope)
    t2 = time.time()

    # ---- outputs (work dir only)
    os.makedirs(work, exist_ok=True)
    elf_checks = {}
    if not a.no_elf:
        elf_dir = os.path.join(work, "elf")
        os.makedirs(elf_dir, exist_ok=True)
        for name, m in modules.items():
            if name == "rtld":
                continue
            data = elf.module_to_elf(m)
            with open(os.path.join(elf_dir, name + ".elf"), "wb") as f:
                f.write(data)
            s = elf.read_elf_summary(data)
            elf_checks[name] = (s["machine"] == 183 and s["dynsym_count"] == len(m.symbols)
                                and s["phnum"] == 4)
    out = {
        "main_build_id": EXPECTED_MAIN_BUILD_ID,
        "modules": {
            n: {
                "kind": modules[n].kind, "base": hex(bases[n]),
                "map_size": hex(modules[n].map_size), "build_id": modules[n].build_id,
                "file_sha256": modules[n].file_sha256,
                "relocated_image_sha256": res.stats[n]["sha256"] if n in res.stats else None,
                "init_array": list(modules[n].init_array()),
                "relocs": dict(res.stats[n]["applied"]) if n in res.stats else {},
            } for n in sorted(bases, key=lambda n: bases[n])
        },
    }
    with open(os.path.join(work, "layout.json"), "w") as f:
        json.dump(out, f, indent=1)
    # the same reference values for the C runtime (system/runtime/loader.c), one module per line:
    #   name kind base map_size relocated_image_sha256
    with open(os.path.join(work, "layout.txt"), "w", newline="\n") as f:
        for n in sorted(bases, key=lambda n: bases[n]):   # rtld: no reference hash ("-"), it relocates itself
            f.write("%s %s %x %x %s\n" % (n, modules[n].kind, bases[n], modules[n].map_size,
                                           res.stats[n]["sha256"] if n in res.stats else "-"))

    # ---- report
    print(f"loaded {len(exefs)} exefs modules + {len(nros)} NROs "
          f"(NRR lists {nrr_count}); load {t1 - t0:.1f}s, link {t2 - t1:.1f}s")
    print(f"{'module':10} {'base':>14} {'map':>10} {'RELR':>7} {'ABS64':>7} {'GLOB':>6} "
          f"{'JSLOT':>6} {'REL':>5} {'unres':>5} {'weak0':>5} {'preempt':>7} {'oor':>4} {'elf':>4}")

    def row(n):
        st = res.stats[n]
        ap_ = st["applied"]
        return (f"{n:10} {bases[n]:#14x} {modules[n].map_size:#10x} {ap_['RELR']:7} "
                f"{ap_['ABS64']:7} {ap_['GLOB_DAT']:6} {ap_['JUMP_SLOT']:6} {ap_['RELATIVE']:5} "
                f"{len(st['unresolved_strong']):5} {st['unresolved_weak']:5} {st['preempted']:7} "
                f"{st['out_of_range_count']:4} {('ok' if elf_checks.get(n) else '-'):>4}")

    for n in boot_scope:
        print(row(n))
    tot = collections.Counter()
    worst = []
    for n in nros:
        st = res.stats[n]
        tot.update(st["applied"])
        tot["unres"] += len(st["unresolved_strong"])
        tot["weak0"] += st["unresolved_weak"]
        tot["preempt"] += st["preempted"]
        tot["oor"] += st["out_of_range_count"]
        tot["elf_ok"] += bool(elf_checks.get(n))
        tot["from_nro"] += sum(c for p, c in st["bound_from"].items() if p in nros and p != n)
        worst.append((st["preempted"], n))
    print(f"{'NRO x' + str(len(nros)):10} {'':>14} {'':>10} {tot['RELR']:7} {tot['ABS64']:7} "
          f"{tot['GLOB_DAT']:6} {tot['JUMP_SLOT']:6} {tot['RELATIVE']:5} {tot['unres']:5} "
          f"{tot['weak0']:5} {tot['preempt']:7} {tot['oor']:4} {tot['elf_ok']:4}")
    print(f"NRO imports bound to another NRO: {tot['from_nro']}")
    mst = res.stats["main"]
    print(f"main imports bound from: {dict(mst['bound_from'])}; "
          f"only an NRO could provide: {mst['bound_from_nro_only']}")
    for n in boot_scope:
        st = res.stats[n]
        if st["unresolved_strong"]:
            print(f"{n}: {len(st['unresolved_strong'])} unresolved strong imports, first: "
                  f"{st['unresolved_strong'][:5]}")
        for kind, where, v in st["out_of_range"][:5]:
            print(f"{n}: {kind} at +{where:#x} -> {v:#x} outside every module")
    print("most preempted NROs:", sorted(worst, reverse=True)[:5])
    print("relocs bound locally by LOCAL/hidden/protected:", {n: res.stats[n]["local_visibility"] for n in boot_scope},
          "NROs total", sum(res.stats[n]["local_visibility"] for n in nros))
    print(f"wrote {work}{os.sep}layout.json" + ("" if a.no_elf else f" and {len(elf_checks)} ELFs"))
    print(f"total {time.time() - t0:.1f}s")


if __name__ == "__main__":
    main()
