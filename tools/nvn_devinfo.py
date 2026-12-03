"""Generate nvn_devinfo.h (nvnDeviceGetInteger answers) from the player's own sdk, as Witch Time's `wtbuild tables` does.
The reference for graphics/compat/nvn_devinfo.c, which makes the same table at start (mpjgfx.dll no longer compiles
this header in; compare its run/nvn_devinfo.txt with the output here).

  python -m tools.nvn_devinfo --dump <dump> --procs <work>/run/nvn_procs.txt \
         --out <work>/gfxgen/nvn_devinfo.h

nvnDeviceGetInteger (address from nvn_procs.txt, written at start-up by graphics/compat/nvn_sdk_mpj.c) calls the
SDK's device-info function, a switch over pname through a byte jump table. Each case is followed from its target:
a constant ends up in w0 before the function returns -> that constant; a case that reads the device or calls
anything -> -1 (graphics/wt/nvn_stub.c then uses its own documented answer). Output goes to the work folder
(generated from game code: never committed). Prints a summary only.
"""
import argparse
import os
import struct
import sys

import capstone
from capstone import arm64

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from translation.loader import module  # noqa: E402
from tools.nvn_sdk_locate import relocated  # noqa: E402
from tools.nvn_sdk_check import read_procs  # noqa: E402

CS = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
CS.detail = True


def one(img, pc):
    return next(CS.disasm(img[pc:pc + 4], pc))



def helper_values(img, helper):
    """The device-info function first calls a helper(pname, &out) with a second switch of constants (pname - first,
    byte jump table, a default before the branch); cases that read `out` back (ldur w0, [x29, #-4]) answer its value.
    Returns {pname: value} for the pnames it answers."""
    first = count = table = base = default = page = None
    pc = helper
    while pc < helper + 0x60:
        i = one(img, pc)
        if i.mnemonic == "sub" and len(i.operands) == 3 and i.operands[2].type == arm64.ARM64_OP_IMM and first is None:
            first = i.operands[2].imm
        elif i.mnemonic == "cmp" and i.operands[1].type == arm64.ARM64_OP_IMM and count is None:
            count = i.operands[1].imm + 1
        elif i.mnemonic == "adrp":
            page = i.operands[1].imm
        elif i.mnemonic == "add" and len(i.operands) == 3 and i.operands[2].type == arm64.ARM64_OP_IMM and page is not None and table is None:
            table = page + i.operands[2].imm
        elif i.mnemonic == "adr":
            base = i.operands[1].imm
        elif i.mnemonic == "mov" and i.operands[1].type == arm64.ARM64_OP_IMM and i.reg_name(i.operands[0].reg) == "w8":
            default = i.operands[1].imm
        elif i.mnemonic == "br":
            break
        pc += 4
    out = {}
    if None in (first, count, table, base, default):
        return out
    for k in range(count):
        t = base + 4 * img[table + k]
        v, pc = default, t
        for _ in range(16):
            i = one(img, pc)
            if i.mnemonic in ("mov", "movz") and i.reg_name(i.operands[0].reg) == "w8" and i.operands[1].type == arm64.ARM64_OP_IMM:
                v = i.operands[1].imm & 0xFFFFFFFF
            elif i.mnemonic == "b":
                pc = i.operands[0].imm
                continue
            elif i.mnemonic == "str" or i.mnemonic == "ret":
                break
            pc += 4
        out[first + k] = v
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dump", required=True)
    ap.add_argument("--procs", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    m = module.load_nso(os.path.join(a.dump, "exefs", "sdk"), "sdk")
    img = relocated(m)
    gi = read_procs(a.procs)["nvnDeviceGetInteger"]

    # nvnDeviceGetInteger -> first BL = the device-info function
    inner = None
    for pc in range(gi, gi + 0x40, 4):
        i = one(img, pc)
        if i.mnemonic == "bl":
            inner = i.operands[0].imm
            break
    # find the switch: cmp w, #N; b.hi default; adrp/add table; adr base; ldrb; add; mov w0, #default; br
    count = table = base = default = page = None
    pc = inner
    while pc < inner + 0x80:
        i = one(img, pc)
        if i.mnemonic == "cmp" and i.operands[1].type == arm64.ARM64_OP_IMM and count is None:
            count = i.operands[1].imm + 1
        elif i.mnemonic == "adrp":
            page = i.operands[1].imm
        elif i.mnemonic == "add" and len(i.operands) == 3 and i.operands[2].type == arm64.ARM64_OP_IMM and table is None                 and page is not None:
            table = page + i.operands[2].imm
        elif i.mnemonic == "adr":
            base = i.operands[1].imm
        elif i.mnemonic == "mov" and i.reg_name(i.operands[0].reg) == "w0" and i.operands[1].type == arm64.ARM64_OP_IMM:
            default = i.operands[1].imm
        elif i.mnemonic == "br":
            break
        pc += 4
    if None in (count, table, base, default):
        sys.exit("nvn_devinfo: the switch in the device-info function was not recognised")

    # the helper the device-info function calls first (its answer is read back from the stack)
    hvals = {}
    for pc in range(inner, inner + 0x40, 4):
        i = one(img, pc)
        if i.mnemonic == "bl":
            hvals = helper_values(img, i.operands[0].imm)
            break
    values = []
    for p in range(count):
        t = base + 4 * img[table + p]
        first = one(img, t)
        if first.mnemonic == "ldur" and "[x29, #-4]" in first.op_str and first.reg_name(first.operands[0].reg) == "w0":
            values.append(hvals.get(p, 0))      # the helper's answer (0 when it does not know the pname: the local starts 0)
            continue
        w0, known, pc = default, True, t
        for _ in range(64):
            i = one(img, pc)
            mn = i.mnemonic
            dst = i.reg_name(i.operands[0].reg) if i.operands and i.operands[0].type == arm64.ARM64_OP_REG else ""
            if mn in ("mov", "movz") and dst == "w0" and i.operands[1].type == arm64.ARM64_OP_IMM:
                w0 = i.operands[1].imm & 0xFFFFFFFF
            elif mn == "mov" and dst == "w0" and i.operands[1].type == arm64.ARM64_OP_REG and i.reg_name(i.operands[1].reg) == "wzr":
                w0 = 0                                                    # mov w0, wzr: the constant 0
            elif mn == "movk" and dst == "w0":
                sh = i.operands[1].shift.value if i.operands[1].shift.type else 0
                w0 = (w0 & ~(0xFFFF << sh) | (i.operands[1].imm << sh)) & 0xFFFFFFFF
            elif mn == "ret":
                break
            elif mn == "b":
                pc = i.operands[0].imm
                continue
            elif dst == "w0" or dst == "x0" or mn in ("bl", "blr", "br") or mn.startswith("b.") or mn.startswith("cb") \
                    or mn.startswith("tb"):
                known = False
                break
            pc += 4
        values.append(w0 if known and w0 < 0x80000000 else -1)

    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", newline="\n") as f:
        f.write("/* Generated by tools/nvn_devinfo.py from the player's sdk (nvnDeviceGetInteger's switch). Never committed.\n"
                " * -1 = the sdk reads its live device object for this pname (graphics/wt/nvn_stub.c answers). */\n")
        f.write(f"#define NVN_DEVINFO_SDK_COUNT {count}\n")
        f.write("static const int nvn_devinfo_sdk[%d] = {\n" % count)
        for k in range(0, count, 8):
            f.write("    " + ", ".join(f"{v}" for v in values[k:k + 8]) + ",\n")
        f.write("};\n")
    fixed = sum(v >= 0 for v in values)
    print(f"nvn_devinfo: {count} pnames, {fixed} fixed answers, {count - fixed} read the device -> {a.out}")
    for p in (0, 1, 0x3a, 0x3b, 0x3d):
        if p < count:
            print(f"  pname 0x{p:x}: {values[p]}")


if __name__ == "__main__":
    main()
