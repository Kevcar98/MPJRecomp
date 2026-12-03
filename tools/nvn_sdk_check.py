"""Check graphics/wt/nvn_sdk.c's NVN 13.3.2 assumptions against OUR sdk (17.5.9) and locate its data (M7 step 4).

  python -m tools.nvn_sdk_check --dump <dump> --procs <work>/run/nvn_procs.txt [--fn NAME]

nvn_procs.txt is written at start-up by graphics/compat/nvn_sdk_mpj.c (entry points from the SDK's own lookup).
Prints summaries only: per setter the field it stores (offset, width); per function its calls, the addresses it
forms with ADRP (+ADD/LDR), and the structure fields it reads. --fn NAME: that summary for one function.
No instruction words or game bytes are printed.
"""
import argparse
import os
import struct
import sys

import capstone
from capstone import arm64

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from translation.loader import module  # noqa: E402
from tools.nvn_sdk_locate import relocated, seg  # noqa: E402

CS = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
CS.detail = True


def read_procs(path):
    out = {}
    for line in open(path, encoding="utf-8"):
        name, _, val = line.strip().partition("\t")
        if val.startswith("sdk+0x"):
            out[name] = int(val[6:], 16)
    return out


BOUNDS = {}                      # function start -> end, from M1 (MPJ_work/analysis/sdk.json)


def insns(img, start, limit=400):
    """the whole function (M1 bounds), else linear until the first RET / B"""
    end = BOUNDS.get(start)
    if end:
        return list(CS.disasm(img[start:end], start))
    out = []
    for i in CS.disasm(img[start:start + limit * 4], start):
        out.append(i)
        if i.mnemonic in ("ret", "b", "br"):
            break
    return out


def reg(i, k):
    return i.reg_name(i.operands[k].reg) if len(i.operands) > k else None


def summarize(img, start, t, limit=400):
    """calls, ADRP targets and memory fields of one function"""
    calls, pages, fields, stores = [], [], [], []
    adrp = {}
    body = insns(img, start, limit)
    for i in body:
        m, ops = i.mnemonic, i.operands
        if m == "bl":
            calls.append(ops[0].imm)
        elif m == "b" and ops[0].type == arm64.ARM64_OP_IMM and not (start <= ops[0].imm < body[-1].address + 4):
            calls.append(ops[0].imm)                          # tail call
        elif m == "adrp":
            adrp[reg(i, 0)] = ops[1].imm
        elif m == "add" and len(ops) == 3 and ops[2].type == arm64.ARM64_OP_IMM and reg(i, 1) in adrp:
            pages.append(adrp[reg(i, 1)] + ops[2].imm)
        elif ops and ops[-1].type == arm64.ARM64_OP_MEM:
            mem = ops[-1].mem
            base = i.reg_name(mem.base) if mem.base else "?"
            if base in adrp and mem.disp:
                pages.append(adrp[base] + mem.disp)
            elif m.startswith("st"):
                stores.append((m, base, mem.disp))
            elif m.startswith("ld"):
                fields.append((m, base, mem.disp))
    return body, calls, pages, fields, stores


def where(m, a):
    for n, lo, size in m.segments:
        if lo <= a < lo + size:
            return n
    return "bss" if a < m.bss_end else "?"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dump", required=True)
    ap.add_argument("--procs", required=True)
    ap.add_argument("--fn")
    ap.add_argument("--analysis", help="<work>/analysis/sdk.json (default: this PC's work folder, mpj_paths.ini)")
    ap.add_argument("--depth", type=int, default=1)
    a = ap.parse_args()
    import json
    if not a.analysis:
        from tools import localpaths
        a.analysis = os.path.join(localpaths.work() or ".", "analysis", "sdk.json")
    for f in json.load(open(a.analysis))["functions"]:
        BOUNDS[f["start"]] = f["end"]
    m = module.load_nso(os.path.join(a.dump, "exefs", "sdk"), "sdk")
    img = relocated(m)
    t = seg(m, "text")
    procs = read_procs(a.procs)

    def show(name, off, depth=0):
        body, calls, pages, fields, stores = summarize(img, off, t)
        pad = "  " * depth
        print(f"{pad}{name} sdk+0x{off:x}: {len(body)} insns")
        if calls:
            print(f"{pad}  calls: " + ", ".join(f"0x{c:x}" for c in calls))
        if pages:
            print(f"{pad}  addresses: " + ", ".join(f"0x{p:x}({where(m, p)})" for p in pages))
        if stores:
            print(f"{pad}  stores: " + ", ".join(f"{s}[{b}+0x{d:x}]" for s, b, d in stores))
        if fields:
            print(f"{pad}  loads: " + ", ".join(f"{s}[{b}+0x{d:x}]" for s, b, d in fields[:40]))
        return calls

    if a.fn:
        off = procs.get(a.fn) if not a.fn.startswith("0x") else int(a.fn, 16)
        seen = set()

        def walk(name, o, d):
            if o in seen:
                return
            seen.add(o)
            for c in show(name, o, d):
                if d < a.depth:
                    walk(f"-> 0x{c:x}", c, d + 1)
        walk(a.fn, off, 0)
        return
    print("-- builder setters (field each stores)")
    for name in sorted(n for n in procs if n.startswith("nvnTextureBuilderSet")):
        _, _, _, _, stores = summarize(img, procs[name], t, 40)
        print(f"  {name[20:]:24s} " + ", ".join(f"{s} +0x{d:x}" for s, b, d in stores if b == "x0"))


if __name__ == "__main__":
    main()


def listing(dump, analysis, starts, out_path):
    """mnemonic listing (no instruction words) of the functions at starts, for reading in a local file only"""
    import json
    for f in json.load(open(analysis))["functions"]:
        BOUNDS[f["start"]] = f["end"]
    m = module.load_nso(os.path.join(dump, "exefs", "sdk"), "sdk")
    img = relocated(m)
    with open(out_path, "w") as o:
        for s in starts:
            o.write(f"== sdk+0x{s:x}\n")
            for i in insns(img, s):
                o.write(f"{i.address:8x}  {i.mnemonic} {i.op_str}\n")
