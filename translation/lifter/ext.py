# SPDX-License-Identifier: GPL-3.0-or-later
"""[mpj] AArch64 forms the game uses that ssbu-recomp's recomp.py does not translate.

recomp.Fn.lift calls lift() here when the upstream decoder raises Unimpl. Every
form is decoded from its Arm ARM (DDI 0487) encoding; the C helpers are in
system/include/mpj_ext.h. Structure the single-lane LD2..LD4 / LDnR and the
ORR/BIC immediate code follow Witch Time's recomp.py @ 5c2caa1 (GPL-3.0).
Returns a C statement, or None to keep upstream's Unimpl.
"""

import recomp
from recomp import SET, X, XS, bits


def V(n):
    return "&c->v[%d]" % n


def lift(fn, w, pc, reason):
    t = _undefined(w, pc)
    if t is not None:
        # A non-instruction word right after a BL is never executed on hardware: the callee does not come back
        # there. rtld+0x16fc relies on this (`mov x0, x30; bl helper; <data>` with the helper ending in
        # `mov x30, x0; ret`, i.e. returning straight to our caller). In lifted code the helper returns to us,
        # so continue as the hardware does: return to our caller. For `bl abort; udf` nothing changes.
        if pc - 4 >= fn.entry and (recomp.word(pc - 4) & 0xFC000000) == 0x94000000:
            return 'return;   /* [mpj] data after a call that does not return here */'
        return t
    for f in (_system, _ldst_single, _modimm, _crypto, _three_same, _fp_pair, _three_diff, _two_misc,
              _by_element, _shift_imm):
        r = f(w)
        if r is not None:
            return r
    return None


# ---------------------------------------------------------------- undefined encodings
def _undefined(w, pc):
    """Encodings that raise an undefined-instruction exception on the Switch's Cortex-A57 (ARMv8.0):
    UDF and the unallocated op0 groups 0001 / 0011 (the game's one-word trap functions hold 0xE7FFDEFE,
    an unallocated A64 word), and the MTE tag loads/stores (LDG/STG family, ARMv8.5)."""
    op0 = bits(w, 28, 25)
    if op0 in (0, 1, 3) or (w & 0xFF200000) == 0xD9200000:
        return 'guest_trap("undefined instruction", 0x%xULL);' % pc
    return None


# ---------------------------------------------------------------- system registers / cache ops
def _system(w):
    rt = bits(w, 4, 0)
    top = w & 0xFFFFFFE0
    if top == 0xD53B4200:                                    # mrs xT, nzcv
        return SET(rt, 1, '(((uint64_t)c->N << 31) | ((uint64_t)c->Z << 30) | ((uint64_t)c->C << 29) | ((uint64_t)c->V << 28))')
    if top == 0xD51B4200:                                    # msr nzcv, xT
        return ('{ uint64_t t = %s; c->N = (t >> 31) & 1; c->Z = (t >> 30) & 1; c->C = (t >> 29) & 1; c->V = (t >> 28) & 1; }'
                % X(rt))
    if top == 0xD53B0020:                                    # mrs xT, ctr_el0
        return SET(rt, 1, 'MPJ_CTR_EL0')
    if top in (0xD53BE020, 0xD53BE040):                      # mrs xT, cntpct_el0 / cntvct_el0
        return SET(rt, 1, 'host_cntpct()')
    if top in (0xD50B7E20, 0xD50B7A20, 0xD50B7B20, 0xD50B7520):   # dc civac / cvac / cvau, ic ivau: no-op on the host
        return ';'
    return None


# ---------------------------------------------------------------- AdvSIMD load/store single structure
def _ldst_single(w):
    if bits(w, 31, 31) or bits(w, 29, 24) != 0x0D:
        return None
    q, post, load, R, rm = bits(w, 30, 30), bits(w, 23, 23), bits(w, 22, 22), bits(w, 21, 21), bits(w, 20, 16)
    opcode, s_bit, size = bits(w, 15, 13), bits(w, 12, 12), bits(w, 11, 10)
    rn, rt = bits(w, 9, 5), bits(w, 4, 0)
    if not post and rm:
        return None
    selem = ((opcode & 1) << 1 | R) + 1
    if opcode in (6, 7):                                     # LD1R..LD4R
        if not load or s_bit:
            return None
        es = size
        body = ' '.join('v_dup(&c->v[%d], rd%d(a + %d), %d, %d);' % ((rt + k) & 31, 8 << es, k << es, es, (16 if q else 8) >> es)
                        for k in range(selem))
    else:
        oc = opcode & 6
        if oc == 0:
            es, idx = 0, (q << 3) | (s_bit << 2) | size
        elif oc == 2 and not size & 1:
            es, idx = 1, (q << 2) | (s_bit << 1) | (size >> 1)
        elif oc == 4 and size == 0:
            es, idx = 2, (q << 1) | s_bit
        elif oc == 4 and size == 1 and not s_bit:
            es, idx = 3, q
        else:
            return None
        if load:
            body = ' '.join('vset(&c->v[%d], %d, %d, rd%d(a + %d));' % ((rt + k) & 31, es, idx, 8 << es, k << es)
                            for k in range(selem))
        else:
            body = ' '.join('wr%d(a + %d, vget(&c->v[%d], %d, %d));' % (8 << es, k << es, (rt + k) & 31, es, idx)
                            for k in range(selem))
    total = selem << es
    wb = ''
    if post:
        wb = '%s += %s;' % (XS(rn), ('%dULL' % total) if rm == 31 else X(rm))
    return '{ uint64_t a = %s; %s %s }' % (XS(rn), body, wb)


# ---------------------------------------------------------------- ORR / BIC (vector, immediate)
def _modimm(w):
    if (w & 0x9FF80C00) != 0x0F000400:
        return None
    q, op, cmode, rd = bits(w, 30, 30), bits(w, 29, 29), bits(w, 15, 12), bits(w, 4, 0)
    if cmode not in (1, 3, 5, 7, 9, 11):
        return None
    imm8 = (bits(w, 18, 16) << 5) | bits(w, 9, 5)
    val = ((imm8 << (8 * (cmode >> 1))) & 0xFFFFFFFF) * 0x100000001 if cmode < 8 else \
        (imm8 << (8 * ((cmode >> 1) & 1))) * 0x0001000100010001
    opn = '&= ~' if op else '|='
    hi = ('c->v[%d].d[1] %s 0x%xULL;' % (rd, opn, val)) if q else 'c->v[%d].d[1] = 0;' % rd
    return '{ c->v[%d].d[0] %s 0x%xULL; %s }' % (rd, opn, val, hi)


# ---------------------------------------------------------------- crypto
def _crypto(w):
    rd, rn, rm = bits(w, 4, 0), bits(w, 9, 5), bits(w, 20, 16)
    k = w & 0xFFFFFC00
    if k == 0x4E284800:
        return 'mpj_aes_round(%s, %s, 0);' % (V(rd), V(rn))
    if k == 0x4E285800:
        return 'mpj_aes_round(%s, %s, 1);' % (V(rd), V(rn))
    if k == 0x4E286800:
        return 'mpj_aes_mix(%s, %s, 0);' % (V(rd), V(rn))
    if k == 0x4E287800:
        return 'mpj_aes_mix(%s, %s, 1);' % (V(rd), V(rn))
    if k == 0x5E280800:                                      # sha1h
        return '{ uint32_t t = c->v[%d].w[0]; vzero(%s); c->v[%d].w[0] = (t << 30) | (t >> 2); }' % (rn, V(rd), rd)
    if k == 0x5E281800:
        return 'mpj_sha1su1(%s, %s);' % (V(rd), V(rn))
    if k == 0x5E282800:
        return 'mpj_sha256su0(%s, %s);' % (V(rd), V(rn))
    if (w & 0xFFE08C00) == 0x5E000000:
        opc = bits(w, 14, 12)
        if opc <= 2:
            return 'mpj_sha1hash(%s, c->v[%d].w[0], %s, %d);' % (V(rd), rn, V(rm), opc)
        if opc == 3:
            return 'mpj_sha1su0(%s, %s, %s);' % (V(rd), V(rn), V(rm))
        if opc in (4, 5):
            return 'mpj_sha256hash(%s, %s, %s, %d);' % (V(rd), V(rn), V(rm), opc == 4)
        if opc == 6:
            return 'mpj_sha256su1(%s, %s, %s);' % (V(rd), V(rn), V(rm))
    return None


def _vec_or_scalar(w, vec_mask, vec_val):
    """(scalar, q, u, size) when w matches the vector or the scalar form of a class, else None."""
    if (w & vec_mask) == vec_val:
        return 0, bits(w, 30, 30), bits(w, 29, 29), bits(w, 23, 22)
    if (w & (vec_mask | 0x40000000)) == (vec_val | 0x50000000):   # scalar: 01 U 11110 ... (bit 30 = 1, bit 28 = 1)
        return 1, 1, bits(w, 29, 29), bits(w, 23, 22)
    return None


# ---------------------------------------------------------------- three same, integer
I3 = {(0, 0x00): 'MX_SHADD', (1, 0x00): 'MX_UHADD', (0, 0x02): 'MX_SRHADD', (1, 0x02): 'MX_URHADD',
      (0, 0x04): 'MX_SHSUB', (1, 0x04): 'MX_UHSUB', (0, 0x01): 'MX_SQADD', (1, 0x01): 'MX_UQADD',
      (0, 0x05): 'MX_SQSUB', (1, 0x05): 'MX_UQSUB', (0, 0x09): 'MX_SQSHL', (1, 0x09): 'MX_UQSHL',
      (0, 0x0a): 'MX_SRSHL', (1, 0x0a): 'MX_URSHL', (0, 0x0b): 'MX_SQRSHL', (1, 0x0b): 'MX_UQRSHL',
      (0, 0x0e): 'MX_SABD', (1, 0x0e): 'MX_UABD', (0, 0x0f): 'MX_SABA', (1, 0x0f): 'MX_UABA',
      (0, 0x12): 'MX_MLA', (1, 0x12): 'MX_MLS', (0, 0x16): 'MX_SQDMULH', (1, 0x16): 'MX_SQRDMULH'}
I3_SCALAR_OK = {'MX_SQADD', 'MX_UQADD', 'MX_SQSUB', 'MX_UQSUB', 'MX_SQSHL', 'MX_UQSHL', 'MX_SRSHL', 'MX_URSHL',
                'MX_SQRSHL', 'MX_UQRSHL', 'MX_SQDMULH', 'MX_SQRDMULH'}
I3_NO_64 = {'MX_SHADD', 'MX_UHADD', 'MX_SRHADD', 'MX_URHADD', 'MX_SHSUB', 'MX_UHSUB', 'MX_SABD', 'MX_UABD',
            'MX_SABA', 'MX_UABA', 'MX_MLA', 'MX_MLS', 'MX_SQDMULH', 'MX_SQRDMULH'}


def _three_same(w):
    t = _vec_or_scalar(w, 0x9F200400, 0x0E200400)
    if t is None:
        return None
    scalar, q, u, size = t
    op = I3.get((u, bits(w, 15, 11)))
    if op is None:
        return None
    if scalar and op not in I3_SCALAR_OK:
        return None
    if op in ('MX_SRSHL', 'MX_URSHL') and scalar and size != 3:
        return None
    if op in I3_NO_64 and size == 3:
        return None
    if op in ('MX_SQDMULH', 'MX_SQRDMULH') and size not in (1, 2):
        return None
    if not scalar and size == 3 and not q:
        return None
    count = 1 if scalar else (16 if q else 8) >> size
    return 'mpj_i3(%s, %s, %s, %s, %d, %d);' % (V(bits(w, 4, 0)), V(bits(w, 9, 5)), V(bits(w, 20, 16)), op, size, count)


# ---------------------------------------------------------------- FP pairwise min/max (vector)
def _fp_pair(w):
    if (w & 0xBF200400) != 0x2E200400:                      # U = 1, three same
        return None
    q, a, sz, opc = bits(w, 30, 30), bits(w, 23, 23), bits(w, 22, 22), bits(w, 15, 11)
    op = {(0x1e, 0): 'F_MAX', (0x1e, 1): 'F_MIN', (0x18, 0): 'F_MAXNM', (0x18, 1): 'F_MINNM'}.get((opc, a))
    if op is None or (sz and not q):
        return None
    return 'mpj_fpair(%s, %s, %s, %s, %d, %d);' % (V(bits(w, 4, 0)), V(bits(w, 9, 5)), V(bits(w, 20, 16)), op, sz, q)


# ---------------------------------------------------------------- three different (long / wide), PMULL
def _three_diff(w):
    if (w & 0x9F200C00) != 0x0E200000:
        return None
    q, u, size, opcode = bits(w, 30, 30), bits(w, 29, 29), bits(w, 23, 22), bits(w, 15, 12)
    rd, rn, rm = bits(w, 4, 0), bits(w, 9, 5), bits(w, 20, 16)
    if opcode == 0xE and not u and size in (0, 3):
        return 'mpj_pmull(%s, %s, %s, %d, %d);' % (V(rd), V(rn), V(rm), size, q)
    if opcode in (0, 1, 2, 3, 5, 7, 8, 0xA, 0xC) and size < 3:
        return 'mpj_long3(%s, %s, %s, %d, %d, %d, %d);' % (V(rd), V(rn), V(rm), opcode, size, u, q)
    return None


# ---------------------------------------------------------------- two-register miscellaneous
def _two_misc(w):
    t = _vec_or_scalar(w, 0x9F3E0C00, 0x0E200800)
    if t is None:
        return None
    scalar, q, u, size = t
    opc, a, sz = bits(w, 16, 12), bits(w, 23, 23), bits(w, 22, 22)
    rd, rn = bits(w, 4, 0), bits(w, 9, 5)
    count = 1 if scalar else (16 if q else 8) >> size
    fcount = 1 if scalar else ((2 if sz else 4) if q else (1 if sz else 2))
    if not scalar:
        if (u, opc) == (1, 0x00) and size < 2:
            return 'mpj_rev(%s, %s, %d, 2, %d);' % (V(rd), V(rn), size, q)
        if (u, opc) == (0, 0x01) and size == 0:
            return 'mpj_rev(%s, %s, 0, 1, %d);' % (V(rd), V(rn), q)
        if (u, opc) == (1, 0x04) and size < 3:
            return 'mpj_clz(%s, %s, %d, %d);' % (V(rd), V(rn), size, count)
        if (u, opc) == (1, 0x13) and size < 3:
            return 'mpj_shll(%s, %s, %d, %d);' % (V(rd), V(rn), size, q)
        mode = {(0, 0, 0x18): 0, (0, 0, 0x19): 1, (0, 1, 0x18): 2, (0, 1, 0x19): 3, (1, 0, 0x18): 4,
                (1, 0, 0x19): 5, (1, 1, 0x19): 5}.get((u, a, opc))
        if mode is not None and not (sz and not q):
            return 'mpj_frint(%s, %s, %d, %d, %d);' % (V(rd), V(rn), mode, sz, fcount)
    if opc == 0x07 and not (size == 3 and not q and not scalar):
        return 'mpj_sqabsneg(%s, %s, %d, %d, %d);' % (V(rd), V(rn), size, u, count)
    if opc == 0x14 and size < 3:
        return 'mpj_qxtn(%s, %s, %d, %d, %d, %d, %d);' % (V(rd), V(rn), size, q, u, u, scalar)
    if (u, opc) == (1, 0x12) and size < 3:
        return 'mpj_qxtn(%s, %s, %d, %d, 0, 1, %d);' % (V(rd), V(rn), size, q, scalar)
    rmode = {(0x1a, 0): 0, (0x1a, 1): 2, (0x1b, 0): 1, (0x1c, 0): 4}.get((opc, a))
    if rmode is not None and not (sz and not q and not scalar):
        return 'mpj_fcvt_round(%s, %s, %d, %d, %d, %d);' % (V(rd), V(rn), rmode, sz, u, fcount)
    return None


# ---------------------------------------------------------------- by element, integer
def _by_element(w):
    t = _vec_or_scalar(w, 0x9F000400, 0x0F000000)
    if t is None:
        return None
    scalar, q, u, size = t
    opc = bits(w, 15, 12)
    h, l, m = bits(w, 11, 11), bits(w, 21, 21), bits(w, 20, 20)
    if size == 1:
        idx, rm = (h << 2) | (l << 1) | m, bits(w, 19, 16)
    elif size == 2:
        idx, rm = (h << 1) | l, bits(w, 20, 16)
    else:
        return None
    rd, rn = bits(w, 4, 0), bits(w, 9, 5)
    y = 'vget(%s, %d, %d)' % (V(rm), size, idx)
    op = {(1, 0x0): 1, (1, 0x4): 2, (0, 0x8): 0, (0, 0xC): 3, (0, 0xD): 4}.get((u, opc))
    if op is not None:
        if scalar and op < 3:
            return None
        count = 1 if scalar else (16 if q else 8) >> size
        return 'mpj_ielem(%s, %s, %s, %d, %d, %d);' % (V(rd), V(rn), y, op, size, count)
    lop = {0x2: 'ML_MLAL', 0x6: 'ML_MLSL', 0xA: 'ML_MULL'}.get(opc)
    if lop and not scalar:
        return 'mpj_lelem(%s, %s, %s, %s, %d, %d, %d);' % (V(rd), V(rn), y, lop, size, u, q)
    return None


# ---------------------------------------------------------------- shift by immediate
def _shift_imm(w):
    t = _vec_or_scalar(w, 0x9F800400, 0x0F000400)
    if t is None:
        return None
    scalar, q, u, _ = t
    immh, immhb, opc = bits(w, 22, 19), bits(w, 22, 16), bits(w, 15, 11)
    if immh == 0:
        return None
    es = immh.bit_length() - 1
    rd, rn = bits(w, 4, 0), bits(w, 9, 5)
    nar = {(0, 0x12): (0, 0, 0), (0, 0x13): (1, 0, 0), (1, 0x12): (0, 1, 1), (1, 0x13): (1, 1, 1),
           (1, 0x10): (0, 0, 1), (1, 0x11): (1, 0, 1)}.get((u, opc))   # (round, src_u, dst_u)
    if nar is not None and es < 3:
        rnd, su, du = nar
        return 'mpj_qshrn(%s, %s, %d, %d, %d, %d, %d, %d, %d);' % (V(rd), V(rn), (16 << es) - immhb, es, q, rnd, su, du, scalar)
    if opc in (0x1f, 0x1c) and es >= 2 and not (es == 3 and not q and not scalar):
        count = 1 if scalar else (16 if q else 8) >> es
        fn = 'mpj_fcvtz_fix' if opc == 0x1f else 'mpj_cvtf_fix'
        return '%s(%s, %s, %d, %d, %d, %d);' % (fn, V(rd), V(rn), (16 << es) - immhb, es == 3, u, count)
    return None
