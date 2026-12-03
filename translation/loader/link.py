"""Reference model of loading: apply every relocation and bind every import
at the fixed guest bases. The C runtime loader (M4) must produce byte-for-byte
the same relocated images; link() returns their SHA-256 for that check.

Symbol lookup rule (ELF-style global scope, first definition wins):
  scope = exefs modules in load order (main, subsdk*, sdk), then NROs in slot
  order. A symbol reference with LOCAL binding resolves to its own module.
This is an assumption about Horizon's rtld / nn::ro behaviour; the report
counts every case where it matters ("preempted") so it can be checked.
"""

import bisect
import collections
import hashlib
import struct

from .module import (R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE, RELOC_NAMES,
                     SHN_ABS, STB_LOCAL, STB_WEAK)


class LinkResult:
    def __init__(self):
        self.images = {}        # name -> relocated bytes (image only, no bss)
        self.stats = {}         # name -> dict


def build_global_table(modules, scope):
    table = {}
    for name in scope:
        m = modules[name]
        for s in m.symbols[1:]:
            if (s.name and s.defined and s.bind != STB_LOCAL and not s.other & 3
                    and s.name not in table):
                table[s.name] = (name, s)
    return table


def link(modules, bases, boot_scope, full_scope):
    """modules: {name: Module}; bases: {name: base}.
    boot_scope: exefs module names in lookup order (what rtld sees at boot).
    full_scope: boot_scope + NRO names (what nn::ro sees once all are loaded).
    exefs modules are linked against boot_scope, NROs against full_scope."""
    res = LinkResult()
    boot_table = build_global_table(modules, boot_scope)
    full_table = build_global_table(modules, full_scope)

    def span(name):
        return bases[name], bases[name] + modules[name].map_size

    spans = sorted(span(n) + (n,) for n in bases)
    starts = [s[0] for s in spans]

    def owner(addr):
        i = bisect.bisect_right(starts, addr) - 1
        if i >= 0 and addr < spans[i][1]:
            return spans[i][2]
        return None

    for name in list(boot_scope) + [n for n in full_scope if n not in boot_scope]:
        m = modules[name]
        base = bases[name]
        lo, hi = span(name)
        img = bytearray(m.image)
        table = boot_table if name in boot_scope else full_table
        st = {
            "applied": collections.Counter(), "unresolved_strong": [], "unresolved_weak": 0,
            "preempted": 0, "bound_from": collections.Counter(), "out_of_range": [],
            "out_of_range_count": 0, "local_visibility": 0,
            "bound_from_nro_only": 0, "preempted_slots": [],
        }

        def resolve(sym_index):
            s = m.symbols[sym_index]
            if sym_index == 0:
                return 0, None
            # LOCAL binding, or non-default visibility (hidden/protected):
            # always the module's own definition, never preempted.
            if s.defined and (s.bind == STB_LOCAL or s.other & 3):
                st["local_visibility"] += 1
                return (s.value if s.shndx == SHN_ABS else base + s.value), name
            hit = table.get(s.name)
            if hit is None and name in boot_scope:
                # not visible at boot; note whether an NRO would provide it
                if s.name in full_table:
                    st["bound_from_nro_only"] += 1
            if hit is not None:
                prov, ps = hit
                if s.defined and prov != name:
                    st["preempted"] += 1
                return (ps.value if ps.shndx == SHN_ABS else bases[prov] + ps.value), prov
            if s.defined:  # not exported globally (e.g. hidden) -> own definition
                return (s.value if s.shndx == SHN_ABS else base + s.value), name
            if s.bind == STB_WEAK:
                st["unresolved_weak"] += 1
                return 0, None
            st["unresolved_strong"].append(s.name)
            return 0, None

        def check(where, value, kind):
            if value and owner(value) is None:
                st["out_of_range_count"] += 1
                if len(st["out_of_range"]) < 20:
                    st["out_of_range"].append((kind, where, value))

        for r in m.rela + m.jmprel:
            if r.type == R_RELATIVE:
                v = base + r.addend
                check(r.offset, v, "RELATIVE")
            elif r.type in (R_ABS64, R_GLOB_DAT, R_JUMP_SLOT):
                s_addr, prov = resolve(r.sym)
                v = (s_addr + r.addend) & 0xFFFFFFFFFFFFFFFF if s_addr else 0
                if prov and m.symbols[r.sym].defined is False:
                    st["bound_from"][prov] += 1
                s = m.symbols[r.sym]
                if prov and prov != name and s.defined:
                    # preempted: remember what the slot would hold under the
                    # "own definition first" rule, for checking on the emulator
                    own = (s.value if s.shndx == SHN_ABS else base + s.value) + r.addend
                    st["preempted_slots"].append((r.offset, v, own & 0xFFFFFFFFFFFFFFFF))
                if v:
                    check(r.offset, v, RELOC_NAMES[r.type])
            else:
                raise ValueError(f"{name}: unsupported relocation type {r.type} at {r.offset:#x}")
            struct.pack_into("<Q", img, r.offset, v)
            st["applied"][RELOC_NAMES.get(r.type, str(r.type))] += 1

        for where in m.relr:
            v = base + struct.unpack_from("<Q", m.image, where)[0]
            struct.pack_into("<Q", img, where, v)
            check(where, v, "RELR")
            st["applied"]["RELR"] += 1

        res.images[name] = bytes(img)
        st["sha256"] = hashlib.sha256(img).hexdigest()
        st["base"] = base
        st["map_size"] = m.map_size
        res.stats[name] = st
    return res
