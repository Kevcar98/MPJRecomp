"""Analysis unit tests on hand-made encodings (no game files)."""

import struct
import unittest

from translation.analysis import decode, ehframe


class DecodeTests(unittest.TestCase):
    def test_bl_and_b(self):
        self.assertEqual(decode.bl_target(0x94000002, 0x100), 0x108)
        self.assertEqual(decode.bl_target(0x97FFFFFF, 0x100), 0xFC)
        self.assertIsNone(decode.bl_target(0x14000002, 0x100))
        self.assertEqual(decode.b_target(0x14000003, 0x100), 0x10C)

    def test_cond_branches(self):
        self.assertEqual(decode.cond_branch_target(0x54000040, 0x100), 0x108)   # b.eq +8
        self.assertEqual(decode.cond_branch_target(0xB4000060, 0x100), 0x10C)   # cbz x0, +12
        self.assertEqual(decode.cond_branch_target(0x36000040, 0x100), 0x108)   # tbz w0, #0, +8

    def test_indirect(self):
        self.assertEqual(decode.is_br(0xD61F0220), 17)
        self.assertIsNone(decode.is_br(0xD63F0220))
        self.assertEqual(decode.is_blr(0xD63F0100), 8)
        self.assertTrue(decode.is_ret(0xD65F03C0))

    def test_adr_adrp_add(self):
        self.assertEqual(decode.adr(0x10000040, 0x100), (0, 0x108))
        self.assertEqual(decode.adrp(0xB0000010, 0x1234), (16, 0x2000))
        self.assertEqual(decode.add_imm64(0x91004041), (1, 2, 0x10))
        self.assertEqual(decode.add_ext64(0x8B29C908), (8, 8, 9))       # add x8, x8, w9, sxtw #2
        self.assertEqual(decode.add_shifted64(0x8B090908), (8, 8, 9))   # add x8, x8, x9, lsl #2

    def test_udf(self):
        self.assertTrue(decode.is_udf(0x00001234))
        self.assertFalse(decode.is_udf(0))
        self.assertFalse(decode.is_udf(0xD503201F))


def build_eh(buf_size=0x400):
    """CIE @0x100 (zLR, pcrel sdata4), FDE @0x140 for [0x20, 0x60) with an
    LSDA @0x200 (two call sites, one landing pad at 0x30), hdr @0x300."""
    b = bytearray(buf_size)
    cie = 0x100
    body = struct.pack("<I", 0) + bytes([1]) + b"zLR\0" + bytes([1, 0x78, 30, 2, 0x1B, 0x1B])
    body += bytes((-len(body) - 4) % 4)
    b[cie:cie + 4 + len(body)] = struct.pack("<I", len(body)) + body
    fde = 0x140
    p = fde + 4
    rec = bytearray(struct.pack("<I", p - cie))                     # CIE pointer
    rec += struct.pack("<i", 0x20 - (p + 4))                        # pc_begin (pcrel)
    rec += struct.pack("<i", 0x40)                                  # pc_range
    rec += bytes([4])                                               # aug data length
    rec += struct.pack("<i", 0x200 - (p + len(rec)))                # LSDA (pcrel)
    rec += bytes((-len(rec)) % 4)
    b[fde:fde + 4 + len(rec)] = struct.pack("<I", len(rec)) + rec
    lsda = bytes([0xFF, 0xFF, 0x01, 8, 0, 8, 0x10, 0, 8, 4, 0, 0])
    b[0x200:0x200 + len(lsda)] = lsda
    hdr = 0x300
    h = bytes([1, 0x1B, 0x03, 0x3B]) + struct.pack("<i", 0) + struct.pack("<I", 1)
    h += struct.pack("<i", 0x20 - hdr) + struct.pack("<i", fde - hdr)
    b[hdr:hdr + len(h)] = h
    return bytes(b), hdr


class EhFrameTests(unittest.TestCase):
    def test_hdr_fde_lsda(self):
        buf, hdr = build_eh()
        fdes = ehframe.parse_eh_frame_hdr(buf, hdr)
        self.assertEqual(len(fdes), 1)
        f = fdes[0]
        self.assertEqual((f.start, f.length, f.lsda), (0x20, 0x40, 0x200))
        self.assertEqual(ehframe.landing_pads(buf, f.lsda, f.start), (0x30,))

    def test_leb128(self):
        self.assertEqual(ehframe.uleb(bytes([0xE5, 0x8E, 0x26]), 0), (624485, 3))
        self.assertEqual(ehframe.sleb(bytes([0x7F]), 0), (-1, 1))
        self.assertEqual(ehframe.sleb(bytes([0x80, 0x7F]), 0), (-128, 2))


if __name__ == "__main__":
    unittest.main()
