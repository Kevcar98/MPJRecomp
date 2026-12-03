/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Fills mpj_sdka[] (nvn_sdk_addrs.h) for graphics/wt/nvn_sdk.c from OUR sdk at start-up. Witch Time generates the
 * same table with a build tool from the player's sdk; here the NVN entry points come from the SDK's own lookup:
 * the lifted nvnBootstrapLoader("nvnDeviceGetProcAddress"), then nvnDeviceGetProcAddress(NULL, name) - the official
 * bootstrap sequence. (In this sdk the proc names are only reached from code, never from a data table.)
 * The data, with the rules Witch Time's tool uses (and checked by reading our sdk, NOTES 2026-11-19 M7 step 4):
 *   format table    the ADRP+ADD target in nvnTextureBuilderGetStorageSize; 0x30-byte records, counted while their
 *                   shape holds (first word < 0x10000, bytes per element at +0x10 one of 0,1,2,3,4,6,8,12,16)
 *   texture_layout  the first BL target in nvnTextureBuilderGetStorageSize (it is also what nvnTextureInitialize calls
 *                   with texture + 0x48)
 *   vtables         by C++ typeinfo name (name may be the tail of a longer string: the linker merges them);
 *                   value = address point (vtable + 16), what an object's first word holds
 *   chip descriptor the object naming "NVIDIA Tegra/Nintendo Switch" with GPU id 0x12b at +0x10 and a kind table
 *                   (+0x48) / count (+0x50)
 * Every offset found is written to run/nvn_procs.txt. An offset that cannot be found stays 0 and sdk_image_ready()
 * answers 0, so nvn_sdk.c stops with its report instead of calling address 0. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"
#include "nvn_sdk_addrs.h"
#include "mpj_nvn_devinfo.h"

extern uint64_t mpj_gfx_sdk_base;
Ctx *current_guest_ctx(void);                       /* stubs.c */

/* the lifted function at addr, bypassing host handlers bound to that address (nvnBootstrapLoader is one) */
static int call_lifted(Ctx *c, uint64_t addr) {
    void (*fn)(Ctx *) = mpj_lookup_fn(addr);
    if (!fn) return 0;
    fn(c);
    return 1;
}

static uint64_t g_gpa;                              /* guest address of the SDK's nvnDeviceGetProcAddress */

static uint64_t proc(Ctx *c, const char *name) {
    c->x[0] = 0;
    c->x[1] = (uint64_t)(uintptr_t)name;
    if (!call_lifted(c, g_gpa)) return 0;
    return c->x[0];
}

typedef struct { const char *name; int slot; } Want;
static const Want wants[] = {
    {"nvnTextureBuilderGetRawStorageClass", 3}, {"nvnTextureBuilderGetSparseTileLayout", 4},
    {"nvnTextureBuilderGetStorageAlignment", 5}, {"nvnTextureBuilderGetStorageClass", 6},
    {"nvnTextureBuilderGetStorageSize", 7}, {"nvnTextureGetRawStorageClass", 8}, {"nvnTextureGetSparseTileLayout", 9},
    {"nvnTextureGetStorageClass", 10}, {"nvnTextureGetStorageSize", 11},
    /* not in the table, written to nvn_procs.txt for checking the structure layouts nvn_sdk.c assumes */
    {"nvnTextureInitialize", -1}, {"nvnTextureBuilderSetDevice", -1}, {"nvnTextureBuilderSetDefaults", -1},
    {"nvnTextureBuilderSetFlags", -1}, {"nvnTextureBuilderSetTarget", -1}, {"nvnTextureBuilderSetWidth", -1},
    {"nvnTextureBuilderSetHeight", -1}, {"nvnTextureBuilderSetDepth", -1}, {"nvnTextureBuilderSetLevels", -1},
    {"nvnTextureBuilderSetFormat", -1}, {"nvnTextureBuilderSetSamples", -1}, {"nvnTextureBuilderSetStride", -1},
    {"nvnTextureBuilderSetGLTextureName", -1}, {"nvnTextureBuilderSetPackagedTextureLayout", -1},
    {"nvnTextureBuilderSetSwizzle", -1}, {"nvnTextureBuilderSetDepthStencilMode", -1}, {"nvnTextureBuilderSetStorage", -1},
    {"nvnTextureBuilderSetSize2D", -1}, {"nvnDeviceInitialize", -1}, {"nvnDeviceGetInteger", -1},
};

/* ---------------------------------------------------------------- reading the mapped sdk (relocated by rtld) */
static MpjImage *sdk;
static uint64_t ro_lo, ro_hi, dt_hi;              /* guest addresses: ro start/end, data end */
#define G32(a) (*(const uint32_t *)(uintptr_t)(a))
#define G64(a) (*(const uint64_t *)(uintptr_t)(a))

static uint64_t find_bytes(uint64_t lo, uint64_t hi, const char *s, size_t n, int nul_before) {
    for (uint64_t a = lo; a + n <= hi; a++)
        if (!memcmp((const void *)(uintptr_t)a, s, n) && (!nul_before || *(const char *)(uintptr_t)(a - 1) == 0)) return a;
    return 0;
}
static uint64_t next_ref(uint64_t from, uint64_t value) {          /* next 8-aligned word == value in [from, data end) */
    for (uint64_t a = (from + 7) & ~7ull; a + 8 <= dt_hi; a += 8)
        if (G64(a) == value) return a;
    return 0;
}
static uint64_t vtable_of(const char *typeinfo_name) {
    uint64_t name = find_bytes(ro_lo, ro_hi, typeinfo_name, strlen(typeinfo_name) + 1, 0);
    if (!name) return 0;
    for (uint64_t r = next_ref(ro_lo, name); r; r = next_ref(r + 8, name)) {
        uint64_t ti = r - 8;
        for (uint64_t v = next_ref(ro_lo, ti); v; v = next_ref(v + 8, ti))
            if (G64(v - 8) == 0) return v + 8;               /* offset-to-top 0, typeinfo, then the address point */
    }
    return 0;
}
static uint64_t chip_descriptor(void) {
    static const char n[] = "NVIDIA Tegra/Nintendo Switch";
    uint64_t name = find_bytes(ro_lo, ro_hi, n, sizeof n, 1);
    if (!name) return 0;
    for (uint64_t r = next_ref(ro_lo, name); r; r = next_ref(r + 8, name))
        for (uint64_t k = 0; k <= 8; k += 8) {
            uint64_t d = r - k, kt = G64(d + 0x48), cnt = G64(d + 0x50);
            if (G32(d + 0x10) == 0x12b && kt >= sdk->base && kt < dt_hi && cnt && cnt <= 4096) return d;
        }
    return 0;
}
/* AArch64: ADRP+ADD target and first BL target in the function at fn (until its RET) */
static void scan_storage_size(uint64_t fn, uint64_t *table, uint64_t *first_bl) {
    uint64_t page[32] = {0};
    for (uint64_t pc = fn; pc < fn + 0x400; pc += 4) {
        uint32_t w = G32(pc);
        if ((w & 0x9f000000u) == 0x90000000u) {                         /* ADRP */
            uint64_t v21 = (((uint64_t)(w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3);
            int64_t imm = (int64_t)(v21 << 43) >> 31;                    /* page offset, sign-extended, << 12 */
            page[w & 31] = (pc & ~0xfffull) + (uint64_t)imm;
        } else if ((w & 0xffc00000u) == 0x91000000u) {                  /* ADD Xd, Xn, #imm (no shift) */
            uint32_t rn = (w >> 5) & 31;
            if (page[rn] && !*table) *table = page[rn] + ((w >> 10) & 0xfff);
        } else if ((w & 0xfc000000u) == 0x94000000u) {                  /* BL */
            if (!*first_bl) *first_bl = pc + (uint64_t)((int64_t)(int32_t)(w << 6) >> 4);
        } else if (w == 0xd65f03c0u) break;                              /* RET */
    }
}
static uint64_t format_count(uint64_t t) {
    uint64_t n = 0;
    for (; t + 0x30 * (n + 1) <= dt_hi; n++) {
        uint8_t bpe = *(const uint8_t *)(uintptr_t)(t + 0x30 * n + 0x10);
        if (G32(t + 0x30 * n) > 0xffff || !(bpe <= 4 || bpe == 6 || bpe == 8 || bpe == 12 || bpe == 16)) break;
    }
    return n;
}

static void locate_data(FILE *f) {
    uint64_t base = mpj_gfx_sdk_base, table = 0, layout = 0;
    sdk = mpj_image("sdk");
    ro_lo = base + sdk->ro_off; ro_hi = ro_lo + sdk->ro_size; dt_hi = base + sdk->data_off + sdk->data_size;
    if (mpj_sdka[7]) scan_storage_size(base + mpj_sdka[7], &table, &layout);
    if (table >= base + sdk->data_off && table < dt_hi) {
        mpj_sdka[2] = table - base;
        mpj_sdka[1] = format_count(table);
    }
    if (layout && mpj_lookup_fn(layout)) mpj_sdka[12] = layout - base;
    uint64_t v;
    if ((v = vtable_of("N8nvrm_gpu33NvRmGpu_HwHalFunctions_GM200_BaseE"))) mpj_sdka[13] = v - base;
    if ((v = vtable_of("N8nvrm_gpu5nvgpu15NvRmNvgpuDeviceE"))) mpj_sdka[14] = v - base;
    if ((v = chip_descriptor())) mpj_sdka[0] = v - base;
    static const char *names[15] = {"chip_descriptor", "format_count", "format_table", NULL, NULL, NULL, NULL, NULL, NULL,
                                    NULL, NULL, NULL, "texture_layout", "vt_hal_gm200", "vt_nvgpu_device"};
    for (int i = 0; i < 15; i++)
        if (names[i] && f) {
            if (i == 1) fprintf(f, "%s\t%llu\n", names[i], mpj_sdka[i]);
            else if (mpj_sdka[i]) fprintf(f, "%s\tsdk+0x%llx\n", names[i], mpj_sdka[i]);
            else fprintf(f, "%s\tNOT FOUND\n", names[i]);
        }
}

static int located;                                  /* 1 = every slot nvn_sdk.c needs is non-zero */

/* [mpj] nvnDeviceGetInteger's fixed answers from this sdk (compat/nvn_devinfo.c); also written to run/nvn_devinfo.txt */
static void devinfo(uint64_t get_integer) {
    if (mpj_nvn_devinfo_read(get_integer)) {
        mpj_log("nvn_devinfo: the sdk's device-info switch was not recognised: the documented answers only");
        return;
    }
    int fixed = 0;
    for (int p = 0; p < mpj_nvn_devinfo_count; p++) fixed += mpj_nvn_devinfo_sdk[p] >= 0;
    mpj_log("nvn_devinfo: %d pnames, %d fixed answers from the sdk, %d read the device", mpj_nvn_devinfo_count, fixed,
            mpj_nvn_devinfo_count - fixed);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\run\\nvn_devinfo.txt", mpj_work_dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int p = 0; p < mpj_nvn_devinfo_count; p++) fprintf(f, "%d%s", mpj_nvn_devinfo_sdk[p], p % 8 == 7 ? "\n" : ", ");
    fprintf(f, "\n");
    fclose(f);
}

static BOOL CALLBACK locate(PINIT_ONCE o, PVOID p, PVOID *x) {
    (void)o; (void)p; (void)x;
    Ctx *cur = current_guest_ctx();
    static Ctx c;                                    /* scratch context on its own guest stack */
    if (cur) c = *cur;
    else memset(&c, 0, sizeof c);
    c.x[31] = mpj_guest_stack(0x40000);
    c.in_import = "nvn_sdk_mpj: locating SDK entry points";

    uint64_t boot;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\run\\nvn_procs.txt", mpj_work_dir);
    FILE *f = fopen(path, "w");
    if (!mpj_lookup_global("nvnBootstrapLoader", &boot) || !mpj_gfx_sdk_base) {
        mpj_log("nvn_sdk_mpj: no nvnBootstrapLoader in the boot scope");
        if (f) fclose(f);
        return TRUE;
    }
    c.x[0] = (uint64_t)(uintptr_t)"nvnDeviceGetProcAddress";
    if (!call_lifted(&c, boot) || !(g_gpa = c.x[0])) {
        mpj_log("nvn_sdk_mpj: the SDK's nvnBootstrapLoader gave no nvnDeviceGetProcAddress");
        if (f) fclose(f);
        return TRUE;
    }
    if (f) fprintf(f, "nvnBootstrapLoader\tsdk+0x%llx\nnvnDeviceGetProcAddress\tsdk+0x%llx\n",
                   (unsigned long long)(boot - mpj_gfx_sdk_base), (unsigned long long)(g_gpa - mpj_gfx_sdk_base));
    int missing = 0;
    for (size_t i = 0; i < sizeof wants / sizeof wants[0]; i++) {
        uint64_t a = proc(&c, wants[i].name);
        int in_sdk = a > mpj_gfx_sdk_base && mpj_lookup_fn(a);
        if (f) {
            if (in_sdk) fprintf(f, "%s\tsdk+0x%llx\n", wants[i].name, (unsigned long long)(a - mpj_gfx_sdk_base));
            else fprintf(f, "%s\tNOT FOUND (0x%llx)\n", wants[i].name, (unsigned long long)a);
        }
        if (wants[i].slot >= 0) {
            if (in_sdk) mpj_sdka[wants[i].slot] = a - mpj_gfx_sdk_base;
            else missing++;
        }
        if (in_sdk && !strcmp(wants[i].name, "nvnDeviceGetInteger")) devinfo(a);
    }
    locate_data(f);
    if (f) fclose(f);
    int zero = 0;
    for (int i = 0; i < 15; i++) zero += mpj_sdka[i] == 0;
    mpj_log("nvn_sdk_mpj: SDK entry points and data located (run/nvn_procs.txt); %d of 15 nvn_sdk.c offsets "
            "unknown", zero);
    located = zero == 0 && missing == 0;
    return TRUE;
}

static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
int mpj_gfx_sdk_located(void) {
    InitOnceExecuteOnce(&once, locate, NULL, NULL);
    return located;
}
