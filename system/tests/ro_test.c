/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of ldr:ro (system/runtime/srv_ro.c) with the dump's own NRR and one NRO, through the IPC layer as the SDK's
 * nn::ro calls it: RegisterProcessHandle, RegisterModuleInfo, MapManualLoadModuleMemory, UnmapManualLoadModuleMemory.
 * Reads the dump (like mpj.exe); prints names and addresses only.
 * Run: mpj_ro_test.exe <dump dir> <work dir>   (from gen\bin, beside the module DLLs; exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint8_t *tls;
static uint64_t svc(uint32_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *o1) {
    Ctx *c = &mpj_thread_current()->ctx;
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2;
    guest_svc(c, n);
    if (o1) *o1 = c->x[1];
    return (uint32_t)c->x[0];
}

/* CMIF request with PID and raw u64 arguments (pid_reserved first), optional copy handle; returns result, out u64 */
static uint32_t ro_call(uint32_t h, uint32_t cmd, const uint64_t *args, int nargs, uint32_t copy, uint64_t *out) {
    uint32_t *w = (uint32_t *)tls;
    memset(tls, 0, 0x100);
    size_t off = 12;
    w[2] = 1 | (copy ? 1u << 1 : 0);
    uint64_t pid = 0x51; memcpy(tls + off, &pid, 8); off += 8;
    if (copy) { memcpy(tls + off, &copy, 4); off += 4; }
    size_t p = ((uintptr_t)tls + off + 15 & ~(uintptr_t)15) - (uintptr_t)tls;
    uint32_t hdr[4] = {0x49434653u, 1, cmd, 0};
    memcpy(tls + p, hdr, 16);
    memcpy(tls + p + 16, args, 8u * nargs);
    w[0] = 6;
    w[1] = (uint32_t)((16 + 8u * nargs + 16 + 3) / 4) | 0x80000000u;
    if (svc(0x21, h, 0, 0, NULL)) return 0xFFFFFFFF;
    off = 8 + ((w[1] & 0x80000000u) ? 4 + 4 * (((w[2] >> 1) & 0xF) + ((w[2] >> 5) & 0xF)) : 0);
    p = ((uintptr_t)tls + off + 15 & ~(uintptr_t)15) - (uintptr_t)tls;
    uint32_t r; memcpy(&r, tls + p + 8, 4);
    if (out) memcpy(out, tls + p + 16, 8);
    return r;
}

static uint8_t *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n); fread(b, 1, *n, f); fclose(f); return b;
}

int main(int argc, char **argv) {
    if (argc < 3) { printf("usage: mpj_ro_test <dump> <work>\n"); return 2; }
    const char *dump = argv[1], *work = argv[2];
    char logdir[MAX_PATH];
    snprintf(logdir, sizeof logdir, "%s\\run_ro_test", work);
    CreateDirectoryA(logdir, NULL);
    mpj_log_open(logdir);
    mpj_work_dir = work; mpj_dump_dir = dump;
    snprintf(mpj_bin_dir, sizeof mpj_bin_dir, "%s\\gen\\bin", work);

    /* the loader as at boot: exefs symbols, then the NROs in full scope */
    CHECK(mpj_load_layout(work) == 0, "layout.txt");
    static const char *names[] = {"main", "subsdk0", "sdk"};
    MpjImage *scope[3];
    for (int i = 0; i < 3; i++) {
        char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\exefs\\%s", dump, names[i]);
        scope[i] = mpj_image(names[i]);
        CHECK(scope[i] && mpj_load_nso(scope[i], p) == 0, "exefs module parsed");
    }
    CHECK(mpj_link(scope, 3) == 0, "exefs reference relocation == layout.txt");
    CHECK(mpj_load_nros(dump) == 0, "139 NROs: reference relocation == layout.txt");

    MpjThread *me = mpj_thread_adopt(44);
    tls = (uint8_t *)(uintptr_t)me->ctx.tpidrro;
    uint64_t h64;
    svc(0x1F, 0, (uint64_t)(uintptr_t)"sm:", 0, &h64);
    uint32_t sm = (uint32_t)h64;
    /* sm GetServiceHandle(ldr:ro) over TIPC */
    memset(tls, 0, 0x100);
    uint32_t *w = (uint32_t *)tls;
    w[0] = 17; w[1] = 2; memcpy(tls + 8, "ldr:ro\0\0", 8);
    svc(0x21, sm, 0, 0, NULL);
    uint32_t ro = 0; memcpy(&ro, tls + 12, 4);
    CHECK((w[1] & 0x80000000u) && ro, "sm: GetServiceHandle(ldr:ro)");

    /* guest memory for the buffers (39-bit addresses, as on the console) */
    uint64_t gbase = 0x7500000000ull;
    CHECK(mpj_mem_map(gbase, 0x2000000, "ro_test buffers") == 0, "map buffers");
    uint8_t *g = (uint8_t *)(uintptr_t)gbase;

    CHECK(ro_call(ro, 4, (uint64_t[]){0}, 1, 0xFFFF8001u, NULL) == 0, "RegisterProcessHandle");
    /* the dump's NRR */
    char p[MAX_PATH];
    WIN32_FIND_DATAA fd;
    snprintf(p, sizeof p, "%s\\romfs\\.nrr\\*.nrr", dump);
    HANDLE fh = FindFirstFileA(p, &fd);
    CHECK(fh != INVALID_HANDLE_VALUE, "an NRR in romfs/.nrr");
    snprintf(p, sizeof p, "%s\\romfs\\.nrr\\%s", dump, fd.cFileName);
    FindClose(fh);
    size_t nrr_size; uint8_t *nrr = read_file(p, &nrr_size);
    memcpy(g, nrr, nrr_size);
    CHECK(ro_call(ro, 2, (uint64_t[]){0, gbase, nrr_size}, 3, 0, NULL) == 0, "RegisterModuleInfo(NRR)");

    /* one NRO: the first in layout order */
    MpjImage *im = NULL;
    for (int i = 0; (im = mpj_image_at(i)) && strcmp(im->kind, "nro"); i++) {}
    CHECK(im && im->image, "an NRO in the layout");
    CHECK(mpj_find_nro(dump, im->name, p, sizeof p) == 0, "the NRO's file in romfs\\nro");
    size_t nro_size; uint8_t *nro = read_file(p, &nro_size);
    uint64_t nro_at = gbase + 0x100000, bss_at = gbase + 0x1000000;
    memcpy((void *)(uintptr_t)nro_at, nro, nro_size);
    uint64_t base = 0;
    CHECK(ro_call(ro, 0, (uint64_t[]){0, nro_at, (nro_size + 0xFFF) & ~0xFFFull, bss_at, (im->bss_size + 0xFFF) & ~0xFFFull},
                  5, 0, &base) == 0, "MapManualLoadModuleMemory");
    printf("%s mapped at 0x%llx (layout: 0x%llx)\n", im->name, (unsigned long long)base, (unsigned long long)im->base);
    CHECK(base == im->base, "answered address = the module's fixed slot");
    CHECK(!memcmp((void *)(uintptr_t)base, nro, im->image_size), "slot holds the NRO image");
    uint8_t zero = 1; const uint8_t *bss = (const uint8_t *)(uintptr_t)(base + im->image_size);
    zero = 1; for (uint64_t i = 0; i < im->bss_size; i++) if (bss[i]) { zero = 0; break; }
    CHECK(zero, "bss zero");
    MpjModule *m = mpj_module_named(im->name);
    CHECK(m && !m->unmapped && mpj_lookup_fn(m->fn_table[0].addr) != NULL, "lifted DLL loaded, functions reachable");
    CHECK(ro_call(ro, 1, (uint64_t[]){0, im->base}, 2, 0, NULL) == 0, "UnmapManualLoadModuleMemory");
    CHECK(m->unmapped && mpj_lookup_fn(m->fn_table[0].addr) == NULL, "unloaded: its functions no longer reachable");
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery((void *)(uintptr_t)im->base, &mbi, sizeof mbi);
    CHECK(mbi.State == MEM_FREE, "slot released");
    CHECK(ro_call(ro, 0, (uint64_t[]){0, nro_at, (nro_size + 0xFFF) & ~0xFFFull, bss_at, 0x1000}, 5, 0, &base) == 0 &&
          base == im->base && !m->unmapped, "mapped again after unmap (DLL reused)");

    printf("ro_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
