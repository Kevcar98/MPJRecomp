/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Runtime helpers for the AArch64 forms the game uses that ssbu-recomp's lifter does not translate
 * (translation/lifter/ext.py emits calls to these). Included at the end of runtime.h, after neon.h.
 *
 * Helpers marked (WT) are ported from Witch Time runtime/rt_ext.h @ 5c2caa1 (GPL-3.0, itself from B2recomp),
 * renamed with the mpj_ prefix because ssbu-recomp's neon.h has different helpers with the same names.
 * Everything else is written here from the Arm ARM (DDI 0487) pseudocode.
 * Element-by-element, correctness first. Saturating forms do not set FPSR.QC (nothing reads it). */
#ifndef MPJ_EXT_H
#define MPJ_EXT_H

/* ---------------------------------------------------------------- saturation */
static inline uint64_t mpj_mask(int es) { return es == 3 ? ~0ull : (1ull << (8 << es)) - 1; }
static inline uint64_t mpj_sat_s(__int128 v, int es) {          /* clamp to a signed element of 8 << es bits */
    __int128 hi = (__int128)((1ull << ((8 << es) - 1)) - 1), lo = -hi - 1;
    return (uint64_t)(v > hi ? hi : v < lo ? lo : v) & mpj_mask(es);
}
static inline uint64_t mpj_sat_u(__int128 v, int es) {
    __int128 hi = (__int128)mpj_mask(es);
    return (uint64_t)(v > hi ? hi : v < 0 ? 0 : v);
}

/* ---------------------------------------------------------------- three same (integer) */
enum { MX_SHADD, MX_UHADD, MX_SRHADD, MX_URHADD, MX_SHSUB, MX_UHSUB, MX_SQADD, MX_UQADD, MX_SQSUB, MX_UQSUB,
       MX_SQSHL, MX_UQSHL, MX_SRSHL, MX_URSHL, MX_SQRSHL, MX_UQRSHL, MX_SABD, MX_UABD, MX_SABA, MX_UABA,
       MX_MLA, MX_MLS, MX_SQDMULH, MX_SQRDMULH };

/* Shift x (an es element; signed unless u) by the signed low byte of y: left if >= 0, else right.
 * round: add 1 << (r - 1) before a right shift; sat: saturate left shifts. (Logic follows WT shl_reg.) */
static inline uint64_t mpj_shl_reg(uint64_t x, int8_t sh, int es, int u, int round, int sat) {
    int bits = 8 << es;
    __int128 v = u ? (__int128)x : (__int128)vsext(x, es);
    if (sh >= 0) {
        if (sat) {
            if (v == 0) return 0;
            if (sh >= bits) return u ? mpj_mask(es) : mpj_sat_s(v > 0 ? ((__int128)1 << 100) : -((__int128)1 << 100), es);
            __int128 r = v << sh;
            return u ? mpj_sat_u(r, es) : mpj_sat_s(r, es);
        }
        return sh >= bits ? 0 : (uint64_t)(v << sh) & mpj_mask(es);
    }
    int r = -sh;
    if (r > bits) r = bits + 1;
    if (round) v += (__int128)1 << (r - 1);
    v >>= r;
    if (sat) return u ? mpj_sat_u(v, es) : mpj_sat_s(v, es);   /* only a rounding carry can overflow */
    return (uint64_t)v & mpj_mask(es);
}

static inline void mpj_i3(V128 *d, const V128 *n, const V128 *m, int op, int es, int count) {
    V128 r; vzero(&r);
    int bits = 8 << es;
    for (int i = 0; i < count; i++) {
        uint64_t x = vget(n, es, i), y = vget(m, es, i), z = 0;
        __int128 sx = vsext(x, es), sy = vsext(y, es), ux = x, uy = y;
        switch (op) {
        case MX_SHADD: z = (uint64_t)((sx + sy) >> 1); break;
        case MX_UHADD: z = (uint64_t)((ux + uy) >> 1); break;
        case MX_SRHADD: z = (uint64_t)((sx + sy + 1) >> 1); break;
        case MX_URHADD: z = (uint64_t)((ux + uy + 1) >> 1); break;
        case MX_SHSUB: z = (uint64_t)((sx - sy) >> 1); break;
        case MX_UHSUB: z = (uint64_t)((ux - uy) >> 1); break;
        case MX_SQADD: z = mpj_sat_s(sx + sy, es); break;
        case MX_UQADD: z = mpj_sat_u(ux + uy, es); break;
        case MX_SQSUB: z = mpj_sat_s(sx - sy, es); break;
        case MX_UQSUB: z = mpj_sat_u(ux - uy, es); break;
        case MX_SQSHL: z = mpj_shl_reg(x, (int8_t)y, es, 0, 0, 1); break;
        case MX_UQSHL: z = mpj_shl_reg(x, (int8_t)y, es, 1, 0, 1); break;
        case MX_SRSHL: z = mpj_shl_reg(x, (int8_t)y, es, 0, 1, 0); break;
        case MX_URSHL: z = mpj_shl_reg(x, (int8_t)y, es, 1, 1, 0); break;
        case MX_SQRSHL: z = mpj_shl_reg(x, (int8_t)y, es, 0, 1, 1); break;
        case MX_UQRSHL: z = mpj_shl_reg(x, (int8_t)y, es, 1, 1, 1); break;
        case MX_SABD: z = (uint64_t)(sx > sy ? sx - sy : sy - sx); break;
        case MX_UABD: z = (uint64_t)(ux > uy ? ux - uy : uy - ux); break;
        case MX_SABA: z = vget(d, es, i) + (uint64_t)(sx > sy ? sx - sy : sy - sx); break;
        case MX_UABA: z = vget(d, es, i) + (uint64_t)(ux > uy ? ux - uy : uy - ux); break;
        case MX_MLA: z = vget(d, es, i) + x * y; break;
        case MX_MLS: z = vget(d, es, i) - x * y; break;
        case MX_SQDMULH: z = mpj_sat_s((2 * sx * sy) >> bits, es); break;
        case MX_SQRDMULH: z = mpj_sat_s((2 * sx * sy + ((__int128)1 << (bits - 1))) >> bits, es); break;
        }
        vset(&r, es, i, z & mpj_mask(es));
    }
    *d = r;
}

/* ---------------------------------------------------------------- three different (long / wide) */
enum { ML_ADDL, ML_ADDW, ML_SUBL, ML_SUBW, ML_ABAL = 5, ML_ABDL = 7, ML_MLAL = 8, ML_MLSL = 10, ML_MULL = 12 };
/* op = the instruction's opcode field; es = narrow element size; q = 1 reads the upper halves ("2" forms). */
static inline void mpj_long3(V128 *d, const V128 *n, const V128 *m, int op, int es, int u, int q) {
    V128 r = *d;
    int cnt = 8 >> es;
    for (int i = 0; i < cnt; i++) {
        uint64_t bm = vget(m, es, i + q * cnt);
        __int128 b = u ? (__int128)bm : (__int128)vsext(bm, es), a;
        if (op == ML_ADDW || op == ML_SUBW) a = (__int128)vget(n, es + 1, i);
        else { uint64_t an = vget(n, es, i + q * cnt); a = u ? (__int128)an : (__int128)vsext(an, es); }
        uint64_t acc = vget(d, es + 1, i), z;
        switch (op) {
        case ML_ADDL: case ML_ADDW: z = (uint64_t)(a + b); break;
        case ML_SUBL: case ML_SUBW: z = (uint64_t)(a - b); break;
        case ML_ABDL: z = (uint64_t)(a > b ? a - b : b - a); break;
        case ML_ABAL: z = acc + (uint64_t)(a > b ? a - b : b - a); break;
        case ML_MLAL: z = acc + (uint64_t)(a * b); break;
        case ML_MLSL: z = acc - (uint64_t)(a * b); break;
        default: z = (uint64_t)(a * b); break;               /* ML_MULL */
        }
        vset(&r, es + 1, i, z);
    }
    *d = r;
}

/* PMULL / PMULL2: polynomial (carry-less) multiply. es 0: 8x8 -> 16 bits per lane; es 3: 64x64 -> 128 bits. */
static inline void mpj_pmull(V128 *d, const V128 *n, const V128 *m, int es, int q) {
    V128 r;
    if (es == 3) {
        uint64_t a = n->d[q], b = m->d[q];
        unsigned __int128 acc = 0;
        for (int i = 0; i < 64; i++)
            if ((b >> i) & 1) acc ^= (unsigned __int128)a << i;
        r.d[0] = (uint64_t)acc; r.d[1] = (uint64_t)(acc >> 64);
    } else {
        for (int i = 0; i < 8; i++) {
            uint32_t a = n->b[i + 8 * q], b = m->b[i + 8 * q], acc = 0;
            for (int k = 0; k < 8; k++)
                if ((b >> k) & 1) acc ^= a << k;
            r.h[i] = (uint16_t)acc;
        }
    }
    *d = r;
}

/* ---------------------------------------------------------------- by element (integer) */
/* MUL (0), MLA (1), MLS (2), SQDMULH (3), SQRDMULH (4); y = the selected element of m.
 * (WT v_ielem, with the doubling product done in 128 bits: WT's int64 version overflows when both 32-bit
 *  operands are INT32_MIN.) */
static inline void mpj_ielem(V128 *d, const V128 *n, uint64_t y, int op, int es, int count) {
    V128 r; vzero(&r);
    int bits = 8 << es;
    __int128 sy = vsext(y, es);
    for (int i = 0; i < count; i++) {
        uint64_t x = vget(n, es, i), z;
        if (op == 0) z = x * y;
        else if (op == 1) z = vget(d, es, i) + x * y;
        else if (op == 2) z = vget(d, es, i) - x * y;
        else {
            __int128 p = 2 * (__int128)vsext(x, es) * sy + (op == 4 ? (__int128)1 << (bits - 1) : 0);
            z = mpj_sat_s(p >> bits, es);
        }
        vset(&r, es, i, z & mpj_mask(es));
    }
    *d = r;
}
/* {S,U}MULL / {S,U}MLAL / {S,U}MLSL by element (op as mpj_long3: ML_MULL, ML_MLAL, ML_MLSL). */
static inline void mpj_lelem(V128 *d, const V128 *n, uint64_t y, int op, int es, int u, int q) {
    V128 r = *d;
    int cnt = 8 >> es;
    __int128 b = u ? (__int128)y : (__int128)vsext(y, es);
    for (int i = 0; i < cnt; i++) {
        uint64_t an = vget(n, es, i + q * cnt);
        __int128 a = u ? (__int128)an : (__int128)vsext(an, es);
        uint64_t acc = vget(d, es + 1, i);
        uint64_t p = (uint64_t)(a * b);
        vset(&r, es + 1, i, op == ML_MLAL ? acc + p : op == ML_MLSL ? acc - p : p);
    }
    *d = r;
}

/* ---------------------------------------------------------------- two-register miscellaneous */
/* SQXTN / UQXTN / SQXTUN{2} (src_u: source unsigned; dst_u: saturate to unsigned). (WT v_qxtn, generalised.) */
static inline void mpj_qxtn(V128 *d, const V128 *n, int es, int q, int src_u, int dst_u, int scalar) {
    V128 r = *d;
    int cnt = scalar ? 1 : 8 >> es;
    if (scalar) vzero(&r);
    else if (!q) r.d[1] = 0;
    for (int i = 0; i < cnt; i++) {
        uint64_t x = vget(n, es + 1, i);
        __int128 v = src_u ? (__int128)x : (__int128)vsext(x, es + 1);
        vset(&r, es, i + (scalar ? 0 : q * cnt), dst_u ? mpj_sat_u(v, es) : mpj_sat_s(v, es));
    }
    *d = r;
}
/* SQABS / SQNEG (neg = 1). */
static inline void mpj_sqabsneg(V128 *d, const V128 *n, int es, int neg, int count) {
    V128 r; vzero(&r);
    for (int i = 0; i < count; i++) {
        __int128 v = vsext(vget(n, es, i), es);
        vset(&r, es, i, mpj_sat_s(neg ? -v : (v < 0 ? -v : v), es));
    }
    *d = r;
}
/* CLZ (vector). */
static inline void mpj_clz(V128 *d, const V128 *n, int es, int count) {
    V128 r; vzero(&r);
    int bits = 8 << es;
    for (int i = 0; i < count; i++) {
        uint64_t x = vget(n, es, i), z = 0;
        while (z < (uint64_t)bits && !((x >> (bits - 1 - z)) & 1)) z++;
        vset(&r, es, i, z);
    }
    *d = r;
}
/* REV16 (container 1), REV32 (2): reverse elements of size es within each container of 8 << container bits. */
static inline void mpj_rev(V128 *d, const V128 *n, int es, int container, int q) {
    V128 r; vzero(&r);
    int per = 1 << (container - es), total = (q ? 16 : 8) >> es;
    for (int i = 0; i < total; i++) {
        int base = i - i % per;
        vset(&r, es, i, vget(n, es, base + (per - 1 - i % per)));
    }
    *d = r;
}
/* SHLL / SHLL2: widen each element and shift left by its size. */
static inline void mpj_shll(V128 *d, const V128 *n, int es, int q) {
    V128 r;
    int cnt = 8 >> es;
    for (int i = 0; i < cnt; i++) vset(&r, es + 1, i, vget(n, es, i + q * cnt) << (8 << es));
    *d = r;
}
/* FRINTN (0), FRINTM (1), FRINTP (2), FRINTZ (3), FRINTA (4), FRINTX/FRINTI (5: current mode = nearest). (WT v_frint) */
static inline void mpj_frint(V128 *d, const V128 *n, int mode, int dbl, int count) {
    V128 r; vzero(&r);
    for (int i = 0; i < count; i++) {
        double x = dbl ? n->df[i] : (double)n->f[i];
        double y = (mode == 0 || mode == 5) ? nearbyint(x) : mode == 1 ? floor(x) : mode == 2 ? ceil(x) : mode == 3 ? trunc(x) : round(x);
        if (dbl) r.df[i] = y; else r.f[i] = (float)y;      /* NaN in -> the same NaN, quieted; frint never makes one */
    }
    *d = r;
}
/* FCVTAS / FCVTAU (and N/M/P with mode as mpj_frint), saturating; NaN gives 0. (WT v_fcvta, generalised) */
static inline void mpj_fcvt_round(V128 *d, const V128 *n, int mode, int dbl, int u, int count) {
    V128 r; vzero(&r);
    for (int i = 0; i < count; i++) {
        double x0 = dbl ? n->df[i] : (double)n->f[i];
        double x = mode == 0 ? nearbyint(x0) : mode == 1 ? floor(x0) : mode == 2 ? ceil(x0) : mode == 3 ? trunc(x0) : round(x0);
        uint64_t y;
        if (x != x) y = 0;
        else if (dbl) {
            if (u) y = x <= 0.0 ? 0 : x >= 18446744073709551616.0 ? ~0ull : (uint64_t)x;
            else y = (uint64_t)(x >= 9223372036854775808.0 ? INT64_MAX : x < -9223372036854775808.0 ? INT64_MIN : (int64_t)x);
        } else {
            if (u) y = x <= 0.0 ? 0 : x >= 4294967296.0 ? 0xffffffffull : (uint64_t)x;
            else y = (uint32_t)(x >= 2147483648.0 ? INT32_MAX : x <= -2147483649.0 ? INT32_MIN : (int32_t)x);
        }
        vset(&r, dbl ? 3 : 2, i, y);
    }
    *d = r;
}

/* ---------------------------------------------------------------- FP pairwise */
/* FMAXP / FMINP / FMAXNMP / FMINNMP (vector): op is neon.h F_MAX / F_MIN / F_MAXNM / F_MINNM. */
static inline void mpj_fpair(V128 *d, const V128 *pn, const V128 *pm, int op, int dbl, int q) {
    V128 a = *pn, b = *pm, r; vzero(&r);
    uint64_t mk; uint32_t mk32; int is_mask = 0;
    if (dbl) {
        r.df[0] = f3d(op, 0, a.df[0], a.df[1], &mk, &is_mask);
        r.df[1] = f3d(op, 0, b.df[0], b.df[1], &mk, &is_mask);
    } else {
        int half = q ? 2 : 1;
        for (int i = 0; i < half; i++) {
            r.f[i] = f3s(op, 0, a.f[2 * i], a.f[2 * i + 1], &mk32, &is_mask);
            r.f[half + i] = f3s(op, 0, b.f[2 * i], b.f[2 * i + 1], &mk32, &is_mask);
        }
    }
    *d = r;
}

/* ---------------------------------------------------------------- shifts by immediate */
/* SQSHRN / SQRSHRN / SQSHRUN / SQRSHRUN / UQSHRN / UQRSHRN {2}: 2x-wide source (signed unless src_u), shift right,
 * saturate to es (unsigned if dst_u). (WT v_sqshrn, generalised.) */
static inline void mpj_qshrn(V128 *d, const V128 *n, int sh, int es, int q, int round, int src_u, int dst_u, int scalar) {
    V128 r = *d;
    int cnt = scalar ? 1 : 8 >> es;
    if (scalar) vzero(&r);
    else if (!q) r.d[1] = 0;
    for (int i = 0; i < cnt; i++) {
        uint64_t x = vget(n, es + 1, i);
        __int128 v = src_u ? (__int128)x : (__int128)vsext(x, es + 1);
        if (round) v += (__int128)1 << (sh - 1);
        v >>= sh;
        vset(&r, es, i + (scalar ? 0 : q * cnt), dst_u ? mpj_sat_u(v, es) : mpj_sat_s(v, es));
    }
    *d = r;
}
/* FCVTZS / FCVTZU, fixed-point (fbits). (WT v_fcvtz_fix) */
static inline void mpj_fcvtz_fix(V128 *d, const V128 *n, int fbits, int dbl, int u, int count) {
    V128 r; vzero(&r);
    double scale = ldexp(1.0, fbits);
    for (int i = 0; i < count; i++) {
        double x = (dbl ? n->df[i] : (double)n->f[i]) * scale;
        uint64_t y;
        if (x != x) y = 0;
        else if (dbl) {
            if (u) y = x <= 0.0 ? 0 : x >= 18446744073709551616.0 ? ~0ull : (uint64_t)x;
            else y = (uint64_t)(x >= 9223372036854775808.0 ? INT64_MAX : x < -9223372036854775808.0 ? INT64_MIN : (int64_t)x);
        } else {
            if (u) y = x <= 0.0 ? 0 : x >= 4294967296.0 ? 0xffffffffull : (uint64_t)x;
            else y = (uint32_t)(x >= 2147483648.0 ? INT32_MAX : x <= -2147483649.0 ? INT32_MIN : (int32_t)x);
        }
        vset(&r, dbl ? 3 : 2, i, y);
    }
    *d = r;
}
/* SCVTF / UCVTF, fixed-point (fbits). Integer -> FP rounds to nearest; the power-of-two scaling is exact. */
static inline void mpj_cvtf_fix(V128 *d, const V128 *n, int fbits, int dbl, int u, int count) {
    V128 r; vzero(&r);
    for (int i = 0; i < count; i++) {
        if (dbl) { uint64_t x = n->d[i]; double v = u ? (double)x : (double)(int64_t)x; r.df[i] = ldexp(v, -fbits); }
        else { uint32_t x = n->w[i]; float v = u ? (float)x : (float)(int32_t)x; r.f[i] = ldexpf(v, -fbits); }
    }
    *d = r;
}

/* ---------------------------------------------------------------- crypto: AES */
static uint8_t mpj_aes_sbox[256], mpj_aes_isbox[256];
static int mpj_aes_ready;
static inline uint8_t mpj_gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) { if (b & 1) p ^= a; uint8_t hi = a & 0x80; a <<= 1; if (hi) a ^= 0x1b; b >>= 1; }
    return p;
}
static inline void mpj_aes_init(void) {
    if (mpj_aes_ready) return;
    for (int x = 0; x < 256; x++) {
        uint8_t inv = 0;
        if (x) for (int y = 1; y < 256; y++) if (mpj_gmul((uint8_t)x, (uint8_t)y) == 1) { inv = (uint8_t)y; break; }
        uint8_t s = inv;
        for (int k = 1; k < 5; k++) s ^= (uint8_t)((inv << k) | (inv >> (8 - k)));
        s ^= 0x63;
        mpj_aes_sbox[x] = s;
        mpj_aes_isbox[s] = (uint8_t)x;
    }
    mpj_aes_ready = 1;
}
/* AESE (dec 0) / AESD (dec 1): AddRoundKey (xor), (Inv)ShiftRows, (Inv)SubBytes. */
static inline void mpj_aes_round(V128 *d, const V128 *n, int dec) {
    mpj_aes_init();
    uint8_t s[16], r[16];
    for (int i = 0; i < 16; i++) s[i] = d->b[i] ^ n->b[i];
    for (int i = 0; i < 16; i++) r[i] = s[(i * (dec ? 13 : 5)) & 15];
    for (int i = 0; i < 16; i++) d->b[i] = dec ? mpj_aes_isbox[r[i]] : mpj_aes_sbox[r[i]];
}
/* AESMC (inv 0) / AESIMC (inv 1). */
static inline void mpj_aes_mix(V128 *d, const V128 *n, int inv) {
    V128 r;
    for (int c = 0; c < 4; c++) {
        const uint8_t *a = &n->b[4 * c];
        for (int row = 0; row < 4; row++) {
            static const uint8_t fw[4] = {2, 3, 1, 1}, bw[4] = {14, 11, 13, 9};
            const uint8_t *k = inv ? bw : fw;
            r.b[4 * c + row] = mpj_gmul(a[row], k[0]) ^ mpj_gmul(a[(row + 1) & 3], k[1]) ^
                               mpj_gmul(a[(row + 2) & 3], k[2]) ^ mpj_gmul(a[(row + 3) & 3], k[3]);
        }
    }
    *d = r;
}

/* ---------------------------------------------------------------- crypto: SHA-1 / SHA-256 */
static inline uint32_t mpj_rol(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }
static inline uint32_t mpj_ror(uint32_t x, int k) { return (x >> k) | (x << (32 - k)); }
/* SHA1C (f 0: choose), SHA1P (1: parity), SHA1M (2: majority): Qd, Sn, Vm.4S. */
static inline void mpj_sha1hash(V128 *d, uint32_t y, const V128 *w, int f) {
    uint32_t x[4] = {d->w[0], d->w[1], d->w[2], d->w[3]};
    for (int e = 0; e < 4; e++) {
        uint32_t t = f == 0 ? ((x[2] ^ x[3]) & x[1]) ^ x[3] : f == 1 ? x[1] ^ x[2] ^ x[3]
                                                            : (x[1] & x[2]) | ((x[1] | x[2]) & x[3]);
        y = y + mpj_rol(x[0], 5) + t + w->w[e];
        x[1] = mpj_rol(x[1], 30);
        uint32_t top = x[3];                              /* <Y, X> = ROL(Y : X, 32) */
        x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = y; y = top;
    }
    d->w[0] = x[0]; d->w[1] = x[1]; d->w[2] = x[2]; d->w[3] = x[3];
}
static inline void mpj_sha1su0(V128 *d, const V128 *n, const V128 *m) {
    V128 r; r.d[0] = d->d[1]; r.d[1] = n->d[0];
    r.d[0] ^= d->d[0] ^ m->d[0]; r.d[1] ^= d->d[1] ^ m->d[1];
    *d = r;
}
static inline void mpj_sha1su1(V128 *d, const V128 *n) {
    uint32_t t[4] = {d->w[0] ^ n->w[1], d->w[1] ^ n->w[2], d->w[2] ^ n->w[3], d->w[3]};
    d->w[0] = mpj_rol(t[0], 1); d->w[1] = mpj_rol(t[1], 1); d->w[2] = mpj_rol(t[2], 1);
    d->w[3] = mpj_rol(t[3], 1) ^ mpj_rol(t[0], 2);
}
/* SHA256H (part1 1: result X into d) / SHA256H2 (part1 0: X = n, Y = d, result Y into d). */
static inline void mpj_sha256hash(V128 *d, const V128 *n, const V128 *w, int part1) {
    uint32_t x[4], y[4];
    const V128 *xs = part1 ? d : n, *ys = part1 ? n : d;
    for (int i = 0; i < 4; i++) { x[i] = xs->w[i]; y[i] = ys->w[i]; }
    for (int e = 0; e < 4; e++) {
        uint32_t chs = (((y[1] ^ y[2]) & y[0]) ^ y[2]);
        uint32_t maj = (x[0] & x[1]) | ((x[0] | x[1]) & x[2]);
        uint32_t s1 = mpj_ror(y[0], 6) ^ mpj_ror(y[0], 11) ^ mpj_ror(y[0], 25);
        uint32_t s0 = mpj_ror(x[0], 2) ^ mpj_ror(x[0], 13) ^ mpj_ror(x[0], 22);
        uint32_t t = y[3] + s1 + chs + w->w[e];
        x[3] = t + x[3];
        y[3] = t + s0 + maj;
        uint32_t xt = x[3], yt = y[3];                    /* <Y, X> = ROL(Y : X, 32) */
        x[3] = x[2]; x[2] = x[1]; x[1] = x[0]; x[0] = yt;
        y[3] = y[2]; y[2] = y[1]; y[1] = y[0]; y[0] = xt;
    }
    for (int i = 0; i < 4; i++) d->w[i] = part1 ? x[i] : y[i];
}
static inline void mpj_sha256su0(V128 *d, const V128 *n) {
    uint32_t t[4] = {d->w[1], d->w[2], d->w[3], n->w[0]};
    for (int e = 0; e < 4; e++) d->w[e] += mpj_ror(t[e], 7) ^ mpj_ror(t[e], 18) ^ (t[e] >> 3);
}
static inline void mpj_sha256su1(V128 *d, const V128 *n, const V128 *m) {
    uint32_t t0[4] = {n->w[1], n->w[2], n->w[3], m->w[0]};
    uint32_t r[4];
    for (int e = 0; e < 4; e++) {
        uint32_t elt = e < 2 ? m->w[2 + e] : r[e - 2];
        elt = mpj_ror(elt, 17) ^ mpj_ror(elt, 19) ^ (elt >> 10);
        r[e] = elt + d->w[e] + t0[e];
    }
    for (int e = 0; e < 4; e++) d->w[e] = r[e];
}

/* ---------------------------------------------------------------- system */
#define MPJ_CTR_EL0 0x8444C004ull      /* Cortex-A57 (the Switch's CPU): 64-byte lines, IminLine 4, DminLine 4 */
uint64_t host_cntpct(void);           /* system layer: CNTPCT_EL0 at the Switch's 19.2 MHz */

#endif
