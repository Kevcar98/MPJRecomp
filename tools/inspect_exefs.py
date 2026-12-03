#!/usr/bin/env python3
"""Header-only inspector for an extracted Switch exefs/ folder.

Prints METADATA ONLY: file names and sizes, NSO segment layout, build IDs,
dynamic-section summary (needed modules, relocation and symbol counts),
import counts grouped by namespace, .eh_frame_hdr FDE count, SDK version
tags, and main.npdm header / service-access / kernel-capability summary.

It never prints code bytes, data bytes, or full symbol lists, and it never
writes any file. Standard library only.

Usage:
    python -I tools/inspect_exefs.py <dump>\\exefs
    python -I tools/inspect_exefs.py <exefs> --romfs <romfs>

The --romfs mode prints an extension histogram (counts/sizes only), NRR
summaries, and a one-line header summary per NRO-format module (.nro/.nrs),
plus how module imports resolve against exefs exports. Never prints file
contents.
"""

import collections
import hashlib
import os
import re
import struct
import sys

# --------------------------------------------------------------------------
# LZ4 block decompression (pure Python, NSO segments use raw LZ4 blocks)
# --------------------------------------------------------------------------

def lz4_block_decompress(src, out_size):
    dst = bytearray()
    i = 0
    n = len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        dst += src[i:i + lit]
        i += lit
        if i >= n:
            break
        offset = src[i] | (src[i + 1] << 8)
        i += 2
        if offset == 0:
            raise ValueError("LZ4: zero offset")
        mlen = token & 15
        if mlen == 15:
            while True:
                b = src[i]
                i += 1
                mlen += b
                if b != 255:
                    break
        mlen += 4
        start = len(dst) - offset
        if start < 0:
            raise ValueError("LZ4: offset before start of output")
        if offset >= mlen:
            dst += dst[start:start + mlen]
        else:
            # Overlapping copy: repeat the pattern.
            pat = bytes(dst[start:])
            reps, rem = divmod(mlen, offset)
            dst += pat * reps + pat[:rem]
    if len(dst) != out_size:
        raise ValueError(f"LZ4: got {len(dst)} bytes, expected {out_size}")
    return bytes(dst)


# --------------------------------------------------------------------------
# NSO
# --------------------------------------------------------------------------

DT = {
    1: "NEEDED", 2: "PLTRELSZ", 3: "PLTGOT", 4: "HASH", 5: "STRTAB", 6: "SYMTAB",
    7: "RELA", 8: "RELASZ", 9: "RELAENT", 10: "STRSZ", 11: "SYMENT", 12: "INIT",
    13: "FINI", 14: "SONAME", 20: "PLTREL", 23: "JMPREL", 24: "BIND_NOW",
    25: "INIT_ARRAY", 26: "FINI_ARRAY", 27: "INIT_ARRAYSZ", 28: "FINI_ARRAYSZ",
    30: "FLAGS", 0x6FFFFEF5: "GNU_HASH", 0x6FFFFFF9: "RELACOUNT",
    0x6FFFFFFB: "FLAGS_1",
}

RELOC = {
    0: "NONE", 257: "ABS64", 1025: "GLOB_DAT", 1026: "JUMP_SLOT",
    1027: "RELATIVE", 1030: "TLSDESC", 1032: "IRELATIVE",
}

SDK_TAG = re.compile(rb"SDK MW\+[\x20-\x7e]{1,96}")


def fmt_size(n):
    return f"{n:#010x} ({n:,} B)"


def namespace_of(sym):
    """Coarse group for an imported symbol name. Only the group is printed."""
    if sym.startswith("nvn"):
        return "nvn (C API)"
    if sym.startswith(("_ZNSt", "_ZNKSt", "_ZSt")):
        return "C++ std"
    m = re.match(r"_ZN(K?)(\d+)", sym)
    if m:
        parts = []
        rest = sym[m.end(0) - len(m.group(2)):]
        for _ in range(2):
            mm = re.match(r"(\d+)", rest)
            if not mm:
                break
            ln = int(mm.group(1))
            start = mm.end(1)
            parts.append(rest[start:start + ln])
            rest = rest[start + ln:]
        if parts and parts[0] in ("nn", "nvn", "std", "__1", "nlib", "pf"):
            if parts[0] == "std" or (len(parts) > 1 and parts[1] == "__1"):
                return "C++ std"
            return "::".join(parts)
        return "C++ other"
    if sym.startswith("_Z"):
        return "C++ other (free func/operator)"
    if sym.startswith("__cxa") or sym.startswith("_Unwind") or sym.startswith("__gxx"):
        return "C++ ABI runtime"
    return "C / libc"


def read_eh_ptr(buf, off, enc):
    fmt = enc & 0x0F
    if fmt == 0x03:
        return struct.unpack_from("<I", buf, off)[0], 4
    if fmt == 0x0B:
        return struct.unpack_from("<i", buf, off)[0], 4
    if fmt == 0x04:
        return struct.unpack_from("<Q", buf, off)[0], 8
    if fmt == 0x0C:
        return struct.unpack_from("<q", buf, off)[0], 8
    raise ValueError(f"unhandled eh_frame_hdr encoding {enc:#x}")


def inspect_nso(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"NSO0":
        print("  not an NSO (magic mismatch)")
        return
    version, _, flags = struct.unpack_from("<III", raw, 4)
    segs = {}
    for name, off in (("text", 0x10), ("ro", 0x20), ("data", 0x30)):
        segs[name] = struct.unpack_from("<III", raw, off)  # file_off, mem_off, size
    bss = struct.unpack_from("<I", raw, 0x3C)[0]
    build_id = raw[0x40:0x60]
    fsz = struct.unpack_from("<III", raw, 0x60)
    api_info, dynstr_ext, dynsym_ext = (struct.unpack_from("<II", raw, o)
                                        for o in (0x88, 0x90, 0x98))
    hashes = [raw[0xA0 + 0x20 * k:0xC0 + 0x20 * k] for k in range(3)]

    print(f"  NSO version {version}, flags {flags:#x} "
          f"(compressed t/r/d = {bool(flags & 1)}/{bool(flags & 2)}/{bool(flags & 4)}, "
          f"hash-check t/r/d = {bool(flags & 8)}/{bool(flags & 16)}/{bool(flags & 32)})")
    bid = build_id.rstrip(b"\0").hex() or "(empty)"
    print(f"  build ID: {bid}")
    print(f"  {'seg':5} {'mem_off':>12} {'mem size':>26} {'file size':>26}")
    image = bytearray()
    for k, name in enumerate(("text", "ro", "data")):
        file_off, mem_off, size = segs[name]
        print(f"  {name:5} {mem_off:#12x} {fmt_size(size):>26} {fmt_size(fsz[k]):>26}")
        blob = raw[file_off:file_off + fsz[k]]
        data = lz4_block_decompress(blob, size) if flags & (1 << k) else blob
        ok = hashlib.sha256(data).digest() == hashes[k]
        print(f"        sha256 matches header: {ok}")
        if len(image) < mem_off:
            image += b"\0" * (mem_off - len(image))
        image[mem_off:mem_off + size] = data
    print(f"  bss   size {fmt_size(bss)}")
    print(f"  total image incl. bss: {fmt_size(len(image) + bss)}")
    ro_off = segs["ro"][1]
    print(f"  api_info  @ro+{api_info[0]:#x} size {api_info[1]:#x}")
    print(f"  dynstr    @ro+{dynstr_ext[0]:#x} size {dynstr_ext[1]:#x}")
    print(f"  dynsym    @ro+{dynsym_ext[0]:#x} size {dynsym_ext[1]:#x} "
          f"({dynsym_ext[1] // 24} entries)")

    # SDK / middleware version tags (short identifiers only).
    tags = sorted({m.group(0).decode("ascii") for m in SDK_TAG.finditer(image)})
    print(f"  SDK/middleware tags: {len(tags)}")
    for t in tags:
        print(f"    {t}")

    return analyze_dynamic(image, ro_off, dynstr_ext, dynsym_ext, print)


def analyze_dynamic(image, ro_off, dynstr_ext, dynsym_ext, say):
    """MOD0 / dynamic / symbols / eh_frame_hdr summary. Returns a dict of
    counts plus import/export name sets (kept in memory, never printed)."""
    info = {"imports": set(), "exports": set(), "fdes": 0, "needed": [],
            "soname": None, "reloc": collections.Counter(), "ctors": 0}
    mod0_rel = struct.unpack_from("<I", image, 4)[0]
    if image[mod0_rel:mod0_rel + 4] != b"MOD0":
        say("  MOD0 not found")
        return info
    dyn_o, bss_s, bss_e, ehs, ehe, modobj = struct.unpack_from("<6i", image, mod0_rel + 4)
    say(f"  MOD0 @ {mod0_rel:#x}: dynamic @ {mod0_rel + dyn_o:#x}, "
        f"eh_frame_hdr {mod0_rel + ehs:#x}..{mod0_rel + ehe:#x}")

    dyn = {}
    needed = []
    p = mod0_rel + dyn_o
    while True:
        tag, val = struct.unpack_from("<qQ", image, p)
        p += 16
        if tag == 0:
            break
        if tag == 1:
            needed.append(val)
        else:
            dyn[tag] = val
    say("  dynamic tags present: " +
        ", ".join(DT.get(t, hex(t)) for t in sorted(dyn)))

    strtab = dyn.get(5, ro_off + dynstr_ext[0])

    def cstr(off):
        end = image.index(b"\0", strtab + off)
        return image[strtab + off:end].decode("ascii", "replace")

    # Basenames only: DT_NEEDED entries can carry the developer's build path.
    info["needed"] = [re.split(r"[\/]", cstr(v))[-1] for v in needed]
    say(f"  DT_NEEDED ({len(needed)}): {info['needed']}")
    if 14 in dyn:
        info["soname"] = cstr(dyn[14])
        say(f"  DT_SONAME: {info['soname']}")
    if 25 in dyn and 27 in dyn:
        info["ctors"] = dyn[27] // 8
        say(f"  init_array constructors: {info['ctors']}")

    # Relocations: RELA + JMPREL, plus packed RELR (each entry = 1 reloc,
    # or a bitmap whose set bits 1..63 are relocs).
    rc = info["reloc"]
    for start_tag, size_tag in ((7, 8), (23, 2)):
        if start_tag in dyn and size_tag in dyn:
            for q in range(dyn[start_tag], dyn[start_tag] + dyn[size_tag], 24):
                rinfo = struct.unpack_from("<Q", image, q + 8)[0]
                rc[RELOC.get(rinfo & 0xFFFFFFFF, str(rinfo & 0xFFFFFFFF))] += 1
    if 36 in dyn and 35 in dyn:
        n = 0
        for (w,) in struct.iter_unpack("<Q", image[dyn[36]:dyn[36] + dyn[35]]):
            n += 1 if not (w & 1) else bin(w >> 1).count("1")
        rc["RELR(relative)"] = n
    say(f"  relocations: {dict(rc)}")

    # Symbols: counts only, imports grouped by namespace
    symtab = dyn.get(6, ro_off + dynsym_ext[0])
    nsym = dynsym_ext[1] // 24
    groups = collections.Counter()
    weak_undef = 0
    for s in range(1, nsym):
        st_name, st_info, _, st_shndx, _, _ = struct.unpack_from("<IBBHQQ", image, symtab + 24 * s)
        if not st_name:
            continue
        nm = cstr(st_name)
        if st_shndx == 0:
            info["imports"].add(nm)
            groups[namespace_of(nm)] += 1
            if st_info >> 4 == 2:
                weak_undef += 1
        else:
            info["exports"].add(nm)
    info["groups"] = groups
    say(f"  symbols: {len(info['imports'])} imports ({weak_undef} weak), "
        f"{len(info['exports'])} exports")
    for grp, cnt in groups.most_common(40):
        say(f"    import group {grp:40} {cnt}")
    if len(groups) > 40:
        say(f"    ... {len(groups) - 40} more groups")

    # eh_frame_hdr
    if ehe > ehs:
        h = mod0_rel + ehs
        ver, ptr_enc, cnt_enc, tbl_enc = image[h:h + 4]
        _, n1 = read_eh_ptr(image, h + 4, ptr_enc)
        info["fdes"], _ = read_eh_ptr(image, h + 4 + n1, cnt_enc)
        say(f"  eh_frame_hdr v{ver}: {info['fdes']} FDEs (candidate function entries)")
    else:
        say("  eh_frame_hdr: absent")
    return info


# --------------------------------------------------------------------------
# NPDM
# --------------------------------------------------------------------------

def inspect_npdm(path):
    raw = open(path, "rb").read()
    if raw[:4] != b"META":
        print("  not a META npdm")
        return
    flags = raw[0xC]
    prio, core = raw[0xE], raw[0xF]
    sys_res, ver, stack = struct.unpack_from("<III", raw, 0x14)
    name = raw[0x20:0x30].split(b"\0")[0].decode("ascii", "replace")
    aci_off, aci_sz, acid_off, acid_sz = struct.unpack_from("<IIII", raw, 0x70)
    print(f"  name: {name!r}, version {ver:#x}")
    print(f"  64-bit: {bool(flags & 1)}, address space type: {(flags >> 1) & 7}")
    print(f"  main thread: priority {prio}, core {core}, stack {fmt_size(stack)}")
    print(f"  system resource size: {fmt_size(sys_res)}")
    print(f"  ACI0 @ {aci_off:#x} size {aci_sz:#x}; ACID @ {acid_off:#x} size {acid_sz:#x}")

    aci = raw[aci_off:aci_off + aci_sz]
    if aci[:4] != b"ACI0":
        print("  ACI0 magic mismatch")
        return
    program_id = struct.unpack_from("<Q", aci, 0x10)[0]
    fs_o, fs_s, srv_o, srv_s, kc_o, kc_s = struct.unpack_from("<6I", aci, 0x20)
    print(f"  program ID: {program_id:016x}")

    fs = aci[fs_o:fs_o + fs_s]
    if len(fs) >= 9:
        print(f"  FS access: version {fs[0]}, permission bits {struct.unpack_from('<Q', fs, 1)[0]:#018x}")

    srv = aci[srv_o:srv_o + srv_s]
    services, i = [], 0
    while i < len(srv):
        ctrl = srv[i]
        ln = (ctrl & 7) + 1
        nm = srv[i + 1:i + 1 + ln].decode("ascii", "replace")
        services.append(nm + (" (server)" if ctrl & 0x80 else ""))
        i += 1 + ln
    print(f"  service access ({len(services)}): {', '.join(services)}")

    kc = aci[kc_o:kc_o + kc_s]
    svcs = set()
    print(f"  kernel capabilities ({len(kc) // 4} descriptors):")
    for (d,) in struct.iter_unpack("<I", kc):
        if d == 0xFFFFFFFF:
            continue
        low = (~d & (d + 1)).bit_length() - 1  # index of lowest zero bit
        if low == 3:
            print(f"    thread info: prio {(d >> 4) & 63}-{(d >> 10) & 63}, "
                  f"cores {(d >> 16) & 255}-{(d >> 24) & 255}")
        elif low == 4:
            idx, mask = (d >> 29) & 7, (d >> 5) & 0xFFFFFF
            for b in range(24):
                if mask >> b & 1:
                    svcs.add(idx * 24 + b)
        elif low == 6:
            print("    memory map (range descriptor)")
        elif low == 7:
            print("    memory map (single page)")
        elif low == 11:
            print("    interrupt pair")
        elif low == 13:
            print(f"    program type: {(d >> 14) & 7}")
        elif low == 14:
            print(f"    kernel version: {(d >> 19) & 0x1FFF}.{(d >> 15) & 0xF}")
        elif low == 15:
            print(f"    handle table size: {(d >> 16) & 0x3FF}")
        elif low == 16:
            print(f"    debug flags: allow_debug={bool(d >> 17 & 1)} force_debug={bool(d >> 18 & 1)}")
        else:
            print(f"    descriptor type bit {low}")
    print(f"    allowed SVCs ({len(svcs)}): {', '.join(hex(s) for s in sorted(svcs))}")


# --------------------------------------------------------------------------
# romfs: dynamic modules (NRO-format .nro/.nrs) and NRR lists
# --------------------------------------------------------------------------

def load_nro(raw):
    """Return (image, ro_off, dynstr_ext, dynsym_ext, build_id, segs, bss)."""
    if raw[0x10:0x14] != b"NRO0":
        raise ValueError("not NRO0")
    size = struct.unpack_from("<I", raw, 0x18)[0]
    segs = [struct.unpack_from("<II", raw, o) for o in (0x20, 0x28, 0x30)]
    bss = struct.unpack_from("<I", raw, 0x38)[0]
    build_id = raw[0x40:0x60].rstrip(b"\0").hex() or "(empty)"
    dynstr_ext = struct.unpack_from("<II", raw, 0x70)
    dynsym_ext = struct.unpack_from("<II", raw, 0x78)
    return bytes(raw[:size]), segs[1][0], dynstr_ext, dynsym_ext, build_id, segs, bss


def scan_romfs(romfs, exefs):
    import io
    import contextlib
    # Load exefs exports silently, to check where module imports resolve.
    providers = {}
    with contextlib.redirect_stdout(io.StringIO()):
        for nm in ("main", "sdk", "subsdk0"):
            p = os.path.join(exefs, nm)
            if os.path.exists(p):
                info = inspect_nso(p)
                if info:
                    providers[nm] = info["exports"]

    ext_count, ext_bytes = collections.Counter(), collections.Counter()
    modules, nrrs, odd = [], [], []
    total_files = 0
    for root, _, files in os.walk(romfs):
        for f in files:
            full = os.path.join(root, f)
            rel = os.path.relpath(full, romfs).replace("\\", "/")
            total_files += 1
            sz = os.path.getsize(full)
            low = f.lower()
            ext = low[low.find("."):] if "." in low else "(none)"
            ext_count[ext] += 1
            ext_bytes[ext] += sz
            with open(full, "rb") as fh:
                head = fh.read(0x14)
            if head[0x10:0x14] == b"NRO0":
                modules.append((rel, full, sz))
            elif head[:4] == b"NRR0":
                nrrs.append((rel, full, sz))
            elif any(x in low for x in (".nro", ".nrs", ".nrr")):
                odd.append((rel, sz, head[:4].hex()))

    print(f"romfs: {romfs}")
    print(f"  files: {total_files}, total {fmt_size(sum(ext_bytes.values()))}")
    print("  by extension (top 40):")
    for ext, n in ext_count.most_common(40):
        print(f"    {ext:24} {n:7} files {ext_bytes[ext]:>16,} B")

    print(f"\n  NRR files: {len(nrrs)}")
    for rel, full, sz in nrrs:
        raw = open(full, "rb").read(0x350)
        cnt = struct.unpack_from("<I", raw, 0x344)[0] if len(raw) >= 0x348 else -1
        print(f"    {rel}  {sz:,} B, {cnt} module hashes")

    if odd:
        print(f"\n  module-like names that are NOT plain NRO ({len(odd)}), first-4-byte magic:")
        magics = collections.Counter(m for _, _, m in odd)
        print(f"    magic histogram: {dict(magics)}  (28b52ffd = zstd)")
        for rel, sz, m in odd[:10]:
            print(f"    {rel}  {sz:,} B  magic {m}")

    print(f"\n  NRO-format modules: {len(modules)}")
    print(f"    {'module':34} {'size':>11} {'buildid':>9} {'text':>9} {'ro':>9} {'data':>8} "
          f"{'FDEs':>6} {'imp':>5} {'exp':>5} {'unres':>5}")
    all_exports = {}
    infos = []
    for rel, full, sz in sorted(modules):
        raw = open(full, "rb").read()
        try:
            image, ro_off, dse, dsy, bid, segs, bss = load_nro(raw)
            info = analyze_dynamic(image, ro_off, dse, dsy, lambda *_: None)
        except Exception as e:
            print(f"    {rel:34} ERROR {type(e).__name__}: {e}")
            continue
        info.update(rel=rel, size=sz, bid=bid, segs=segs)
        infos.append(info)
        for s in info["exports"]:
            all_exports.setdefault(s, info["soname"] or rel)

    tot = collections.Counter()
    resolve = collections.Counter()
    groups = collections.Counter()
    needed_names = collections.Counter()
    for info in infos:
        unres = 0
        for s in info["imports"]:
            src = next((k for k, ex in providers.items() if s in ex), None)
            if src is None and s in all_exports and all_exports[s] != (info["soname"] or info["rel"]):
                src = "other module"
            if src is None:
                unres += 1
                src = "unresolved"
            resolve[src] += 1
        segs = info["segs"]
        print(f"    {info['rel'][-34:]:34} {info['size']:>11,} {info['bid'][:8]:>9} "
              f"{segs[0][1]:>9,} {segs[1][1]:>9,} {segs[2][1]:>8,} {info['fdes']:>6} "
              f"{len(info['imports']):>5} {len(info['exports']):>5} {unres:>5}")
        tot["text"] += segs[0][1]
        tot["fdes"] += info["fdes"]
        tot["ctors"] += info["ctors"]
        tot.update(info["reloc"])
        groups.update(info["groups"])
        needed_names.update(info["needed"])

    print("\n  module totals:")
    print(f"    text {fmt_size(tot['text'])}, FDEs {tot['fdes']:,}, init_array ctors {tot['ctors']:,}")
    print(f"    relocations: { {k: v for k, v in tot.items() if k not in ('text', 'fdes', 'ctors')} }")
    print(f"    import resolution (symbol uses): {dict(resolve)}")
    print(f"    DT_NEEDED across modules: {dict(needed_names.most_common(10))}")
    print("    import groups across modules (top 25):")
    for grp, cnt in groups.most_common(25):
        print(f"      {grp:40} {cnt}")
    sonames = collections.Counter(i["soname"] for i in infos)
    print(f"    modules with SONAME set: {sum(1 for i in infos if i['soname'])}")

    # Which DT_NEEDED names of main are present as files?
    with contextlib.redirect_stdout(io.StringIO()):
        main_info = inspect_nso(os.path.join(exefs, "main"))
    # NEEDED names use .nrs; files on disk are .nro. Compare by stem.
    def stem(n):
        return os.path.splitext(os.path.basename(n))[0].lower()
    have = {stem(i["rel"]) for i in infos}
    want = [n for n in main_info["needed"] if n.endswith(".nrs")]
    missing = [n for n in want if stem(n) not in have]
    extra = sorted(have - {stem(n) for n in want})
    print(f"  romfs modules not in main's DT_NEEDED: {len(extra)} {extra[:20]}")
    print(f"\n  main DT_NEEDED .nrs: {len(want)}, found in romfs: {len(want) - len(missing)}, "
          f"missing: {len(missing)}")
    for n in missing[:20]:
        print(f"    missing: {n}")


# --------------------------------------------------------------------------

def main():
    args = sys.argv[1:]
    if len(args) == 3 and args[1] == "--romfs":
        scan_romfs(args[2], args[0])
        return 0
    if len(args) != 1:
        print(__doc__)
        return 2
    exefs = args[0]
    names = sorted(os.listdir(exefs))
    print(f"exefs: {exefs}")
    for nm in names:
        print(f"  {nm:12} {fmt_size(os.path.getsize(os.path.join(exefs, nm)))}")
    for nm in names:
        full = os.path.join(exefs, nm)
        print(f"\n== {nm} ==")
        with open(full, "rb") as f:
            magic = f.read(4)
        try:
            if magic == b"NSO0":
                inspect_nso(full)
            elif magic == b"META":
                inspect_npdm(full)
            else:
                print("  unknown format (magic not NSO0/META), skipped")
        except Exception as e:  # report and carry on with the next module
            print(f"  ERROR: {type(e).__name__}: {e}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
