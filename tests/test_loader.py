"""Loader unit tests on synthetic data only (no game files).
Run: python -m unittest discover -s tests -t ."""

import unittest

from translation.loader import lz4
from translation.loader.module import expand_relr


class LZ4Tests(unittest.TestCase):
    def test_literals_only(self):
        self.assertEqual(lz4.decompress(bytes([0x30]) + b"abc", 3), b"abc")

    def test_overlapping_match(self):
        # "ab" + match(offset 2, len 6) + literal "z"
        blk = bytes([0x22]) + b"ab" + bytes([2, 0]) + bytes([0x10]) + b"z"
        self.assertEqual(lz4.decompress(blk, 9), b"ababababz")

    def test_long_literal_and_match(self):
        lit = bytes(range(20))
        # 20 literals (15 + 5), match offset 20 length 4 + 15 + 3 = 22
        blk = bytes([0xFF, 5]) + lit + bytes([20, 0, 3])
        out = lz4.decompress(blk, 42)
        self.assertEqual(out[:20], lit)
        self.assertEqual(out[20:40], lit)
        self.assertEqual(out[40:], lit[:2])

    def test_size_mismatch_raises(self):
        with self.assertRaises(ValueError):
            lz4.decompress(bytes([0x30]) + b"abc", 4)


class RelrTests(unittest.TestCase):
    def test_address_entries(self):
        self.assertEqual(expand_relr([0x1000, 0x2000]), [0x1000, 0x2000])

    def test_bitmap_follows_address(self):
        # address 0x1000, then bitmap with bits for words +0 and +2 after 0x1008
        bitmap = (0b101 << 1) | 1
        self.assertEqual(expand_relr([0x1000, bitmap]), [0x1000, 0x1008, 0x1018])

    def test_consecutive_bitmaps_advance_63_words(self):
        bm1 = (1 << 63) | 1          # bit 62 -> word 62 after base
        bm2 = (1 << 1) | 1           # bit 0 of the next 63-word window
        got = expand_relr([0x0, bm1, bm2])
        self.assertEqual(got, [0x0, 0x8 + 62 * 8, 0x8 + 63 * 8])


if __name__ == "__main__":
    unittest.main()
