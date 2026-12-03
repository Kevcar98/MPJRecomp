"""[mpj] Keys for the game's own functions and data, so that the source names none of them (CLAUDE.md, publishing).

The host handlers (system/hle/overrides.txt, system/runtime/hle_*.c) need to find some of the game's own functions and
data. The source never holds the game's names or addresses; it holds keys, which the lifter resolves in the player's
own copy at build time and writes to <work>/gen/hle_keys.txt (generated, never committed):

  h:<16 hex>               a symbol whose name hashes (FNV-1a 64 of its bytes) to this value
  f:<16 hex>[/n][+0x<d>]   a function of main whose bytes (entry to end, as the analysis finds them) hash to this value;
                           /n: the n-th such function in address order (when several are byte for byte the same);
                           +0x<d>: that many bytes into it
  d:<f key>@<k>[*][+0x<d>] the address the k-th ADRP-based address calculation (ADRP + ADD or LDR) in that function
                           computes (a global variable, a GOT slot); with *: the address that slot holds (its RELATIVE
                           relocation), for data the code only reaches through the GOT (a vtable)

Only game v2.2.0 is supported, so a function's bytes identify it exactly; a key that does not resolve to exactly one
place stops the build with a clear error.
"""
import bisect
import collections
import json
import os
import re

FNV_OFFSET = 0xcbf29ce484222325
FNV_PRIME = 0x100000001b3
MASK = 0xFFFFFFFFFFFFFFFF

KEY_RE = re.compile(r"\b(d:f:[0-9a-f]{16}(?:/[0-9]+)?@[0-9]+\*?(?:\+0x[0-9a-f]+)?|[hf]:[0-9a-f]{16}(?:/[0-9]+)?(?:\+0x[0-9a-f]+)?)")


def fnv64(data):
    h = FNV_OFFSET
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & MASK
    return h


def name_key(name):
    return "h:%016x" % fnv64(name.encode("utf-8"))


class KeyError_(Exception):
    pass


class Resolver:
    """Resolves keys in one module (m, from translation.loader.module) with its analysis (<work>/analysis/<name>.json)."""

    def __init__(self, m, work):
        self.m = m
        with open(os.path.join(work, "analysis", m.name + ".json")) as f:
            fns = json.load(f)["functions"]
        ents = {}
        for fn in fns:
            ents[fn["start"]] = fn["end"]
            for s in fn["secondary"]:
                ents.setdefault(s, fn["end"])
        self.entries = sorted(ents.items())
        self.starts = [s for s, _ in self.entries]
        self._by_hash = None
        self._by_name = None

    # ------------------------------------------------------------------ functions
    def by_hash(self):
        if self._by_hash is None:
            d = collections.defaultdict(list)
            img = self.m.image
            for s, e in self.entries:
                d[fnv64(img[s:e])].append(s)
            self._by_hash = d
        return self._by_hash

    def entry_containing(self, off):
        i = bisect.bisect_right(self.starts, off) - 1
        if i < 0 or off >= self.entries[i][1]:
            return None
        return self.entries[i]

    def func_key(self, off):
        """The f: key of the function entry at or around module offset off (the key tool, tools/hle_keys.py)."""
        ent = self.entry_containing(off)
        if ent is None:
            raise KeyError_("offset 0x%x is in no function" % off)
        s, e = ent
        h = fnv64(self.m.image[s:e])
        same = self.by_hash()[h]
        k = "f:%016x" % h
        if len(same) > 1:
            k += "/%d" % (same.index(s) + 1)
        if off != s:
            k += "+0x%x" % (off - s)
        return k

    def _func(self, key):
        m = re.fullmatch(r"f:([0-9a-f]{16})(?:/([0-9]+))?(?:\+0x([0-9a-f]+))?", key)
        if not m:
            raise KeyError_("bad key %s" % key)
        same = self.by_hash().get(int(m.group(1), 16), [])
        n = int(m.group(2) or 0)
        if not same:
            raise KeyError_("%s: no function of %s has these bytes (not game v2.2.0?)" % (key, self.m.name))
        if n == 0 and len(same) > 1:
            raise KeyError_("%s: %d functions have these bytes; the key needs /n" % (key, len(same)))
        if n > len(same):
            raise KeyError_("%s: only %d functions have these bytes" % (key, len(same)))
        start = same[max(n, 1) - 1]
        return start + int(m.group(3) or "0", 16)

    # ------------------------------------------------------------------ data
    def adrp_refs(self, start, end):
        """Addresses (module offsets) computed by ADRP + ADD / LDR (64-bit, unsigned offset) pairs in [start, end)."""
        img, out = self.m.image, []
        for pc in range(start, end - 4, 4):
            w = int.from_bytes(img[pc:pc + 4], "little")
            if (w & 0x9F000000) != 0x90000000:          # ADRP
                continue
            rd = w & 31
            imm = ((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2)
            if imm & (1 << 20):
                imm -= 1 << 21
            page = (pc & ~0xFFF) + (imm << 12)
            for q in range(pc + 4, min(pc + 64, end), 4):      # its user: the next instruction reading rd
                n = int.from_bytes(img[q:q + 4], "little")
                if (n & 0xFFC00000) == 0x91000000 and ((n >> 5) & 31) == rd:      # ADD Xd, Xn, #imm12
                    out.append(page + ((n >> 10) & 0xFFF))
                    break
                if (n & 0xFFC00000) == 0xF9400000 and ((n >> 5) & 31) == rd:      # LDR Xt, [Xn, #imm12*8]
                    out.append(page + ((n >> 10) & 0xFFF) * 8)
                    break
        return out

    def data_key(self, off, near=None):
        """A d: key for the data address off: from a function that computes it (near: a module offset to prefer the
        function containing it), else the first such function in address order."""
        cands = []
        if near is not None:
            ent = self.entry_containing(near)
            if ent:
                cands.append(ent)
        cands += self.entries
        slots = {r.offset for r in self.m.rela if r.addend == off}              # GOT slots holding off
        for delta in (0, 0x10, 0x8):                     # +0x10: a vtable's address point, its start + 16
            for s, e in cands:
                refs = self.adrp_refs(s, e)
                tail = "+0x%x" % delta if delta else ""
                if off - delta in refs:
                    return "d:%s@%d%s" % (self.func_key(s), refs.index(off - delta) + 1, tail)
                if not delta:
                    for i, a in enumerate(refs):
                        if a in slots:
                            return "d:%s@%d*" % (self.func_key(s), i + 1)
        best = None                                      # no code computes it: the nearest address below it that some does
        for s, e in self.entries:
            for i, a in enumerate(self.adrp_refs(s, e)):
                if a <= off and off - a <= 0x400 and (best is None or a > best[0]):
                    best = (a, s, i)
        if best:
            a, s, i = best
            return "d:%s@%d+0x%x" % (self.func_key(s), i + 1, off - a)
        raise KeyError_("no function computes the address 0x%x" % off)

    def slot_value(self, slot):
        for r in self.m.rela:
            if r.offset == slot:
                return r.addend
        raise KeyError_("no relocation at 0x%x" % slot)

    def _data(self, key):
        m = re.fullmatch(r"d:(f:[0-9a-f]{16}(?:/[0-9]+)?)@([0-9]+)(\*?)(?:\+0x([0-9a-f]+))?", key)
        if not m:
            raise KeyError_("bad key %s" % key)
        s = self._func(m.group(1))
        ent = self.entry_containing(s)
        refs = self.adrp_refs(s, ent[1])
        k = int(m.group(2))
        if k < 1 or k > len(refs):
            raise KeyError_("%s: that function has %d address calculations" % (key, len(refs)))
        a = self.slot_value(refs[k - 1]) if m.group(3) else refs[k - 1]
        return a + int(m.group(4) or "0", 16)

    # ------------------------------------------------------------------ names
    def by_name_key(self):
        if self._by_name is None:
            d = collections.defaultdict(list)
            for s in self.m.symbols:
                if s.name and s.defined:
                    d[name_key(s.name)].append(s)
            self._by_name = d
        return self._by_name

    def name_of(self, key):
        """The symbol name behind an h: key, or None when this module defines no such symbol."""
        syms = self.by_name_key().get(key, [])
        return syms[0].name if syms else None

    def resolve(self, key):
        """-> (module offset or None, name or None)"""
        if key.startswith("h:"):
            syms = self.by_name_key().get(key, [])
            if not syms:
                return None, None
            return syms[0].value, syms[0].name
        if key.startswith("f:"):
            return self._func(key), None
        if key.startswith("d:"):
            return self._data(key), None
        raise KeyError_("bad key %s" % key)


def keys_in(text):
    return set(KEY_RE.findall(text))
