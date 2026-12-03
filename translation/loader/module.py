"""Parse an NSO or NRO into a Module: a flat image at base 0 plus everything
the linker and lifter need from its MOD0 header and DYNAMIC segment."""

import hashlib
import struct
from dataclasses import dataclass, field

from . import lz4

# ELF dynamic tags
DT_NULL, DT_NEEDED, DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB = 0, 1, 2, 4, 5, 6
DT_RELA, DT_RELASZ, DT_STRSZ, DT_SONAME, DT_JMPREL = 7, 8, 10, 14, 23
DT_INIT, DT_FINI = 12, 13
DT_INIT_ARRAY, DT_FINI_ARRAY, DT_INIT_ARRAYSZ, DT_FINI_ARRAYSZ = 25, 26, 27, 28
DT_RELRSZ, DT_RELR, DT_RELRENT = 35, 36, 37

# AArch64 relocation types
R_ABS64, R_GLOB_DAT, R_JUMP_SLOT, R_RELATIVE = 257, 1025, 1026, 1027
RELOC_NAMES = {0: "NONE", R_ABS64: "ABS64", R_GLOB_DAT: "GLOB_DAT",
               R_JUMP_SLOT: "JUMP_SLOT", R_RELATIVE: "RELATIVE"}

SHN_UNDEF, SHN_ABS = 0, 0xFFF1
STB_LOCAL, STB_GLOBAL, STB_WEAK = 0, 1, 2

PAGE = 0x1000


@dataclass
class Symbol:
    index: int
    name: str
    value: int
    size: int
    info: int
    other: int
    shndx: int

    @property
    def bind(self):
        return self.info >> 4

    @property
    def defined(self):
        return self.shndx != SHN_UNDEF


@dataclass
class Rela:
    offset: int
    type: int
    sym: int
    addend: int


@dataclass
class Module:
    name: str                 # e.g. "main", "sdk", or an NRO's file name
    kind: str                 # "nso" or "nro"
    build_id: str             # hex, trailing zeros stripped
    file_sha256: str
    segments: list            # [(name, mem_off, size)] for text, ro, data
    image: bytes              # text..data end, at base 0 (no bss)
    bss_size: int             # from file header
    hashes_ok: bool           # NSO segment hashes (True for NRO: checked via NRR)
    mod0: int = 0
    dynamic: int = 0          # offset of DYNAMIC
    dynamic_count: int = 0    # entries incl. DT_NULL
    bss_start: int = 0
    bss_end: int = 0
    eh_frame_hdr: tuple = (0, 0)
    dyn: dict = field(default_factory=dict)       # first value per tag
    needed: list = field(default_factory=list)    # DT_NEEDED basenames
    soname: str = ""
    symbols: list = field(default_factory=list)   # [Symbol], index 0 = null
    rela: list = field(default_factory=list)      # DT_RELA entries
    jmprel: list = field(default_factory=list)    # DT_JMPREL entries
    relr: list = field(default_factory=list)      # expanded RELR offsets

    @property
    def map_size(self):
        """Bytes to reserve for this module (image + bss), page aligned."""
        end = max(len(self.image), self.bss_end,
                  self.segments[2][1] + self.segments[2][2] + self.bss_size)
        return (end + PAGE - 1) & ~(PAGE - 1)

    def u32(self, off):
        return struct.unpack_from("<I", self.image, off)[0]

    def u64(self, off):
        return struct.unpack_from("<Q", self.image, off)[0]

    def cstr(self, off):
        end = self.image.index(b"\0", off)
        return self.image[off:end].decode("ascii", "replace")

    def init_array(self):
        if DT_INIT_ARRAY in self.dyn and DT_INIT_ARRAYSZ in self.dyn:
            return self.dyn[DT_INIT_ARRAY], self.dyn[DT_INIT_ARRAYSZ] // 8
        return 0, 0


def _build_id(raw):
    return raw.rstrip(b"\0").hex() or "(empty)"


def load_nso(path, name):
    raw = open(path, "rb").read()
    if raw[:4] != b"NSO0":
        raise ValueError(f"{path}: not an NSO")
    flags = struct.unpack_from("<I", raw, 0x0C)[0]
    segs, image, ok = [], bytearray(), True
    for i, (seg_name, ho, cso) in enumerate((("text", 0x10, 0x60), ("ro", 0x20, 0x64),
                                             ("data", 0x30, 0x68))):
        foff, moff, size = struct.unpack_from("<III", raw, ho)
        csz = struct.unpack_from("<I", raw, cso)[0]
        blob = raw[foff:foff + csz]
        data = lz4.decompress(blob, size) if flags & (1 << i) else blob
        if len(data) != size:
            raise ValueError(f"{path}: segment {seg_name} size mismatch")
        ok &= hashlib.sha256(data).digest() == raw[0xA0 + i * 0x20:0xC0 + i * 0x20]
        if len(image) < moff:
            image += bytes(moff - len(image))
        image[moff:moff + size] = data
        segs.append((seg_name, moff, size))
    bss = struct.unpack_from("<I", raw, 0x3C)[0]
    m = Module(name=name, kind="nso", build_id=_build_id(raw[0x40:0x60]),
               file_sha256=hashlib.sha256(raw).hexdigest(), segments=segs,
               image=bytes(image), bss_size=bss, hashes_ok=ok)
    _parse_dynamic(m)
    return m


def load_nro(path, name):
    raw = open(path, "rb").read()
    if raw[0x10:0x14] != b"NRO0":
        raise ValueError(f"{path}: not an NRO")
    size = struct.unpack_from("<I", raw, 0x18)[0]
    segs = [(n, *struct.unpack_from("<II", raw, o))
            for n, o in (("text", 0x20), ("ro", 0x28), ("data", 0x30))]
    bss = struct.unpack_from("<I", raw, 0x38)[0]
    m = Module(name=name, kind="nro", build_id=_build_id(raw[0x40:0x60]),
               file_sha256=hashlib.sha256(raw).hexdigest(), segments=segs,
               image=bytes(raw[:size]), bss_size=bss, hashes_ok=True)
    _parse_dynamic(m)
    return m


def _parse_dynamic(m):
    m.mod0 = m.u32(4)
    if m.image[m.mod0:m.mod0 + 4] != b"MOD0":
        raise ValueError(f"{m.name}: no MOD0 header")
    dyn_o, bss_s, bss_e, ehs, ehe, _ = struct.unpack_from("<6i", m.image, m.mod0 + 4)
    m.dynamic = m.mod0 + dyn_o
    m.bss_start, m.bss_end = m.mod0 + bss_s, m.mod0 + bss_e
    m.eh_frame_hdr = (m.mod0 + ehs, m.mod0 + ehe)

    needed = []
    n = 0
    while True:
        tag, val = struct.unpack_from("<qQ", m.image, m.dynamic + 16 * n)
        n += 1
        if tag == DT_NULL:
            break
        if tag == DT_NEEDED:
            needed.append(val)
        m.dyn.setdefault(tag, val)
    m.dynamic_count = n

    strtab = m.dyn[DT_STRTAB]
    m.needed = [m.cstr(strtab + v).replace("\\", "/").split("/")[-1] for v in needed]
    if DT_SONAME in m.dyn:
        m.soname = m.cstr(strtab + m.dyn[DT_SONAME])

    # Symbol count from DT_HASH nchain (same rule as nso2elf.py).
    symtab = m.dyn[DT_SYMTAB]
    if DT_HASH in m.dyn:
        nsym = m.u32(m.dyn[DT_HASH] + 4)
    else:
        nsym = (strtab - symtab) // 24
    for i in range(nsym):
        st_name, info, other, shndx, value, size = struct.unpack_from(
            "<IBBHQQ", m.image, symtab + 24 * i)
        m.symbols.append(Symbol(i, m.cstr(strtab + st_name) if st_name else "",
                                value, size, info, other, shndx))

    def rela_list(start_tag, size_tag):
        out = []
        if start_tag in m.dyn and size_tag in m.dyn:
            base = m.dyn[start_tag]
            for q in range(base, base + m.dyn[size_tag], 24):
                off, info, addend = struct.unpack_from("<QQq", m.image, q)
                out.append(Rela(off, info & 0xFFFFFFFF, info >> 32, addend))
        return out

    m.rela = rela_list(DT_RELA, DT_RELASZ)
    m.jmprel = rela_list(DT_JMPREL, DT_PLTRELSZ)

    # RELR: even entry = address (then advance 8); odd entry = bitmap of the
    # next 63 words after the running address.
    if DT_RELR in m.dyn and DT_RELRSZ in m.dyn:
        start = m.dyn[DT_RELR]
        words = [w for (w,) in struct.iter_unpack("<Q", m.image[start:start + m.dyn[DT_RELRSZ]])]
        m.relr = expand_relr(words)


def expand_relr(words):
    """Decode packed RELR words into the list of offsets to relocate."""
    out = []
    where = 0
    for w in words:
        if not w & 1:
            out.append(w)
            where = w + 8
        else:
            bits = w >> 1
            k = 0
            while bits:
                if bits & 1:
                    out.append(where + 8 * k)
                bits >>= 1
                k += 1
            where += 63 * 8
    return out


def load_nrr_hashes(path):
    """Return the set of SHA-256 hex digests listed in an NRR file."""
    raw = open(path, "rb").read()
    if raw[:4] != b"NRR0":
        raise ValueError(f"{path}: not an NRR")
    off, cnt = struct.unpack_from("<II", raw, 0x340)
    return {raw[off + 32 * i:off + 32 * (i + 1)].hex() for i in range(cnt)}
