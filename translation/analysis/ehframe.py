"""Parse .eh_frame_hdr, the FDEs/CIEs it points to, and LSDAs
(.gcc_except_table) for landing pads. All addresses are module offsets
(base 0), matching the loader's Module.image."""

import struct
from dataclasses import dataclass

DW_EH_PE_omit = 0xFF


class EhError(ValueError):
    pass


def uleb(buf, o):
    r = s = 0
    while True:
        b = buf[o]
        o += 1
        r |= (b & 0x7F) << s
        s += 7
        if not b & 0x80:
            return r, o


def sleb(buf, o):
    r = s = 0
    while True:
        b = buf[o]
        o += 1
        r |= (b & 0x7F) << s
        s += 7
        if not b & 0x80:
            if b & 0x40:
                r -= 1 << s
            return r, o


def read_encoded(buf, o, enc, datarel_base=0):
    """Read a DW_EH_PE-encoded value at offset o. Returns (value, new_o).
    pcrel is relative to o; datarel to datarel_base. Indirect is rejected."""
    if enc == DW_EH_PE_omit:
        return None, o
    if enc & 0x80:
        raise EhError(f"indirect encoding {enc:#x} not supported")
    fmt, app = enc & 0x0F, enc & 0x70
    start = o
    if fmt == 0x00 or fmt == 0x04:
        v = struct.unpack_from("<Q", buf, o)[0]; o += 8
    elif fmt == 0x01:
        v, o = uleb(buf, o)
    elif fmt == 0x02:
        v = struct.unpack_from("<H", buf, o)[0]; o += 2
    elif fmt == 0x03:
        v = struct.unpack_from("<I", buf, o)[0]; o += 4
    elif fmt == 0x09:
        v, o = sleb(buf, o)
    elif fmt == 0x0A:
        v = struct.unpack_from("<h", buf, o)[0]; o += 2
    elif fmt == 0x0B:
        v = struct.unpack_from("<i", buf, o)[0]; o += 4
    elif fmt == 0x0C:
        v = struct.unpack_from("<q", buf, o)[0]; o += 8
    else:
        raise EhError(f"unknown pointer format {enc:#x}")
    if app == 0x10:
        v += start
    elif app == 0x30:
        v += datarel_base
    elif app != 0x00:
        raise EhError(f"unsupported pointer application {enc:#x}")
    return v & 0xFFFFFFFFFFFFFFFF, o


@dataclass
class Fde:
    start: int
    length: int
    lsda: int          # 0 if none
    landing_pads: tuple = ()


def parse_cie(buf, o):
    """Return (fde_encoding, lsda_encoding) for the CIE at offset o."""
    length = struct.unpack_from("<I", buf, o)[0]
    if length == 0xFFFFFFFF:
        raise EhError("64-bit DWARF CIE not supported")
    p = o + 4
    cie_id = struct.unpack_from("<I", buf, p)[0]
    if cie_id != 0:
        raise EhError(f"not a CIE at {o:#x}")
    p += 4
    version = buf[p]; p += 1
    end = buf.index(b"\0", p)
    aug = buf[p:end].decode("ascii")
    p = end + 1
    _, p = uleb(buf, p)        # code alignment
    _, p = sleb(buf, p)        # data alignment
    if version == 1:
        p += 1                 # return register (byte)
    else:
        _, p = uleb(buf, p)
    fde_enc, lsda_enc = 0x00, DW_EH_PE_omit
    if aug.startswith("z"):
        _, p = uleb(buf, p)    # augmentation length
        for ch in aug[1:]:
            if ch == "R":
                fde_enc = buf[p]; p += 1
            elif ch == "L":
                lsda_enc = buf[p]; p += 1
            elif ch == "P":
                penc = buf[p]; p += 1
                _, p = read_encoded(buf, p, penc & 0x7F)  # personality (indirect bit ignored)
            elif ch in "SB":
                pass
            else:
                raise EhError(f"unknown augmentation {aug!r}")
    return fde_enc, lsda_enc


def parse_fde(buf, o, cie_cache):
    """FDE at offset o -> Fde (start, length, lsda)."""
    length = struct.unpack_from("<I", buf, o)[0]
    if length == 0xFFFFFFFF:
        raise EhError("64-bit DWARF FDE not supported")
    p = o + 4
    cie_ptr = struct.unpack_from("<I", buf, p)[0]
    cie = p - cie_ptr
    if cie not in cie_cache:
        cie_cache[cie] = parse_cie(buf, cie)
    fde_enc, lsda_enc = cie_cache[cie]
    p += 4
    start, p = read_encoded(buf, p, fde_enc)
    rng, p = read_encoded(buf, p, fde_enc & 0x0F)   # range: same format, absolute
    lsda = 0
    if lsda_enc != DW_EH_PE_omit:
        _, p2 = uleb(buf, p)   # augmentation data length
        v, _ = read_encoded(buf, p2, lsda_enc)
        lsda = v or 0
    return Fde(start, rng, lsda)


def parse_eh_frame_hdr(buf, hdr):
    """Return a list of Fde from the .eh_frame_hdr at offset hdr."""
    version, ptr_enc, cnt_enc, tbl_enc = buf[hdr:hdr + 4]
    if version != 1:
        raise EhError(f"eh_frame_hdr version {version}")
    p = hdr + 4
    _, p = read_encoded(buf, p, ptr_enc, hdr)
    count, p = read_encoded(buf, p, cnt_enc, hdr)
    out, cache = [], {}
    for _ in range(count):
        loc, p = read_encoded(buf, p, tbl_enc, hdr)
        fde_off, p = read_encoded(buf, p, tbl_enc, hdr)
        f = parse_fde(buf, fde_off, cache)
        if f.start != loc:
            raise EhError(f"table says {loc:#x}, FDE says {f.start:#x}")
        out.append(f)
    return out


def landing_pads(buf, lsda, func_start):
    """Landing pad addresses listed in the LSDA (.gcc_except_table) at lsda."""
    p = lsda
    lpstart_enc = buf[p]; p += 1
    lpstart = func_start
    if lpstart_enc != DW_EH_PE_omit:
        lpstart, p = read_encoded(buf, p, lpstart_enc)
    ttype_enc = buf[p]; p += 1
    if ttype_enc != DW_EH_PE_omit:
        _, p = uleb(buf, p)
    cs_enc = buf[p]; p += 1
    cs_len, p = uleb(buf, p)
    end = p + cs_len
    pads = []
    while p < end:
        _, p = read_encoded(buf, p, cs_enc & 0x0F)   # call-site start
        _, p = read_encoded(buf, p, cs_enc & 0x0F)   # call-site length
        lp, p = read_encoded(buf, p, cs_enc & 0x0F)  # landing pad
        _, p = uleb(buf, p)                          # action
        if lp:
            pads.append(lpstart + lp)
    return tuple(sorted(set(pads)))
