"""Edge-value differential tests for translation/lifter/ext.py forms: Unicorn vs the generated C.

Encodings are built here from their fields (no game code). Vector registers get edge lanes
(0, 1, -1, MIN, MAX, ...) and FP specials (NaN, +-0, inf, ties). Needs the dev venv
(unicorn) and llvm-mingw clang; skipped otherwise.

    python -m unittest tests.test_ext_edge -v
"""

import itertools
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(REPO, "translation", "lifter"))
sys.path.insert(0, REPO)
from tools import localpaths  # noqa: E402
CLANG = localpaths.clang()          # MPJ_CLANG, else llvm-mingw in this PC's tools folder (mpj_paths.ini), else PATH

try:
    import unicorn  # noqa: F401
    HAVE_UC = True
except ImportError:
    HAVE_UC = False

CODE = 0x10000


def f(**k):
    """Build a word from (value, lowbit) fields."""
    w = 0
    for v, lo in k.values():
        w |= v << lo
    return w


def three_same(u, size, opc, q=1, scalar=0, rd=0, rn=1, rm=2):
    base = 0x5E200400 if scalar else 0x0E200400
    return base | (q << 30) | (u << 29) | (size << 22) | (rm << 16) | (opc << 11) | (rn << 5) | rd


def three_diff(u, size, opc, q=0, rd=0, rn=1, rm=2):
    return 0x0E200000 | (q << 30) | (u << 29) | (size << 22) | (rm << 16) | (opc << 12) | (rn << 5) | rd


def two_misc(u, size, opc, q=1, scalar=0, rd=0, rn=1):
    base = 0x5E200800 if scalar else 0x0E200800
    return base | (q << 30) | (u << 29) | (size << 22) | (opc << 12) | (rn << 5) | rd


def by_elem(u, size, opc, idx, q=1, scalar=0, rd=0, rn=1, rm=2):
    base = 0x5F000000 if scalar else 0x0F000000
    if size == 1:
        h, l, m = (idx >> 2) & 1, (idx >> 1) & 1, idx & 1
        rmf = rm & 15
    else:
        h, l, m = (idx >> 1) & 1, idx & 1, (rm >> 4) & 1
        rmf = rm & 15
    return base | (q << 30) | (u << 29) | (size << 22) | (l << 21) | (m << 20) | (rmf << 16) | (opc << 12) | (h << 11) | (rn << 5) | rd


def shift_imm(u, es, sh, opc, q=1, scalar=0, rd=0, rn=1, right=True):
    immhb = ((16 << es) - sh) if right else ((8 << es) + sh)
    base = 0x5F000400 if scalar else 0x0F000400
    return base | (q << 30) | (u << 29) | (immhb << 16) | (opc << 11) | (rn << 5) | rd


def fp3(u, a, sz, opc, q=1, rd=0, rn=1, rm=2):
    return 0x0E200400 | (q << 30) | (u << 29) | (a << 23) | (sz << 22) | (rm << 16) | (opc << 11) | (rn << 5) | rd


def lanes(es, rng):
    bits = 8 << es
    mn, mx = 1 << (bits - 1), (1 << (bits - 1)) - 1
    m = (1 << bits) - 1
    edge = [0, 1, m, mn, mx, mn + 1, mx - 1, 2, m - 1, 1 << (bits - 2)]
    return edge, m


def vec_from(es, vals):
    n = 16 >> es
    vals = (list(vals) * n)[:n]
    return b"".join(v.to_bytes(1 << es, "little") for v in vals)


def int_states(es, rng, count=40):
    """Pairs of 128-bit register images built from edge lanes, permuted."""
    edge, m = lanes(es, rng)
    out = []
    n = 16 >> es
    for i in range(count):
        a = [edge[(i + k) % len(edge)] if rng.random() < 0.7 else rng.getrandbits(8 << es) for k in range(n)]
        b = [edge[(i * 3 + k * 5) % len(edge)] if rng.random() < 0.7 else rng.getrandbits(8 << es) for k in range(n)]
        out.append((vec_from(es, a), vec_from(es, b)))
    # all-INT_MIN against all-INT_MIN, and MIN against -1
    out.append((vec_from(es, [1 << ((8 << es) - 1)]), vec_from(es, [1 << ((8 << es) - 1)])))
    out.append((vec_from(es, [1 << ((8 << es) - 1)]), vec_from(es, [m])))
    return out


F32 = [0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0xbf000000, 0x3fc00000, 0x40200000, 0xc0200000,
       0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x7f800001, 0x00000001, 0x4f000000, 0xcf000000, 0x4effffff,
       0x5f800000, 0x3eaaaaab, 0x40490fdb]
F64 = [0x0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x3fe0000000000000, 0xbfe0000000000000,
       0x3ff8000000000000, 0x4004000000000000, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000,
       0xfff8000000000000, 0x7ff0000000000001, 0x0000000000000001, 0x43e0000000000000, 0xc3e0000000000000, 0x41dfffffffc00000]


def fp_states(dbl, rng, count=30):
    pool = F64 if dbl else F32
    es = 3 if dbl else 2
    out = []
    for i in range(count):
        a = [pool[(i + k) % len(pool)] for k in range(16 >> es)]
        b = [pool[(i * 7 + k * 3) % len(pool)] for k in range(16 >> es)]
        out.append((vec_from(es, a), vec_from(es, b)))
    return out


def cases():
    rng = random.Random(1234)
    out = []   # (name, word, [ (v0, v1, v2) ... ])

    def add(name, w, states):
        for a, b in states:
            out.append((name, w, (vec_from(0, [rng.getrandbits(8) for _ in range(16)]), a, b)))

    i3 = {"shadd": (0, 0x00), "uhadd": (1, 0x00), "srhadd": (0, 0x02), "urhadd": (1, 0x02), "shsub": (0, 0x04),
          "uhsub": (1, 0x04), "sqadd": (0, 0x01), "uqadd": (1, 0x01), "sqsub": (0, 0x05), "uqsub": (1, 0x05),
          "sqshl": (0, 0x09), "uqshl": (1, 0x09), "srshl": (0, 0x0a), "urshl": (1, 0x0a), "sqrshl": (0, 0x0b),
          "uqrshl": (1, 0x0b), "sabd": (0, 0x0e), "uabd": (1, 0x0e), "saba": (0, 0x0f), "uaba": (1, 0x0f),
          "mla": (0, 0x12), "mls": (1, 0x12), "sqdmulh": (0, 0x16), "sqrdmulh": (1, 0x16)}
    for name, (u, opc) in i3.items():
        for size in range(4):
            if size == 3 and name in ("shadd", "uhadd", "srhadd", "urhadd", "shsub", "uhsub", "sabd", "uabd", "saba",
                                      "uaba", "mla", "mls", "sqdmulh", "sqrdmulh"):
                continue
            if name in ("sqdmulh", "sqrdmulh") and size not in (1, 2):
                continue
            add(f"{name}.{size}", three_same(u, size, opc), int_states(size, rng, 12))
            if name in ("sqadd", "uqadd", "sqsub", "uqsub", "sqshl", "uqshl", "sqrshl", "uqrshl", "sqdmulh", "sqrdmulh") or \
                    (name in ("srshl", "urshl") and size == 3):
                add(f"{name}.scalar{size}", three_same(u, size, opc, scalar=1), int_states(size, rng, 6))
    for name, opc in (("addl", 0), ("addw", 1), ("subl", 2), ("subw", 3), ("abal", 5), ("abdl", 7), ("mlal", 8),
                      ("mlsl", 10), ("mull", 12)):
        for u in (0, 1):
            for size in range(3):
                for q in (0, 1):
                    add(f"{'su'[u]}{name}{'2' if q else ''}.{size}", three_diff(u, size, opc, q), int_states(size, rng, 4))
    for size in (0, 3):
        for q in (0, 1):
            add(f"pmull{'2' if q else ''}.{size}", three_diff(0, size, 0xE, q), int_states(0, rng, 4))
    for name, (u, opc) in {"mla": (1, 0x0), "mls": (1, 0x4), "mul": (0, 0x8), "sqdmulh": (0, 0xC), "sqrdmulh": (0, 0xD)}.items():
        for size in (1, 2):
            for idx in (0, (4 if size == 1 else 2) - 1, (8 if size == 1 else 4) - 1):
                add(f"{name}.elem{size}[{idx}]", by_elem(u, size, opc, idx), int_states(size, rng, 6))
                if opc >= 0xC:
                    add(f"{name}.scalar.elem{size}[{idx}]", by_elem(u, size, opc, idx, scalar=1), int_states(size, rng, 4))
    for name, opc in (("mlal", 0x2), ("mlsl", 0x6), ("mull", 0xA)):
        for u in (0, 1):
            for size in (1, 2):
                for q in (0, 1):
                    add(f"{'su'[u]}{name}{'2' if q else ''}.elem{size}", by_elem(u, size, opc, 1, q=q), int_states(size, rng, 4))
    for size in range(3):
        for u in (0, 1):
            for q in (0, 1):
                add(f"{'su'[u]}qxtn{'2' if q else ''}.{size}", two_misc(u, size, 0x14, q), int_states(size + 1, rng, 6))
            add(f"{'su'[u]}qxtn.scalar{size}", two_misc(u, size, 0x14, scalar=1), int_states(size + 1, rng, 4))
        add(f"sqxtun.{size}", two_misc(1, size, 0x12), int_states(size + 1, rng, 6))
        add(f"clz.{size}", two_misc(1, size, 0x04), int_states(size, rng, 6))
        add(f"shll.{size}", two_misc(1, size, 0x13, 0), int_states(size, rng, 3))
    for size in range(4):
        for u in (0, 1):
            add(f"{'sqabs' if not u else 'sqneg'}.{size}", two_misc(u, size, 0x07), int_states(size, rng, 6))
    for size in (0, 1):
        add(f"rev32.{size}", two_misc(1, size, 0x00), int_states(size, rng, 2))
    add("rev16", two_misc(0, 0, 0x01), int_states(0, rng, 2))
    for es in range(3):
        for (name, u, opc) in (("sqshrn", 0, 0x12), ("sqrshrn", 0, 0x13), ("uqshrn", 1, 0x12), ("uqrshrn", 1, 0x13),
                               ("sqshrun", 1, 0x10), ("sqrshrun", 1, 0x11)):
            for sh in (1, (8 << es) // 2, 8 << es):
                add(f"{name}.{es}>>{sh}", shift_imm(u, es, sh, opc), int_states(es + 1, rng, 4))
    for dbl in (0, 1):
        es = 3 if dbl else 2
        for u in (0, 1):
            for fb in (1, 16, 8 << es):
                add(f"{'fcvtz' + 'su'[u]}.fix{es}#{fb}", shift_imm(u, es, fb, 0x1f), fp_states(dbl, rng, 8))
                add(f"{'su'[u]}cvtf.fix{es}#{fb}", shift_imm(u, es, fb, 0x1c), int_states(es, rng, 6))
        for name, (u, a, opc) in {"frintn": (0, 0, 0x18), "frintm": (0, 0, 0x19), "frintp": (0, 1, 0x18),
                                  "frintz": (0, 1, 0x19), "frinta": (1, 0, 0x18), "frintx": (1, 0, 0x19)}.items():
            add(f"{name}.{es}", two_misc(u, (a << 1) | dbl, opc), fp_states(dbl, rng, 10))
        for name, (a, opc) in {"fmaxp": (0, 0x1e), "fminp": (1, 0x1e), "fmaxnmp": (0, 0x18), "fminnmp": (1, 0x18)}.items():
            add(f"{name}.{es}", fp3(1, a, dbl, opc), fp_states(dbl, rng, 10))
        for name, (a, opc) in {"fcvtns": (0, 0x1a), "fcvtps": (1, 0x1a), "fcvtms": (0, 0x1b), "fcvtas": (0, 0x1c)}.items():
            for u in (0, 1):
                add(f"{name[:-1] + 'su'[u]}.{es}", two_misc(u, (a << 1) | dbl, opc), fp_states(dbl, rng, 8))
    for name, w in (("aese", 0x4E284820), ("aesd", 0x4E285820), ("aesmc", 0x4E286820), ("aesimc", 0x4E287820),
                    ("sha1h", 0x5E280820), ("sha1su1", 0x5E281820), ("sha256su0", 0x5E282820)):
        add(name, w, int_states(0, rng, 6))
    for name, opc in (("sha1c", 0), ("sha1p", 1), ("sha1m", 2), ("sha1su0", 3), ("sha256h", 4), ("sha256h2", 5), ("sha256su1", 6)):
        add(name, 0x5E000000 | (2 << 16) | (opc << 12) | (1 << 5), int_states(2, rng, 6))
    return out


def run_unicorn(word, regs):
    from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
    from unicorn import arm64_const as A
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.mem_map(CODE, 0x1000)
    uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)
    uc.mem_write(CODE, struct.pack("<I", word))
    vr = [getattr(A, "UC_ARM64_REG_V%d" % i) for i in range(32)]
    for i in range(32):
        uc.reg_write(vr[i], 0)
    for i, b in enumerate(regs):
        uc.reg_write(vr[i], int.from_bytes(b, "little"))
    uc.emu_start(CODE, CODE + 4, count=1)
    return [uc.reg_read(vr[i]).to_bytes(16, "little") for i in range(4)]


@unittest.skipUnless(HAVE_UC and os.path.exists(CLANG), "needs unicorn (dev venv) and llvm-mingw clang")
class ExtEdgeTests(unittest.TestCase):
    def test_edge_values(self):
        import recomp
        env = recomp.Env()
        env.imports = set()
        fn = recomp.Fn(CODE, CODE + 4, env)
        cs = cases()
        stmts = {}
        for name, w, _ in cs:
            if w not in stmts:
                stmts[w] = fn.lift(w, CODE)
        src = ['#include "runtime.h"', "#include <stdio.h>",
               "void guest_trap(const char *w, uint64_t a) { (void)w; (void)a; }",
               "void guest_unimpl(uint64_t p, uint32_t i, const char *w) { (void)p; (void)i; (void)w; }",
               "void guest_svc(Ctx *c, uint32_t n) { (void)c; (void)n; }",
               "void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int b) {}",
               "uint64_t host_cntpct(void) { return 0; }"]
        widx = {w: i for i, w in enumerate(stmts)}
        for w, i in widx.items():
            src.append("static void t_%d(Ctx *c) { %s }" % (i, stmts[w]))
        src.append("static void (*const T[])(Ctx *) = {%s};" % ", ".join("t_%d" % i for i in range(len(widx))))
        src.append("static const int which[] = {%s};" % ", ".join(str(widx[w]) for _, w, _ in cs))
        data = b"".join(b"".join(r) for _, _, r in cs)
        src.append("static const unsigned char init[] = {%s};" % ",".join(str(x) for x in data))
        src.append("""int main(void) {
  for (int k = 0; k < %d; k++) {
    Ctx c; memset(&c, 0, sizeof c);
    memcpy(&c.v[0], init + k * 48, 48);
    T[which[k]](&c);
    for (int r = 0; r < 4; r++) for (int b = 0; b < 16; b++) printf("%%02x", c.v[r].b[b]);
    printf("\\n");
  }
  return 0;
}""" % len(cs))
        with tempfile.TemporaryDirectory() as td:
            cfile, exe = os.path.join(td, "edge.c"), os.path.join(td, "edge.exe")
            open(cfile, "w").write("\n".join(src))
            r = subprocess.run([CLANG, "-O1", "-w", "-fno-strict-aliasing", "-mcx16", "-I",
                                os.path.join(REPO, "system", "include"), cfile, "-o", exe],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            lines = subprocess.run([exe], capture_output=True, text=True).stdout.split()
        bad = {}
        for (name, w, regs), line in itertools.zip_longest(cs, lines):
            ref = b"".join(run_unicorn(w, regs)).hex()
            if line != ref:
                bad.setdefault(name, 0)
                bad[name] += 1
        print(f"\nedge cases: {len(cs)}, forms: {len(set(n for n, _, _ in cs))}, mismatching forms: {len(bad)}")
        for n, k in sorted(bad.items()):
            print(f"  {n}: {k}")
        self.assertEqual(bad, {})


if __name__ == "__main__":
    unittest.main()
