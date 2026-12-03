/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] nvnDeviceGetInteger's fixed answers, read from the player's own sdk when the game starts (it used to be a header
 * generated at build time by tools/nvn_devinfo.py and compiled into mpjgfx.dll; the release must hold nothing taken
 * from the game, so the table is now made here, in memory, from the sdk the game has mapped).
 * The same rules as tools/nvn_devinfo.py (which stays as the reference): nvnDeviceGetInteger's first BL is the
 * device-info function, a switch over pname through a byte jump table; it first calls a helper(pname, &out) with a
 * second switch whose cases store a constant. Each case is followed from its target: a constant in w0 before the
 * return -> that constant; a case that reads `out` back -> the helper's constant; a case that reads the device or
 * calls anything -> -1 (graphics/wt/nvn_stub.c then uses its own documented answer).
 * Only the few A64 encodings these switches use are decoded. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "mpj_nvn_devinfo.h"

int mpj_nvn_devinfo_sdk[NVN_DEVINFO_MAX];
int mpj_nvn_devinfo_count;

#define G32(a) (*(const uint32_t *)(uintptr_t)(a))
#define G8(a) (*(const uint8_t *)(uintptr_t)(a))

static int64_t sext(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }

static int is_bl(uint32_t w) { return (w >> 26) == 0x25; }
static int is_b(uint32_t w) { return (w >> 26) == 0x05; }
static uint64_t branch_target(uint64_t pc, uint32_t w) { return pc + (uint64_t)(sext(w & 0x3FFFFFF, 26) * 4); }
static int is_ret(uint32_t w) { return (w & 0xFFFFFC1F) == 0xD65F0000; }
static int is_br(uint32_t w) { return (w & 0xFFFFFC1F) == 0xD61F0000; }
static int is_blr(uint32_t w) { return (w & 0xFFFFFC1F) == 0xD63F0000; }
static int is_cond_branch(uint32_t w) {                  /* b.cond, cbz / cbnz, tbz / tbnz */
    return (w & 0xFF000010) == 0x54000000 || (w & 0x7E000000) == 0x34000000 || (w & 0x7E000000) == 0x36000000;
}
static int add_sub_imm(uint32_t w, uint32_t op, uint64_t *imm) {   /* op: 0x11 add, 0x51 sub, 0x71 subs (bits 30..23) */
    if (((w >> 23) & 0xFF) != (op << 1)) return 0;      /* sf ignored: 32- and 64-bit alike */
    *imm = (uint64_t)((w >> 10) & 0xFFF) << ((w >> 22) & 1 ? 12 : 0);
    return 1;
}
static int is_cmp_imm(uint32_t w, uint64_t *imm) { return (w & 0x1F) == 31 && add_sub_imm(w & 0x7FFFFFFF, 0x71, imm); }
static int is_sub_imm(uint32_t w, uint64_t *imm) { return add_sub_imm(w & 0x7FFFFFFF, 0x51, imm); }
static int is_add_imm(uint32_t w, uint64_t *imm) {        /* not the `mov sp` alias (add #0 with sp) */
    if (!add_sub_imm(w & 0x7FFFFFFF, 0x11, imm)) return 0;
    return !(*imm == 0 && ((w & 0x1F) == 31 || ((w >> 5) & 0x1F) == 31));
}
static int is_adrp(uint64_t pc, uint32_t w, uint64_t *page) {
    if ((w & 0x9F000000) != 0x90000000) return 0;
    uint64_t imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3);
    *page = (pc & ~0xFFFull) + (uint64_t)(sext(imm, 21) << 12);
    return 1;
}
static int is_adr(uint64_t pc, uint32_t w, uint64_t *addr) {
    if ((w & 0x9F000000) != 0x10000000) return 0;
    uint64_t imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3);
    *addr = pc + (uint64_t)sext(imm, 21);
    return 1;
}
/* a 32-bit logical immediate (N:immr:imms), as A64's DecodeBitMasks */
static int bitmask32(uint32_t w, uint32_t *out) {
    uint32_t n = (w >> 22) & 1, immr = (w >> 16) & 0x3F, imms = (w >> 10) & 0x3F;
    if (n) return 0;
    if (!(~imms & 0x3F)) return 0;
    int len = 31 - __builtin_clz(~imms & 0x3F);
    if (len < 1) return 0;
    uint32_t size = 1u << len, levels = size - 1, s = imms & levels, r = immr & levels;
    if (s == levels) return 0;
    uint64_t welem = (1ull << (s + 1)) - 1;
    welem = ((welem >> r) | (welem << (size - r))) & ((size == 64) ? ~0ull : ((1ull << size) - 1));
    uint32_t v = 0;
    for (uint32_t k = 0; k < 32; k += size) v |= (uint32_t)(welem << k);
    *out = v;
    return 1;
}
/* `mov wD, #imm` in any of its forms (movz, movn, orr with wzr): 1 and the value */
static int mov_w_imm(uint32_t w, int *rd, uint32_t *val) {
    *rd = (int)(w & 0x1F);
    if ((w & 0xFF800000) == 0x52800000) { *val = ((w >> 5) & 0xFFFF) << (((w >> 21) & 3) * 16); return 1; }     /* movz */
    if ((w & 0xFF800000) == 0x12800000) { *val = ~(((w >> 5) & 0xFFFF) << (((w >> 21) & 3) * 16)); return 1; }  /* movn */
    if ((w & 0xFF8003E0) == 0x320003E0) return bitmask32(w, val);                                              /* orr wzr */
    return 0;
}

/* the helper's switch: {pname: value} for the pnames it answers */
static void helper_values(uint64_t helper, int *vals, int *have, int max) {
    int64_t first = -1;
    int count = -1;
    uint64_t table = 0, base = 0, page = 0, imm;
    uint32_t def = 0;
    int have_def = 0, have_page = 0, rd;
    for (uint64_t pc = helper; pc < helper + 0x60; pc += 4) {
        uint32_t w = G32(pc), v;
        if (first < 0 && is_sub_imm(w, &imm) && (w & 0x1F) != 31) first = (int64_t)imm;
        else if (count < 0 && is_cmp_imm(w, &imm)) count = (int)imm + 1;
        else if (is_adrp(pc, w, &page)) have_page = 1;
        else if (have_page && !table && is_add_imm(w, &imm)) table = page + imm;
        else if (is_adr(pc, w, &base)) {}
        else if (mov_w_imm(w, &rd, &v) && rd == 8) { def = v; have_def = 1; }
        else if (is_br(w)) break;
    }
    if (first < 0 || count < 0 || !table || !base || !have_def) return;
    for (int k = 0; k < count; k++) {
        uint64_t pc = base + 4ull * G8(table + (uint64_t)k);
        uint32_t v = def;
        for (int n = 0; n < 16; n++) {
            uint32_t w = G32(pc), x;
            if (mov_w_imm(w, &rd, &x) && rd == 8) v = x;
            else if (is_b(w)) { pc = branch_target(pc, w); continue; }
            else if ((w & 0xBFC00000) == 0xB9000000 || is_ret(w)) break;            /* str (unsigned offset), ret */
            pc += 4;
        }
        if (first + k >= 0 && first + k < max) { vals[first + k] = (int)v; have[first + k] = 1; }
    }
}

int mpj_nvn_devinfo_read(uint64_t get_integer) {
    uint64_t inner = 0, pc, imm, table = 0, base = 0, page = 0;
    int count = -1, have_page = 0, rd;
    uint32_t def = 0, v;
    int have_def = 0;
    mpj_nvn_devinfo_count = 0;
    for (pc = get_integer; pc < get_integer + 0x40; pc += 4)
        if (is_bl(G32(pc))) { inner = branch_target(pc, G32(pc)); break; }
    if (!inner) return -1;
    for (pc = inner; pc < inner + 0x80; pc += 4) {
        uint32_t w = G32(pc);
        if (count < 0 && is_cmp_imm(w, &imm)) count = (int)imm + 1;
        else if (is_adrp(pc, w, &page)) have_page = 1;
        else if (have_page && !table && is_add_imm(w, &imm)) table = page + imm;
        else if (is_adr(pc, w, &base)) {}
        else if (mov_w_imm(w, &rd, &v) && rd == 0) { def = v; have_def = 1; }
        else if (is_br(w)) break;
    }
    if (count < 1 || count > NVN_DEVINFO_MAX || !table || !base || !have_def) return -1;

    static int hvals[NVN_DEVINFO_MAX], hhave[NVN_DEVINFO_MAX];
    memset(hhave, 0, sizeof hhave);
    for (pc = inner; pc < inner + 0x40; pc += 4)
        if (is_bl(G32(pc))) { helper_values(branch_target(pc, G32(pc)), hvals, hhave, NVN_DEVINFO_MAX); break; }

    for (int p = 0; p < count; p++) {
        uint64_t t = base + 4ull * G8(table + (uint64_t)p);
        if (G32(t) == 0xB85FC3A0) {                     /* ldur w0, [x29, #-4]: the helper's answer (0 when it has none) */
            mpj_nvn_devinfo_sdk[p] = hhave[p] ? hvals[p] : 0;
            continue;
        }
        uint32_t w0 = def;
        int known = 1;
        pc = t;
        for (int n = 0; n < 64; n++) {
            uint32_t w = G32(pc), x;
            if (mov_w_imm(w, &rd, &x) && rd == 0) w0 = x;
            else if (w == 0x2A1F03E0) w0 = 0;                                       /* mov w0, wzr */
            else if ((w & 0xFF800000) == 0x72800000 && (w & 0x1F) == 0) {          /* movk w0 */
                uint32_t sh = ((w >> 21) & 3) * 16;
                w0 = (w0 & ~(0xFFFFu << sh)) | (((w >> 5) & 0xFFFF) << sh);
            }
            else if (is_ret(w)) break;
            else if (is_b(w)) { pc = branch_target(pc, w); continue; }
            else if (is_bl(w) || is_blr(w) || is_br(w) || is_cond_branch(w) || (w & 0x1F) == 0) { known = 0; break; }
            pc += 4;
        }
        mpj_nvn_devinfo_sdk[p] = known && w0 < 0x80000000u ? (int)w0 : -1;
    }
    mpj_nvn_devinfo_count = count;
    return 0;
}
