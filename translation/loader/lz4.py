"""LZ4 block decompression (pure Python). NSO segments are raw LZ4 blocks."""


def decompress(src, out_size):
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
            pat = bytes(dst[start:])
            reps, rem = divmod(mlen, offset)
            dst += pat * reps + pat[:rem]
    if len(dst) != out_size:
        raise ValueError(f"LZ4: got {len(dst)} bytes, expected {out_size}")
    return bytes(dst)
