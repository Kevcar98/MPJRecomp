"""Drive the upstream lifter (recomp.py) with our loader modules, fixed guest
bases and the M1 function list.

    python -m translation.lifter census --dump <dump> --work <work> [--only NAME ...]

census: lift every function of every module in memory (no C written) and
report unimplemented instruction forms, direct-call targets that are not a
known function, and timings. Prints counts, module names, offsets and
instruction mnemonics only - never instruction words or operands.
"""

import bisect
import collections
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:          # recomp.py / recomp_eh.py import each other as top-level modules
    sys.path.insert(0, HERE)

import recomp  # noqa: E402  (upstream lifter, GPL-3.0)

from translation.loader import elf as elf_mod, module as module_mod  # noqa: E402
from translation.lifter import hlekeys  # noqa: E402


class Env(recomp.Env):
    """Upstream Env with our function list instead of compute_starts()."""

    def __init__(self, starts, ends):
        super().__init__()
        self.full = True
        self.imports = set()
        self.starts = starts
        self.ends = ends

    def extent(self, entry):
        e = self.ends.get(entry)
        return e if e is not None else super().extent(entry)

    def call(self, target):
        # [mpj] direct calls / tail calls to an overridden SDK function go to its host handler (hle.c)
        if target in self.mpj_overrides:
            return '{ extern void mpj_override(Ctx *, uint64_t); mpj_override(c, 0x%xULL); }' % target
        return super().call(target)

    mpj_overrides = frozenset()


OVERRIDES_FILE = os.path.join(os.path.dirname(HERE), "..", "system", "hle", "overrides.txt")


KEYS_FILE = os.path.join(os.path.dirname(HERE), "..", "system", "hle", "lookups.txt")


def override_entries():
    """(module or None, entry) for each line of system/hle/overrides.txt; entry: a name, "<module>+0x<off>", or a key
    (translation/lifter/hlekeys.py)."""
    out = []
    with open(OVERRIDES_FILE, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            only = None
            if line.startswith("@"):
                only, _, line = line[1:].partition(" ")
                line = line.strip()
            out.append((only, line))
    return out


def load_overrides(m, base, module=None, work=None):
    """Guest addresses, in module m (at base), of the functions listed in system/hle/overrides.txt.
    [mpj] A line "@<module> <name>" applies to that module only: the game's own functions that a runtime-loaded module
    also defines (an inline copy, e.g. a menu module's copies of the engine's network getters) stay the module's own
    there; the runtime binds an override by name to the first definition (main), so a module copy would have no handler.
    The game's own functions are listed by key (h: / f:, hlekeys.py), resolved here in the player's copy."""
    names, addrs = set(), set()
    resolver = None
    for only, line in override_entries():
        if only is not None and module is not None and only != module:
            continue
        if line[:2] in ("h:", "f:"):
            if line.startswith("f:") and module != "main":
                continue                                 # f: keys are functions of main
            if resolver is None:
                resolver = hlekeys.Resolver(m, work)
            if line.startswith("h:"):
                n = resolver.name_of(line)
                if n:
                    names.add(n)
            else:
                addrs.add(base + resolver.resolve(line)[0])
            continue
        if "+0x" in line:                                # [mpj] "<module>+0x<off>": an unnamed function, by address
            mod, _, off = line.partition("+0x")
            if module is not None and mod == module:
                addrs.add(base + int(off, 16))
            continue
        names.add(line)
    return frozenset({base + s.value for s in m.symbols
                      if s.name in names and s.defined and (s.info & 0xF) == 2} | addrs)


def write_hle_keys(dump, work):
    """<work>/gen/hle_keys.txt: every key of overrides.txt and system/hle/lookups.txt resolved in the player's main
    ("key <tab> main+0x<off> <tab> name", name "-" when there is none). Read by mpj.exe (hle.c). Generated on the
    player's PC from their own copy; never committed. A key that does not resolve stops the build."""
    keys = {line for _, line in override_entries() if line[:2] in ("h:", "f:", "d:")}
    with open(KEYS_FILE, encoding="utf-8") as f:
        for line in f:
            keys |= hlekeys.keys_in(line.split("#", 1)[0])
    m = module_mod.load_nso(os.path.join(dump, "exefs", "main"), "main")
    r = hlekeys.Resolver(m, work)
    rows, bad = [], []
    for k in sorted(keys):
        try:
            off, name = r.resolve(k)
        except hlekeys.KeyError_ as e:
            bad.append(str(e))
            continue
        if off is None and k.startswith("h:"):
            rows.append("%s\t-\t-" % k)                  # a name main does not define (a module's own): bound by name later
            continue
        rows.append("%s\tmain+0x%x\t%s" % (k, off, name or "-"))
    if bad:
        raise SystemExit("keys that do not resolve in this copy of the game:\n  " + "\n  ".join(bad))
    with open(os.path.join(work, "gen", "hle_keys.txt"), "w", encoding="utf-8") as f:
        f.write("# generated by translation.lifter emit from the player's own copy; never commit\n")
        f.write("\n".join(rows) + "\n")
    return len(rows)


def load_functions(work, name, base):
    with open(os.path.join(work, "analysis", name + ".json")) as f:
        d = json.load(f)
    starts, ends = set(), {}
    for fn in d["functions"]:
        a = base + fn["start"]
        starts.add(a)
        ends[a] = base + fn["end"]
        for s in fn["secondary"]:
            starts.add(base + s)
            ends[base + s] = base + fn["end"]
    return sorted(starts), ends


def configure(kind, path, name, base):
    m = module_mod.load_nso(path, name) if kind == "nso" else module_mod.load_nro(path, name)
    recomp.configure(elf_mod.module_to_elf(m), base)
    return m


def census_job(args):
    kind, path, name, base, work = args
    t0 = time.time()
    configure(kind, path, name, base)
    starts, ends = load_functions(work, name, base)
    env = Env(starts, ends)
    known = set(starts)
    reasons = collections.Counter()
    forms = collections.Counter()
    examples = {}
    insns = 0
    for a in starts:
        env.wanted = collections.OrderedDict()
        if ends.get(a) == a:
            # zero-length FDE (empty function): upstream lift_function cannot take an empty body
            reasons["zero-length function (handled by driver)"] += 1
            examples.setdefault("zero-length function (handled by driver)", (a - base, None))
            continue
        body, n, bad = recomp.lift_function(env, a)
        insns += n
        for pc, w, why in bad:
            reasons[why] += 1
            examples.setdefault(why, (pc - base, w))
            forms[(why, mnemonic(w))] += 1
        for t in env.wanted:
            if t not in known:
                i = bisect.bisect_right(starts, t) - 1
                inside = i >= 0 and t < ends[starts[i]]
                why = ("fallthrough off function end" if t == ends.get(a) else
                       "call into middle of a function" if inside else "call/fallthrough to non-function address")
                reasons[why] += 1
                examples.setdefault(why, (t - base, None))
    examples["_forms"] = {f"{k[0]}|{k[1]}": v for k, v in forms.items()}
    return name, len(starts), insns, dict(reasons), examples, round(time.time() - t0, 1)


_md = None


def mnemonic(word):
    """Capstone mnemonic only (no operands), or '?'. Capstone is optional (dev venv)."""
    if word is None:
        return "-"
    try:
        import capstone
    except ImportError:
        return "?"
    global _md
    if _md is None:
        _md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    for ins in _md.disasm(word.to_bytes(4, "little"), 0):
        return ins.mnemonic
    return "(invalid)"
