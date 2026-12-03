"""Bit-mask decoding of the few AArch64 instruction forms discovery needs.
Each function takes the 32-bit instruction word (and its address where a
PC-relative target is computed) and returns None when the word is not that
form. Encodings: Arm ARM (DDI 0487), A64 base instructions."""


def sext(v, bits):
    sign = 1 << (bits - 1)
    return (v & (sign - 1)) - (v & sign)


def bl_target(w, pc):
    """BL imm26."""
    if (w & 0xFC000000) == 0x94000000:
        return pc + sext(w & 0x3FFFFFF, 26) * 4
    return None


def b_target(w, pc):
    """B imm26 (unconditional)."""
    if (w & 0xFC000000) == 0x14000000:
        return pc + sext(w & 0x3FFFFFF, 26) * 4
    return None


def cond_branch_target(w, pc):
    """B.cond, CBZ/CBNZ (imm19), TBZ/TBNZ (imm14)."""
    if (w & 0xFF000010) == 0x54000000:
        return pc + sext((w >> 5) & 0x7FFFF, 19) * 4
    if (w & 0x7E000000) == 0x34000000:
        return pc + sext((w >> 5) & 0x7FFFF, 19) * 4
    if (w & 0x7E000000) == 0x36000000:
        return pc + sext((w >> 5) & 0x3FFF, 14) * 4
    return None


def is_br(w):
    """BR Xn -> n, else None."""
    if (w & 0xFFFFFC1F) == 0xD61F0000:
        return (w >> 5) & 31
    return None


def is_blr(w):
    if (w & 0xFFFFFC1F) == 0xD63F0000:
        return (w >> 5) & 31
    return None


def is_ret(w):
    return (w & 0xFFFFFC1F) == 0xD65F0000


def is_udf(w):
    """UDF #imm16 (the whole top half zero) - but not the all-zero word."""
    return w != 0 and (w >> 16) == 0


def adr(w, pc):
    """ADR Xd, label -> (d, target)."""
    if (w & 0x9F000000) == 0x10000000:
        imm = sext((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3), 21)
        return w & 31, pc + imm
    return None


def adrp(w, pc):
    """ADRP Xd, label -> (d, page address)."""
    if (w & 0x9F000000) == 0x90000000:
        imm = sext((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3), 21)
        return w & 31, (pc & ~0xFFF) + (imm << 12)
    return None


def add_imm64(w):
    """ADD Xd, Xn, #imm12 (shift 0) -> (d, n, imm)."""
    if (w & 0xFFC00000) == 0x91000000:
        return w & 31, (w >> 5) & 31, (w >> 10) & 0xFFF
    return None


def add_ext64(w):
    """ADD Xd, Xn, Wm/Xm, <extend> #amount (extended register) -> (d, n, m)."""
    if (w & 0xFFE00000) == 0x8B200000:
        return w & 31, (w >> 5) & 31, (w >> 16) & 31
    return None


def add_shifted64(w):
    """ADD Xd, Xn, Xm, LSL #k (shifted register) -> (d, n, m)."""
    if (w & 0xFF200000) == 0x8B000000:
        return w & 31, (w >> 5) & 31, (w >> 16) & 31
    return None
