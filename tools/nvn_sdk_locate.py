"""Locate in the player's sdk what graphics/wt/nvn_sdk.c needs (M7 step 4), printing names and offsets only.

  python -m tools.nvn_sdk_locate --dump <dump> [--explore]

Finds:
  - NVN entry points by name, from a {name pointer, function pointer} proc table if the sdk has one. The game's sdk
    has none (its proc names, stored without the "nvn" prefix, are only reached from code): there
    graphics/compat/nvn_sdk_mpj.c asks the SDK's own nvnDeviceGetProcAddress at start-up instead.
  - vtables by their C++ typeinfo names (Itanium ABI: vtable = offset-to-top, typeinfo, methods...;
    typeinfo = class-type-info vtable + 16, name pointer)
--explore lists candidate typeinfo names and strings for the GPU objects (to choose the exact names).
No game bytes are printed.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from translation.loader import module  # noqa: E402

R_AARCH64_RELATIVE = 1027

PROCS = ["nvnTextureBuilderGetRawStorageClass", "nvnTextureBuilderGetSparseTileLayout",
         "nvnTextureBuilderGetStorageAlignment", "nvnTextureBuilderGetStorageClass",
         "nvnTextureBuilderGetStorageSize", "nvnTextureGetRawStorageClass", "nvnTextureGetSparseTileLayout",
         "nvnTextureGetStorageClass", "nvnTextureGetStorageSize",
         "nvnTextureInitialize", "nvnTextureBuilderSetFormat", "nvnDeviceGetProcAddress", "nvnBootstrapLoader"]


def relocated(m):
    """sdk image at base 0 with its RELATIVE / RELR relocations applied (internal pointers become offsets)."""
    img = bytearray(m.image)
    for r in m.rela:
        if r.type == R_AARCH64_RELATIVE and r.offset + 8 <= len(img):
            struct.pack_into("<Q", img, r.offset, r.addend & 0xFFFFFFFFFFFFFFFF)
    for off in m.relr:
        if off + 8 <= len(img):
            v = struct.unpack_from("<Q", img, off)[0]
            struct.pack_into("<Q", img, off, v)          # base 0: value already the offset
    return bytes(img)


def seg(m, name):
    for n, off, size in m.segments:
        if n == name:
            return off, off + size
    raise KeyError(name)


def find_cstr(img, s, lo, hi):
    """offsets of NUL-terminated occurrences of s in [lo, hi)"""
    out, b = [], s.encode() + b"\0"
    i = img.find(b, lo, hi)
    while i >= 0:
        if i == 0 or img[i - 1] == 0:
            out.append(i)
        i = img.find(b, i + 1, hi)
    return out


def words_equal(img, value, lo, hi):
    out, pat = [], struct.pack("<Q", value)
    i = img.find(pat, lo, hi)
    while i >= 0:
        if i % 8 == 0:
            out.append(i)
        i = img.find(pat, i + 1, hi)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dump", required=True)
    ap.add_argument("--explore", action="store_true")
    a = ap.parse_args()
    m = module.load_nso(os.path.join(a.dump, "exefs", "sdk"), "sdk")
    img = relocated(m)
    t0, t1 = seg(m, "text")
    r0, r1 = seg(m, "ro")
    d0, d1 = seg(m, "data")
    print(f"sdk: text 0x{t0:x}-0x{t1:x} ro 0x{r0:x}-0x{r1:x} data 0x{d0:x}-0x{d1:x}")

    print("-- NVN proc table")
    for name in PROCS:
        hits = []
        for s in find_cstr(img, name, r0, r1) + find_cstr(img, name[3:], r0, r1):   # the table drops the "nvn" prefix
            for w in words_equal(img, s, r0, d1):
                fn = struct.unpack_from("<Q", img, w + 8)[0]
                if t0 <= fn < t1:
                    hits.append((w, fn))
        if not hits:
            hits = [("symbol", s.value) for s in m.symbols if s.name == name and s.defined]
        print(f"{name:45s} " + (", ".join(f"entry at {w if isinstance(w, str) else hex(w)} -> fn 0x{fn:x}" for w, fn in hits) or "NOT FOUND"))

    if a.explore:
        print("-- strings with GPU object names (ro)")
        for key in [b"HwHal", b"GM200", b"NvRmNvgpuDevice", b"NvRmGpuDevice", b"NVIDIA Tegra", b"Nintendo Switch"]:
            i = img.find(key, r0, r1)
            seen = 0
            while i >= 0 and seen < 12:
                st = i
                while st > r0 and img[st - 1] != 0:
                    st -= 1
                en = img.find(b"\0", i, r1)
                text = img[st:en].decode("ascii", "replace")
                refs = words_equal(img, st, r0, d1)
                print(f"  0x{st:x} {text[:110]!r} refs {len(refs)}" + (f" first 0x{refs[0]:x}" if refs else ""))
                seen += 1
                i = img.find(key, en, r1)


if __name__ == "__main__":
    main()
