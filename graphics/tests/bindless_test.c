/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of bindless textures in the Maxwell translator (NOTES > M7 step 6) on synthetic machine code (no game shaders):
 * instruction words built here from the opcode table's match values and the field positions the translator reads.
 *   1. 20 handles from fixed constant-buffer words (more than step 5's 16): every one gets a unit, no fallback.
 *   2. a handle table: LDC R2, c[12][R5 + 0x10] then TEX (b): 8 table units, the fetch picks by value, one table fetch.
 *   3. TMML (b): translated.
 *   4. a computed handle (IADD R2, R5, c[4][1]): the zero unit (dummy), one fallback.
 *   5. a bound texture on unit 31 next to bindless handles: no bindless unit is 31.
 * Each program's GLSL is compiled to SPIR-V with wt_glslang.dll (run beside it: MPJ_BIN_DIR). Exit 0 = pass. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "mx_translate.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- code builder: 0x50-byte header (zero), then groups of one scheduling word + 3 instructions */
static uint8_t code[0x50 + 8 * 512];
static unsigned npc;
#define PT (7ull << 16)                                   /* predicate PT on every instruction */
static void put(uint64_t w) {
    if (npc % 4 == 0) { uint64_t sched = 0; memcpy(code + 0x50 + 8 * npc, &sched, 8); npc++; }
    w |= PT;
    memcpy(code + 0x50 + 8 * npc, &w, 8); npc++;
}
static void begin(void) { memset(code, 0, sizeof code); npc = 0; }
static void end(void) { put(0xe300000000000000ull | 0xf); while (npc % 4) put(0x50b0000000000000ull); }   /* EXIT; NOP padding */
static uint64_t mov_cb(unsigned rd, unsigned cb, unsigned word) { return 0x4c98000000000000ull | rd | (uint64_t)word << 20 | (uint64_t)cb << 34 | 0xfull << 39; }
static uint64_t ldc(unsigned rd, unsigned ra, unsigned cb, unsigned off) { return 0xef90000000000000ull | rd | (uint64_t)ra << 8 | (uint64_t)off << 20 | (uint64_t)cb << 36 | 4ull << 48; }
static uint64_t iadd_cb(unsigned rd, unsigned ra, unsigned cb, unsigned word) { return 0x4c10000000000000ull | rd | (uint64_t)ra << 8 | (uint64_t)word << 20 | (uint64_t)cb << 34; }
static uint64_t tex_b(unsigned rd, unsigned ra, unsigned rb) { return 0xde80000000000000ull | rd | (uint64_t)ra << 8 | (uint64_t)rb << 20 | 2ull << 28 | 0xfull << 31; }
static uint64_t tmml_b(unsigned rd, unsigned ra, unsigned rb) { return 0xdf60000000000000ull | rd | (uint64_t)ra << 8 | (uint64_t)rb << 20 | 2ull << 28 | 3ull << 31; }
static uint64_t tex(unsigned rd, unsigned ra, unsigned unit) { return 0xc000000000000000ull | rd | (uint64_t)ra << 8 | 2ull << 28 | 0xfull << 31 | (uint64_t)(8 + 2 * unit) << 36; }

static int (*to_spirv)(int, const char *, uint32_t **, size_t *, char *, size_t);
static void (*spv_free)(uint32_t *);

static int translate(const char *what, MxOut *out, MxBindless *bl, int *nbl) {
    MxIn in;
    memset(&in, 0, sizeof in);
    in.stage = MX_FRAGMENT; in.code = code; in.code_len = 0x50 + 8 * (int)npc; in.target = 1;
    in.binding_base = 40; in.ssbo_base = 60; in.tex_base = 40; in.image_base = 72; in.wmask_binding = 78;    /* as the back end, stage 1 */
    *nbl = mx_bindless_slots(&in, bl, MX_MAX_BINDLESS);
    memset(out, 0, sizeof *out);
    int ok = mx_translate(&in, out);
    CHECK(ok, "%s: translated (%s)", what, ok ? "" : out->why);
    if (!ok) return 0;
    uint32_t *w = NULL; size_t n = 0; char log[2048] = "";
    int sp = to_spirv(1, out->glsl, &w, &n, log, sizeof log);
    CHECK(sp && n > 5, "%s: GLSL compiles to SPIR-V (%s)", what, log);
    if (!sp) { FILE *f = fopen("bindless_test_fail.glsl", "w"); if (f) { fputs(out->glsl, f); fclose(f); } }
    if (w) spv_free(w);
    return sp;
}
static int count_kind(const MxBindless *bl, int n, int kind) { int c = 0; for (int i = 0; i < n; i++) c += bl[i].kind == kind; return c; }

int main(void) {
    HMODULE m = LoadLibraryA("wt_glslang.dll");
    if (!m) { printf("FAIL: wt_glslang.dll not loaded (error %lu); run from MPJ_BIN_DIR\n", GetLastError()); return 1; }
    to_spirv = (void *)GetProcAddress(m, "wt_glsl_to_spirv");
    spv_free = (void *)GetProcAddress(m, "wt_spirv_free");
    MxOut out; MxBindless bl[MX_MAX_BINDLESS]; int n;

    /* 1: 20 fixed words */
    begin();
    for (unsigned k = 0; k < 20; k++) { put(mov_cb(2, 4, 8 + k)); put(tex_b(10, 0, 2)); }
    end();
    if (translate("20 fixed handles", &out, bl, &n)) {
        CHECK(count_kind(bl, n, 0) == 20 && count_kind(bl, n, 2) == 1, "20 fixed units + the zero unit (%d fixed, %d zero)", count_kind(bl, n, 0), count_kind(bl, n, 2));
        CHECK(out.bl_fallbacks == 0, "no fallback (%d)", out.bl_fallbacks);
        free(out.glsl);
    }
    /* 2: handle table */
    begin();
    put(ldc(2, 5, 12, 0x10)); put(tex_b(10, 0, 2));
    end();
    if (translate("handle table", &out, bl, &n)) {
        CHECK(count_kind(bl, n, 1) == MX_BL_TABLE, "%d table units (%d)", MX_BL_TABLE, count_kind(bl, n, 1));
        CHECK(bl[1].cb == 12 && bl[1].word == 4, "table starts at c12 word 4 (c%u word %u)", bl[1].cb, bl[1].word);
        CHECK(out.bl_tables == 1 && out.bl_fallbacks == 0, "one table fetch, no fallback (%d, %d)", out.bl_tables, out.bl_fallbacks);
        CHECK(strstr(out.glsl, "== c12[4u]") && strstr(out.glsl, "== c12[11u]"), "the fetch compares the handle with each entry");
        free(out.glsl);
    }
    /* 3: TMML (b) */
    begin();
    put(mov_cb(2, 4, 3)); put(tmml_b(10, 0, 2));
    end();
    if (translate("TMML (b)", &out, bl, &n)) {
        CHECK(strstr(out.glsl, "textureQueryLod") != NULL, "TMML (b) becomes textureQueryLod");
        free(out.glsl);
    }
    /* 4: computed handle */
    begin();
    put(iadd_cb(2, 5, 4, 1)); put(tex_b(10, 0, 2));
    end();
    if (translate("computed handle", &out, bl, &n)) {
        CHECK(out.bl_fallbacks == 1 && n == 1 && bl[0].kind == 2, "the zero unit, one fallback (%d units, %d fallbacks)", n, out.bl_fallbacks);
        free(out.glsl);
    }
    /* 5: bound unit 31 */
    begin();
    put(tex(12, 0, 31)); put(mov_cb(2, 4, 8)); put(tex_b(10, 0, 2));
    end();
    if (translate("bound unit 31 + bindless", &out, bl, &n)) {
        int clash = 0;
        for (int i = 0; i < n; i++) clash |= bl[i].unit == 31;
        CHECK(!clash && n == 2, "bindless units avoid bound unit 31 (%d units, first %u)", n, n ? bl[0].unit : 0);
        free(out.glsl);
    }
    /* 6: a bound handle past unit 31 (word 74) */
    begin();
    put(tex(12, 0, 33));
    end();
    if (translate("bound handle past unit 31", &out, bl, &n)) {
        CHECK(n == 1 && bl[0].kind == 2 && out.bl_fallbacks == 1, "the zero unit (%d units, %d fallbacks)", n, out.bl_fallbacks);
        free(out.glsl);
    }
    /* 7: a table before 24 fixed handles: the fixed ones get units first */
    begin();
    put(ldc(2, 5, 12, 0x10)); put(tex_b(10, 0, 2));
    for (unsigned k = 0; k < 24; k++) { put(mov_cb(3, 4, 8 + k)); put(tex_b(11, 0, 3)); }
    end();
    if (translate("table + 24 fixed", &out, bl, &n)) {
        CHECK(count_kind(bl, n, 0) == 24 && out.bl_fallbacks == 0, "all 24 fixed handles have units (%d, %d fallbacks)", count_kind(bl, n, 0), out.bl_fallbacks);
        CHECK(count_kind(bl, n, 1) == 32 - 1 - 24, "the table gets the units left (%d)", count_kind(bl, n, 1));
        free(out.glsl);
    }
    printf("bindless_test: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
