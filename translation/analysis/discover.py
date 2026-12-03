"""Function discovery for one module (base 0).

Seeds follow B2recomp's compute_starts (BL targets, code pointers in
relocations, ADRP+ADD/ADR, exported functions) and Witch Time's additions
(.eh_frame FDE starts, jump-table bases excluded). Both GPL-3.0; design
followed, code written here. See NOTES.md > M1 design.
"""

import bisect
import collections
import struct
from array import array

from . import decode, ehframe

# seed source flags
FDE, BL, TAIL, RELOC, ADR, EXPORT, ENTRY = 1, 2, 4, 8, 16, 32, 64
FLAG_NAMES = {FDE: "fde", BL: "bl", TAIL: "tail", RELOC: "reloc", ADR: "adr",
              EXPORT: "export", ENTRY: "entry"}

ADRP_WINDOW = 8     # ADRP ... ADD pairing distance (B2recomp)
JT_WINDOW = 24      # jump-table base -> BR distance (Witch Time)

STT_FUNC = 2
NOP = 0xD503201F
PLT0_FIRST = 0xA9BF7BF0   # stp x16, x30, [sp, #-16]!


def flag_str(f):
    return "+".join(n for b, n in FLAG_NAMES.items() if f & b)


def header_ranges(m, text_size):
    """Byte ranges inside .text that are not instructions. Word 0 is code
    only when it is a branch (NSO entry); otherwise it is header too (NRO)."""
    w0 = struct.unpack_from("<I", m.image, 0)[0]
    first = 4 if decode.b_target(w0, 0) is not None else 0
    r = [(first, 8)] if m.kind == "nso" else [(first, 0x80)]
    if m.mod0 < text_size:
        r.append((m.mod0, m.mod0 + 0x1C))
    return r


def analyze(m):
    """Return a dict: functions, secondary entries, stats, gaps."""
    text_size = m.segments[0][2]
    img = m.image
    words = array("I")
    words.frombytes(img[:text_size])
    n_words = len(words)
    hdr_ranges = header_ranges(m, text_size)

    def in_header(a):
        return any(lo <= a < hi for lo, hi in hdr_ranges)

    def in_text(a):
        return 0 <= a < text_size and not a & 3 and not in_header(a)

    stats = collections.Counter()
    seeds = collections.defaultdict(int)

    # ---- 1. FDEs
    fdes = []
    if m.eh_frame_hdr[1] > m.eh_frame_hdr[0]:
        fdes = ehframe.parse_eh_frame_hdr(img, m.eh_frame_hdr[0])
    fdes.sort(key=lambda f: f.start)
    fde_starts = [f.start for f in fdes]
    fde_ends = [f.start + f.length for f in fdes]
    for i, f in enumerate(fdes):
        if not in_text(f.start):
            stats["fde_outside_text"] += 1
            continue
        seeds[f.start] |= FDE
        if i and f.start < fde_ends[i - 1]:
            stats["fde_overlaps"] += 1
        if f.lsda:
            stats["fde_with_lsda"] += 1
            try:
                f.landing_pads = ehframe.landing_pads(img, f.lsda, f.start)
            except (ehframe.EhError, IndexError, struct.error):
                stats["lsda_parse_errors"] += 1
            stats["landing_pads"] += len(f.landing_pads)

    def fde_of(a):
        i = bisect.bisect_right(fde_starts, a) - 1
        if i >= 0 and a < fde_ends[i]:
            return i
        return None

    # ---- 2. one pass over .text
    page = {}
    adr_cands = []          # (target, index of defining insn, reg)
    br_sites, blr_sites = [], []
    tails = []
    for i in range(n_words):
        w = words[i]
        pc = i * 4
        top = w & 0xFC000000
        if top == 0x94000000:
            t = decode.bl_target(w, pc)
            if in_text(t):
                seeds[t] |= BL
            else:
                stats["bl_outside_text"] += 1
            continue
        if top == 0x14000000:
            tails.append((pc, decode.b_target(w, pc)))
            continue
        x = decode.adrp(w, pc)
        if x:
            page[x[0]] = (i, x[1])
            continue
        x = decode.add_imm64(w)
        if x:
            d, n, imm = x
            hit = page.get(n)
            if hit and i - hit[0] <= ADRP_WINDOW:
                t = hit[1] + imm
                if in_text(t):
                    adr_cands.append((t, i, d))
            continue
        x = decode.adr(w, pc)
        if x:
            if in_text(x[1]):
                adr_cands.append((x[1], i, x[0]))
            continue
        r = decode.is_br(w)
        if r is not None:
            br_sites.append((pc, r))
            continue
        r = decode.is_blr(w)
        if r is not None:
            blr_sites.append(pc)

    # tail calls: B leaving its FDE
    for pc, t in tails:
        fi = fde_of(pc)
        if fi is None or not in_text(t):
            continue
        if not (fde_starts[fi] <= t < fde_ends[fi]):
            seeds[t] |= TAIL

    # ADR/ADRP+ADD candidates, minus jump-table bases
    def is_jt_base(i_def, reg):
        regs = {reg}
        for k in range(i_def + 1, min(i_def + 1 + JT_WINDOW, n_words)):
            w = words[k]
            x = decode.add_ext64(w) or decode.add_shifted64(w)
            if x and (x[1] in regs or x[2] in regs):
                regs.add(x[0])
                continue
            r = decode.is_br(w)
            if r is not None:
                return r in regs
        return False

    for t, i_def, reg in adr_cands:
        if is_jt_base(i_def, reg):
            stats["adr_jump_table_bases"] += 1
        else:
            seeds[t] |= ADR

    # ---- 3. relocations and symbols
    def reloc_seed(v):
        if in_text(v):
            seeds[v] |= RELOC
            stats["reloc_code_pointers"] += 1
    for where in m.relr:
        reloc_seed(struct.unpack_from("<Q", img, where)[0])
    for r in m.rela + m.jmprel:
        if r.type == 1027:   # RELATIVE
            reloc_seed(r.addend)
        elif r.type in (257, 1025, 1026) and r.sym:
            s = m.symbols[r.sym]
            if s.defined and (s.info & 0xF) == STT_FUNC:
                reloc_seed(s.value + r.addend)
    for s in m.symbols[1:]:
        if s.defined and (s.info & 0xF) == STT_FUNC and in_text(s.value):
            seeds[s.value] |= EXPORT
    for tag in (12, 13):     # DT_INIT, DT_FINI
        if tag in m.dyn and in_text(m.dyn[tag]):
            seeds[m.dyn[tag]] |= ENTRY
    if decode.b_target(words[0], 0) is not None:
        seeds[0] |= ENTRY

    # ---- 4. functions: every FDE, plus seeds outside all FDEs
    secondary = collections.defaultdict(list)   # fde index -> [(addr, flags)]
    loose = []
    for a in sorted(seeds):
        f = seeds[a]
        fi = fde_of(a)
        if fi is not None and fde_starts[fi] != a:
            secondary[fi].append((a, f))
            for b, n in FLAG_NAMES.items():
                if f & b:
                    stats[f"mid_fde_{n}"] += 1
        elif fi is None:
            loose.append(a)
    for a in seeds:
        if seeds[a] == FDE:
            stats["fde_only"] += 1

    all_starts = sorted(set(fde_starts) | set(loose))
    functions = []
    for i, f in enumerate(fdes):
        if not in_text(f.start):
            continue
        functions.append({"start": f.start, "end": f.start + f.length, "flags": seeds[f.start],
                          "fde": True, "lsda": bool(f.lsda), "pads": list(f.landing_pads),
                          "secondary": [a for a, _ in secondary.get(i, [])]})
    for a in loose:
        # extent: up to the next known start, or the first padding/trap word
        nxt = all_starts[bisect.bisect_right(all_starts, a)] if a < all_starts[-1] else text_size
        e = a
        if decode.is_udf(words[a // 4]):
            e = a + 4            # a deliberate trap "function" (e.g. vtable slot -> udf)
            stats["trap_functions"] += 1
        while e < nxt and e < text_size:
            w = words[e // 4]
            if w == 0 or decode.is_udf(w) or in_header(e):
                break
            e += 4
        functions.append({"start": a, "end": e, "flags": seeds[a], "fde": False,
                          "lsda": False, "pads": [], "secondary": []})
    functions.sort(key=lambda f: f["start"])
    starts = [f["start"] for f in functions]
    start_set = set(starts)

    # ---- 4b. direct B/BL targets inside another function's extent (not at its start) become secondary
    # entries of that function. Seen only in code without FDEs, whose extents are guesses.
    for f in functions:
        for k in range(f["start"] // 4, f["end"] // 4):
            w = words[k]
            t = decode.bl_target(w, k * 4)
            if t is None:
                t = decode.b_target(w, k * 4)
                if t is None or f["start"] <= t < f["end"]:
                    continue
            if t in start_set or not in_text(t):
                continue
            i = bisect.bisect_right(starts, t) - 1
            if i >= 0 and t < functions[i]["end"] and t not in functions[i]["secondary"]:
                functions[i]["secondary"].append(t)
                stats["mid_function_branch_targets"] += 1

    # ---- 5. indirect-branch stats per function

    def func_of(pc):
        i = bisect.bisect_right(starts, pc) - 1
        if i >= 0 and pc < functions[i]["end"]:
            return functions[i]
        return None

    for pc, reg in br_sites:
        f = func_of(pc)
        jt = any((decode.add_ext64(words[k]) or decode.add_shifted64(words[k]) or (None,))[0] == reg
                 for k in range(max(0, pc // 4 - 12), pc // 4))
        stats["br_jump_table_pattern" if jt else "br_other"] += 1
        if f is None:
            stats["br_outside_functions"] += 1
        else:
            f["br"] = f.get("br", 0) + 1
    for pc in blr_sites:
        f = func_of(pc)
        stats["blr"] += 1
        if f is not None:
            f["blr"] = f.get("blr", 0) + 1

    # ---- 6. coverage and gaps
    # PLT0 (lazy-binding resolver stub): every unbound JUMP_SLOT holds its
    # address in the file. We bind eagerly, so it never runs; just name it.
    plt0 = None
    if m.jmprel:
        vals = collections.Counter(struct.unpack_from("<Q", img, r.offset)[0] for r in m.jmprel)
        cand = vals.most_common(1)[0][0]
        if in_text(cand) and words[cand // 4] == PLT0_FIRST:
            plt0 = cand
            stats["plt0_found"] += 1
    covered = bytearray(n_words)
    for f in functions:
        covered[f["start"] // 4:(f["end"] + 3) // 4] = b"\x01" * ((f["end"] + 3) // 4 - f["start"] // 4)
    gap_kinds = collections.Counter()
    gaps = []
    i = 0
    while i < n_words:
        if covered[i]:
            i += 1
            continue
        j = i
        kinds = collections.Counter()
        while j < n_words and not covered[j]:
            w = words[j]
            a = j * 4
            k = ("header" if in_header(a) else "zero" if w == 0 else
                 "udf" if decode.is_udf(w) else "nop" if w == NOP else
                 "plt0" if plt0 is not None and plt0 <= a < plt0 + 0x20 else "code?")
            kinds[k] += 1
            j += 1
        gap_kinds.update(kinds)
        if kinds["code?"]:
            gaps.append((i * 4, j * 4, kinds["code?"]))
        i = j

    stats["functions"] = len(functions)
    stats["functions_fde"] = sum(f["fde"] for f in functions)
    stats["functions_loose"] = len(loose)
    stats["secondary_entries"] = sum(len(v) for v in secondary.values())
    stats["text_bytes"] = text_size
    stats["covered_bytes"] = sum(covered) * 4
    for k, v in gap_kinds.items():
        stats[f"gap_{k}_bytes"] = v * 4
    stats["gap_code_ranges"] = len(gaps)
    for b, n in FLAG_NAMES.items():
        stats[f"seeds_{n}"] = sum(1 for f in seeds.values() if f & b)
    return {"functions": functions, "stats": stats, "code_gaps": gaps}
