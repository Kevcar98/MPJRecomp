/* SPDX-License-Identifier: GPL-3.0-or-later
 * ldr:ro / ro:1 — dynamic modules (NOTES > M5 design). The SDK's own nn::ro (lifted) loads an NRO into a buffer,
 * registers the NRR, asks this service to map it, then relocates it and runs its constructors itself.
 *   RegisterModuleInfo(...WithUserProcessHandle)   the NRR's hash list is remembered
 *   MapManualLoadModuleMemory   the buffer's SHA-256 names one of the 139 NROs (it must be in a registered NRR);
 *                               it is copied to that NRO's fixed slot from layout.txt — the address its lifted DLL was
 *                               built for (the console maps the same pages and makes the source inaccessible, so a copy
 *                               is exact) — bss zeroed, the DLL loaded; the slot's address is the answer
 *   UnmapManualLoadModuleMemory the slot is released; calls into the module stop with its name; the DLL stays loaded
 * The game's nn::ro::LoadModule import is wrapped: after the lifted function relocated the module, its memory is
 * compared with our reference relocation (run/mpj.log, "relocation check"), as rtld's work is at boot.
 * Command ids: SwitchBrew "RO services". */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"
#include "ipc.h"

#define R_OK 0u
#define R_RO_NOT_REGISTERED 0x2A1E0u          /* ro: hash not in a registered NRR (UNVERIFIED code; we stop instead) */

static uint8_t (*nrr_hashes)[32];
static int nnrr, cap_nrr;
static SRWLOCK lock = SRWLOCK_INIT;
static _Thread_local MpjImage *last_mapped;    /* for the LoadModule check on the same thread */

static void register_nrr(Ctx *c, uint64_t addr, uint64_t size) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
    if (size < 0x350 || memcmp(p, "NRR0", 4)) mpj_fatal(c, "ldr:ro: RegisterModuleInfo: not an NRR at 0x%llx", (unsigned long long)addr);
    uint32_t off, cnt;
    memcpy(&off, p + 0x340, 4); memcpy(&cnt, p + 0x344, 4);
    if ((uint64_t)off + 32ull * cnt > size) mpj_fatal(c, "ldr:ro: NRR hash list beyond its size");
    AcquireSRWLockExclusive(&lock);
    if (nnrr + (int)cnt > cap_nrr) { cap_nrr = (nnrr + (int)cnt) * 2; nrr_hashes = realloc(nrr_hashes, (size_t)cap_nrr * 32); }
    memcpy(nrr_hashes[nnrr], p + off, 32ull * cnt);
    nnrr += (int)cnt;
    ReleaseSRWLockExclusive(&lock);
    mpj_log_to("modules.log", "ldr:ro: NRR registered, %u module hashes", cnt);
}
static int in_nrr(const uint8_t h[32]) {
    int r = 0;
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < nnrr && !r; i++) r = !memcmp(nrr_hashes[i], h, 32);
    ReleaseSRWLockShared(&lock);
    return r;
}

static uint32_t map_module(IpcReq *rq, IpcResp *rs) {
    uint64_t nro = IPC_IN(rq, uint64_t, 8), nro_size = IPC_IN(rq, uint64_t, 16), bss = IPC_IN(rq, uint64_t, 24),
             bss_size = IPC_IN(rq, uint64_t, 32);
    const uint8_t *buf = (const uint8_t *)(uintptr_t)nro;
    uint32_t size;
    memcpy(&size, buf + 0x18, 4);
    if (size > nro_size) mpj_fatal(rq->c, "ldr:ro: NRO image size 0x%x larger than its buffer 0x%llx", size, (unsigned long long)nro_size);
    uint8_t h[32];
    mpj_sha256(buf, size, h);
    char hs[17];
    for (int i = 0; i < 8; i++) sprintf(hs + 2 * i, "%02x", h[i]);
    MpjImage *im = mpj_nro_by_sha(h);
    if (!im) mpj_fatal(rq->c, "ldr:ro: the game maps an NRO (sha256 %s..., 0x%x bytes) that is not one of the dump's modules", hs, size);
    if (!in_nrr(h)) mpj_fatal(rq->c, "ldr:ro: %s is not listed in a registered NRR", im->name);
    if (im->image_size + im->bss_size > im->map_size || bss_size > im->map_size)
        mpj_fatal(rq->c, "ldr:ro: %s does not fit its slot (image 0x%llx + bss 0x%llx, slot 0x%llx)", im->name,
                  (unsigned long long)im->image_size, (unsigned long long)bss_size, (unsigned long long)im->map_size);
    MpjModule *m = mpj_module_named(im->name);
    if (m && !m->unmapped) mpj_fatal(rq->c, "ldr:ro: %s is mapped twice", im->name);
    if (mpj_mem_map(im->base, im->map_size, im->name)) mpj_fatal(rq->c, "ldr:ro: cannot map %s's slot", im->name);
    memcpy((void *)(uintptr_t)im->base, buf, size);                    /* the rest of the slot (bss) is zero */
    mpj_mem_describe_module(im->base, im->ro_off, im->data_off, im->map_size, im->name);
    if (m) m->unmapped = 0;
    else if (mpj_load_module(NULL, im, mpj_bin_dir)) mpj_fatal(rq->c, "ldr:ro: cannot load %s's lifted DLL", im->name);
    mpj_nro_loaded(im);                                               /* scope + reference in the run-time scope */
    mpj_modreport_loaded(im->name);                                   /* M11 module report */
    mpj_eh_image(im->base, im->map_size, im->name, 1);                /* M7d: its unwind tables */
    last_mapped = im;
    mpj_log_to("modules.log", "ldr:ro: map %-12s at 0x%llx (buffer 0x%llx +0x%llx, bss 0x%llx +0x%llx)", im->name,
               (unsigned long long)im->base, (unsigned long long)nro, (unsigned long long)nro_size,
               (unsigned long long)bss, (unsigned long long)bss_size);
    IPC_OUT64(rs, im->base);
    return R_OK;
}

static uint32_t unmap_module(IpcReq *rq) {
    uint64_t addr = IPC_IN(rq, uint64_t, 8);
    MpjModule *m = mpj_module_at(addr);
    if (!m || m->unmapped || m->im->base != addr || strcmp(m->im->kind, "nro"))
        mpj_fatal(rq->c, "ldr:ro: UnmapManualLoadModuleMemory(0x%llx): no module mapped there", (unsigned long long)addr);
    m->unmapped = 1;
    mpj_nro_unloaded(m->im);
    mpj_modreport_unloaded(m->im->name);
    mpj_eh_image(m->im->base, 0, m->im->name, 0);
    mpj_mem_free(m->im->base, m->im->map_size);
    mpj_log_to("modules.log", "ldr:ro: unmap %s", m->im->name);
    return R_OK;
}

static uint32_t ro_cmd(IpcObject *o, IpcReq *rq, IpcResp *rs) {
    (void)o;
    switch (rq->cmd) {
    case 0: return map_module(rq, rs);
    case 1: return unmap_module(rq);
    case 2: case 10: register_nrr(rq->c, IPC_IN(rq, uint64_t, 8), IPC_IN(rq, uint64_t, 16)); return R_OK;
    case 3: return R_OK;                                                /* UnregisterModuleInfo: hashes kept */
    case 4: return R_OK;                                                /* RegisterProcessHandle */
    }
    ipc_unimplemented(rq);
}
static const IpcInterface ro_iface = {"ldr:ro", ro_cmd, NULL};
static IpcObject *ro_open(void) { return ipc_object_new(&ro_iface, NULL); }

void mpj_srv_ro_register(void) {
    ipc_register_service("ldr:ro", ro_open);
    ipc_register_service("ro:1", ro_open);
}

/* ---------------------------------------------------------------- nn::ro::LoadModule (main's import), checked
 * The module's memory is compared with the reference relocation BEFORE its constructors run: nn::ro::LoadModule
 * relocates the module and then calls its init (module +0xa0 in op), whose first call is __nnmusl_init_dso; the
 * constructors come after that. Constructors may write relocated words (one module links its type-info objects into a list),
 * so a check after LoadModule returns reported false differences (NOTES > M7d > Next stop). __nnmusl_init_dso is
 * wrapped: on the thread inside LoadModule, the first call checks the module just mapped. A module that never calls
 * it is checked after LoadModule, as before. */
static _Thread_local int in_load, checked;
static void check_module(Ctx *c, MpjImage *im, const char *when) {
    if (mpj_verify_rtld_relocation(&im, 1))
        mpj_fatal(c, "nn::ro::LoadModule(%s): relocated memory differs from the reference relocation (%s; run/mpj.log)", im->name, when);
    mpj_log("module: %s loaded at 0x%llx by nn::ro, relocation == reference (%s)", im->name, (unsigned long long)im->base, when);
}
#define LOAD_MODULE "_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmib"
static void h_load_module(Ctx *c) {
    uint64_t a;
    void (*fn)(Ctx *) = mpj_lookup_global(LOAD_MODULE, &a) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "nn::ro::LoadModule: the sdk's function is missing");
    last_mapped = NULL;
    in_load = 1; checked = 0;
    fn(c);
    in_load = 0;
    uint32_t r = (uint32_t)c->x[0];
    MpjImage *im = last_mapped;
    if (r || !im) { mpj_log_to("modules.log", "nn::ro::LoadModule -> 0x%x%s", r, im ? "" : " (nothing mapped)"); return; }
    if (!checked) check_module(c, im, "after LoadModule: the module has no __nnmusl_init_dso call");
}
static void h_init_dso(Ctx *c) {                       /* __nnmusl_init_dso: check first, then the sdk's own */
    if (in_load && !checked && last_mapped) { checked = 1; check_module(c, last_mapped, "before its constructors"); }
    uint64_t a;
    void (*fn)(Ctx *) = mpj_lookup_global("__nnmusl_init_dso", &a) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "__nnmusl_init_dso: the sdk's function is missing");
    fn(c);
}

const HleEntry hle_ro_table[] = {
    {LOAD_MODULE, h_load_module},
    {"__nnmusl_init_dso", h_init_dso},
    {NULL, NULL}
};
