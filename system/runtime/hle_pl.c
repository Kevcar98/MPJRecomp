/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::pl shared fonts (NOTES > M7c2 design, owner chose Windows fonts): the console's system fonts are firmware data and
 * never used. Each font type gets a stand-in from this PC's Windows fonts folder, read at run time (never copied):
 * the list follows Witch Time's nnpl.c (GPL-3.0). GetSharedFontAddress / GetSharedFontSize give the plain TrueType file
 * (on the console the pl service's shared memory holds the font data plain after an 8-byte header, and the address the
 * SDK returns is past that header); a TrueType collection is given whole, its face 0 is what the game loads.
 * SharedFontType: 0 Standard, 1 ChineseSimple, 2 ChineseSimpleExtension, 3 ChineseTraditional, 4 Korean,
 * 5 NintendoExtension (button symbols: no PC font has them), 6 NintendoExtension2. LoadState: 0 Loading, 1 Loaded.
 * MPJ_PL_SELFTEST=1: at the first call, every type is loaded and checked (TrueType / collection magic), then exit. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define FONT_TYPES 7
static const char *const standin[FONT_TYPES][5] = {
    {"YuGothR.ttc", "meiryo.ttc", "segoeui.ttf", "arial.ttf"},
    {"msyh.ttc", "simsun.ttc", "segoeui.ttf", "arial.ttf"},
    {"msyh.ttc", "simsun.ttc", "segoeui.ttf", "arial.ttf"},
    {"msjh.ttc", "mingliu.ttc", "segoeui.ttf", "arial.ttf"},
    {"malgun.ttf", "gulim.ttc", "segoeui.ttf", "arial.ttf"},
    {"segoeui.ttf", "arial.ttf"},
    {"segoeui.ttf", "arial.ttf"},
};
static struct { uint8_t *data; uint32_t size; int tried; char file[64]; } fonts[FONT_TYPES];
static SRWLOCK lock = SRWLOCK_INIT;

static int is_sfnt(const uint8_t *p) {
    return !memcmp(p, "\0\1\0\0", 4) || !memcmp(p, "OTTO", 4) || !memcmp(p, "ttcf", 4) || !memcmp(p, "true", 4);
}

static void load(unsigned type) {
    if (type >= FONT_TYPES) return;
    AcquireSRWLockExclusive(&lock);
    if (!fonts[type].tried) {
        fonts[type].tried = 1;
        char dir[MAX_PATH], path[MAX_PATH];
        if (!GetWindowsDirectoryA(dir, sizeof dir)) strcpy(dir, "C:\\Windows");
        for (int k = 0; k < 5 && standin[type][k] && !fonts[type].data; k++) {
            snprintf(path, sizeof path, "%s\\Fonts\\%s", dir, standin[type][k]);
            FILE *f = fopen(path, "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            uint8_t *b = n > 12 ? VirtualAlloc(NULL, (SIZE_T)n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : NULL;
            if (b && fread(b, 1, (size_t)n, f) == (size_t)n && is_sfnt(b)) {
                fonts[type].data = b; fonts[type].size = (uint32_t)n;
                snprintf(fonts[type].file, sizeof fonts[type].file, "%s", standin[type][k]);
            } else if (b) VirtualFree(b, 0, MEM_RELEASE);
            fclose(f);
        }
        if (fonts[type].data) mpj_log("nn::pl: shared font %u = %s (%u bytes, from this PC's Windows fonts)", type, fonts[type].file, fonts[type].size);
        else mpj_log("nn::pl: shared font %u: no stand-in font found in the Windows fonts folder", type);
    }
    ReleaseSRWLockExclusive(&lock);
}

static void selftest(Ctx *c);

static void h_request(Ctx *c) { selftest(c); load((unsigned)c->x[0]); }
static void h_state(Ctx *c) {
    unsigned t = (unsigned)c->x[0];
    load(t);
    c->x[0] = t < FONT_TYPES && fonts[t].data ? 1 : 0;
}
static void h_address(Ctx *c) {
    unsigned t = (unsigned)c->x[0];
    load(t);
    if (t >= FONT_TYPES || !fonts[t].data) mpj_fatal(c, "nn::pl::GetSharedFontAddress(%u): no stand-in font on this PC", t);
    c->x[0] = (uint64_t)(uintptr_t)fonts[t].data;
}
static void h_size(Ctx *c) {
    unsigned t = (unsigned)c->x[0];
    load(t);
    c->x[0] = t < FONT_TYPES && fonts[t].data ? fonts[t].size : 0;
}

static void selftest(Ctx *c) {
    static volatile LONG done;
    const char *e = getenv("MPJ_PL_SELFTEST");
    if (!e || *e != '1' || InterlockedExchange(&done, 1)) return;
    (void)c;
    int bad = 0;
    for (unsigned t = 0; t < FONT_TYPES; t++) {
        load(t);
        int ok = fonts[t].data && fonts[t].size > 12 && is_sfnt(fonts[t].data);
        printf("nn::pl self-test: type %u -> %s: %s\n", t, fonts[t].data ? fonts[t].file : "(none)", ok ? "ok" : "FAIL");
        bad += !ok;
    }
    printf("nn::pl self-test: %d failed\n", bad);
    mpj_log("nn::pl self-test: %d failed", bad);
    fflush(stdout);
    ExitProcess((UINT)bad);
}

#define PL(n) "_ZN2nn2pl" n
const HleEntry hle_pl_table[] = {
    {PL("21RequestSharedFontLoadENS0_14SharedFontTypeE"), h_request},
    {PL("22GetSharedFontLoadStateENS0_14SharedFontTypeE"), h_state},
    {PL("20GetSharedFontAddressENS0_14SharedFontTypeE"), h_address},
    {PL("17GetSharedFontSizeENS0_14SharedFontTypeE"), h_size},
    {NULL, NULL}
};
