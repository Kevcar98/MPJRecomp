# SPDX-License-Identifier: GPL-3.0-or-later
#
# Module -> ELF. Adapted from B2recomp tools/extract/nso2elf.py @ bec514e
# (itself an unchanged copy of ssbu-recomp tools/extract/nso2elf.py @3a96916,
# Denkishi), GPL-3.0-or-later. See THIRD_PARTY.md.
#
# Changes from upstream:
#   - takes an already-parsed Module (NSO or NRO) instead of reading an NSO
#     with the lz4 package; decompression and hash checks live in module.py
#   - returns bytes instead of writing a file; no prints
#   - the section/segment layout is otherwise unchanged, so the output has the
#     same shape the B2recomp / Witch Time lifter reads
#   - read_elf_summary(): small reader used to check the output
#
# The ELF is at base 0, unrelocated, like upstream: relocations stay in
# .dynamic (RELA, JMPREL and RELR tags) for the lifter and runtime.

import struct

OFF = 0x1000


def module_to_elf(m):
    (_, tv, tlen), (_, rv, rlen), (_, dv, dlen) = m.segments
    mem = m.image
    if len(mem) < dv + dlen:
        mem = mem + bytes(dv + dlen - len(mem))
    else:
        mem = mem[:dv + dlen]
    dyn = m.dynamic
    dynsz = m.dynamic_count * 16
    symtab, strtab, strsz = m.dyn[6], m.dyn[5], m.dyn[10]
    nsym = len(m.symbols)
    bss = m.bss_size
    bss_s, bss_e = m.bss_start, m.bss_end

    names = bytearray(b"\0")
    secs = []

    def sec(name, typ, fl, addr, off, size, link=0, info=0, align=1, ent=0):
        ni = len(names)
        names.extend(name.encode() + b"\0")
        secs.append(struct.pack("<IIQQQQIIQQ", ni, typ, fl, addr, off, size, link, info, align, ent))

    secs.append(bytes(64))
    sec(".text", 1, 6, tv, OFF + tv, tlen, align=16)
    # non-overlapping sections: Ghidra mishandles .dynsym/.dynstr nested inside .rodata
    if not (rv <= symtab and symtab + nsym * 24 <= strtab):
        raise ValueError(f"{m.name}: dynsym/dynstr not in the order nso2elf expects")
    sec(".rodata", 1, 2, rv, OFF + rv, symtab - rv, align=16)
    sec(".dynsym", 11, 2, symtab, OFF + symtab, nsym * 24, link=4, info=1, align=8, ent=24)
    sec(".dynstr", 3, 2, strtab, OFF + strtab, strsz)
    r1 = strtab + strsz
    sec(".rodata.1", 1, 2, r1, OFF + r1, rv + rlen - r1, align=1)
    sec(".data", 1, 3, dv, OFF + dv, dyn - dv, align=16)
    sec(".dynamic", 6, 3, dyn, OFF + dyn, dynsz, link=4, align=8, ent=16)
    d1 = dyn + dynsz
    sec(".data.1", 1, 3, d1, OFF + d1, dv + dlen - d1, align=1)
    sec(".bss", 8, 3, bss_s, OFF + dv + dlen, bss_e - bss_s, align=16)
    shstr_i = len(secs)
    shstr_off = OFF + len(mem)
    sec(".shstrtab", 3, 0, 0, shstr_off, 0)
    secs[-1] = secs[-1][:32] + struct.pack("<Q", len(names)) + secs[-1][40:]
    shoff = (shstr_off + len(names) + 7) & ~7

    def phdr(t, fl, v, fsz, msz, al):
        return struct.pack("<IIQQQQQQ", t, fl, OFF + v, v, v, fsz, msz, al)

    ph = b""
    ph += phdr(1, 5, tv, tlen, tlen, 0x1000)
    ph += phdr(1, 4, rv, rlen, rlen, 0x1000)
    ph += phdr(1, 6, dv, dlen, max(dlen, bss_e - dv, dlen + bss), 0x1000)
    ph += phdr(2, 6, dyn, dynsz, dynsz, 8)
    eh = (b"\x7fELF\x02\x01\x01" + bytes(9) +
          struct.pack("<HHIQQQIHHHHHH", 3, 183, 1, 0, 0x40, shoff, 0, 0x40, 0x38, 4,
                      0x40, len(secs), shstr_i))
    out = bytearray(eh + ph)
    out += bytes(OFF - len(out))
    out += mem
    out += names
    out += bytes(shoff - len(out))
    out += b"".join(secs)
    return bytes(out)


def read_elf_summary(data):
    """Parse back an ELF written above: machine, program headers, sections,
    and the dynsym entry count. Used only for verification."""
    if data[:4] != b"\x7fELF" or data[4] != 2:
        raise ValueError("not ELF64")
    (e_type, machine, _, entry, phoff, shoff, _, _, phentsize, phnum,
     shentsize, shnum, shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    phdrs = [struct.unpack_from("<IIQQQQQQ", data, phoff + i * phentsize) for i in range(phnum)]
    raw_secs = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    str_off = raw_secs[shstrndx][4]

    def nm(i):
        end = data.index(b"\0", str_off + i)
        return data[str_off + i:end].decode()

    secs = {nm(s[0]): s for s in raw_secs[1:]}
    dynsym = secs.get(".dynsym")
    return {
        "type": e_type, "machine": machine, "phnum": phnum, "shnum": shnum,
        "sections": list(secs),
        "dynsym_count": dynsym[5] // 24 if dynsym else 0,
        "load_segments": [(p[3], p[5], p[6]) for p in phdrs if p[0] == 1],
    }
