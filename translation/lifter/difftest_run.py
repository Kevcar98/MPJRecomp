"""[mpj] Run upstream difftest.py (Unicorn vs generated C) over the instruction shapes of all 142 modules.

    python -m translation.lifter difftest --dump ... --work ... [--resample]

Everything difftest writes (samples, generated C, test list, exe) contains game instruction words, so it all
lives in <work>/difftest/, never in the repo. Output lines keep the form (mnemonic + operand shape) and drop
the raw instruction word.
"""

import collections
import contextlib
import io
import json
import os
import re
import struct
import subprocess
import sys

from translation.loader import elf as elf_mod, layout, pipeline

from . import driver  # noqa: F401  (puts translation/lifter on sys.path for recomp / difftest)
import recomp  # noqa: E402
import difftest  # noqa: E402

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
INCLUDE = os.path.join(REPO, "system", "include")
HOST_C = os.path.join(os.path.dirname(os.path.abspath(__file__)), "difftest_host.c")
sys.path.insert(0, REPO)
from tools import localpaths  # noqa: E402
CLANG = localpaths.clang()          # MPJ_CLANG, else llvm-mingw in this PC's tools folder (mpj_paths.ini), else PATH


def sample(dump, out_dir):
    from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM
    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    exefs, nros, order, _ = pipeline.load_all(dump)
    words = set()
    for m in list(exefs.values()) + list(nros.values()):
        if m.name == "rtld":
            continue
        n = m.segments[0][2]
        words.update(w for (w,) in struct.iter_unpack("<I", m.image[:n]))
    shapes = collections.defaultdict(list)
    for w in sorted(words):
        ins = list(md.disasm(struct.pack("<I", w), difftest.CODE))
        if not ins:
            continue
        shape = re.sub(r"#-?(0x)?[0-9a-f.e+-]+", "#", ins[0].op_str)
        shape = re.sub(r"\b([vqdshbwx])\d+\b", r"\1", shape)
        key = ins[0].mnemonic + " " + shape
        if len(shapes[key]) < difftest.PER_SHAPE:
            shapes[key].append(w)
    with open(os.path.join(out_dir, "difftest_samples.json"), "w") as f:
        json.dump(shapes, f)
    return len(words), len(shapes), sum(len(v) for v in shapes.values())


def main(dump, work, resample=False):
    out_dir = os.path.join(os.path.abspath(work), "difftest")
    os.makedirs(out_dir, exist_ok=True)
    # difftest's Fn needs a configured recomp only for module-level lookups; any module will do
    exefs, nros, order, _ = pipeline.load_all(dump)
    bases = layout.assign(exefs, nros, order)
    recomp.configure(elf_mod.module_to_elf(exefs["main"]), bases["main"])
    if resample or not os.path.exists(os.path.join(out_dir, "difftest_samples.json")):
        n_words, n_shapes, n_samples = sample(dump, out_dir)
        print(f"sampled {n_shapes:,} shapes ({n_samples:,} words) from {n_words:,} distinct .text words")
    cwd = os.getcwd()
    os.chdir(out_dir)
    try:
        difftest.HOST_EXE = os.path.join(out_dir, "difftest.exe")
        difftest.cmd_gen()
        cmd = [CLANG, "-O0", "-w", "-fno-strict-aliasing", "-mcx16", "-I", INCLUDE,
               "difftest_gen.c", HOST_C, "-o", "difftest.exe"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print("compile failed:\n" + r.stderr[-4000:])
            return 1
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            difftest.cmd_check()
        for line in buf.getvalue().splitlines():
            print(re.sub(r"(e\.g\. #\d+) [0-9a-f]{8}$", r"\1", line))
    finally:
        os.chdir(cwd)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], sys.argv[2]))
