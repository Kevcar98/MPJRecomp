/* SPDX-License-Identifier: GPL-3.0-or-later
 * Module DLLs (the lifted code of each module, built by translation/lifter emit + ninja). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

#define MAX_MODULES 160
static MpjModule mods[MAX_MODULES];
static int nmods;
char mpj_bin_dir[260];

int mpj_load_module(MpjModule *unused, MpjImage *im, const char *dll_dir) {
    (void)unused;
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\%s.dll", dll_dir, im->name);
    HMODULE h = LoadLibraryExA(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) { mpj_log("cannot load %s: Windows error %lu", p, GetLastError()); return -1; }
    MpjModule *m = &mods[nmods];
    memset(m, 0, sizeof *m);
    m->im = im;
    m->dll = h;
    m->fn_table = (const FnEntry *)GetProcAddress(h, "fn_table");
    const int *fc = (const int *)GetProcAddress(h, "fn_table_count");
    m->dyn_syms = (const DynSym *)GetProcAddress(h, "dyn_syms");
    const int *dc = (const int *)GetProcAddress(h, "dyn_sym_count");
    m->resume_table = GetProcAddress(h, "resume_table");
    const int *rc = (const int *)GetProcAddress(h, "resume_count");
    const uint64_t *mb = (const uint64_t *)GetProcAddress(h, "module_base");
    if (!m->fn_table || !fc || !m->dyn_syms || !dc || !rc || !mb) { mpj_log("%s: missing exported tables", p); return -1; }
    if (*mb != im->base) {
        mpj_log("%s: built for base 0x%llx, layout says 0x%llx (rebuild with translation.lifter emit)", p,
                (unsigned long long)*mb, (unsigned long long)im->base);
        return -1;
    }
    m->fn_count = *fc; m->dyn_count = *dc; m->resume_count = *rc;
    m->import_cache = calloc(m->dyn_count, sizeof *m->import_cache);
    m->import_addr = calloc(m->dyn_count, sizeof *m->import_addr);
    m->import_state = calloc(m->dyn_count, 1);
    nmods++;
    mpj_log("module: %-8s %s  %d functions, %d dynamic symbols, %d resume entries (at %.1f s)", im->name, p,
            m->fn_count, m->dyn_count, m->resume_count, mpj_uptime());
    return 0;
}

MpjModule *mpj_module_at(uint64_t addr) {
    for (int i = 0; i < nmods; i++)
        if (addr >= mods[i].im->base && addr < mods[i].im->base + mods[i].im->map_size) return &mods[i];
    return NULL;
}

/* Resume entry u_<fn> of the lifted function that owns landing pad lp (NOTES > M7d): the resume table of the module that
 * contains lp, sorted by landing pad (checked once per module; a table out of order is searched linearly). */
struct NroResume { uint64_t lp; void (*fn)(Ctx *, uint64_t); };
void (*mpj_resume_entry(uint64_t lp))(Ctx *, uint64_t) {
    MpjModule *m = mpj_module_at(lp);
    if (!m || m->unmapped || !m->resume_table || m->resume_count <= 0) return NULL;
    const NroResume *t = (const NroResume *)m->resume_table;
    if (!m->resume_checked) {
        m->resume_sorted = 1;
        for (int i = 1; i < m->resume_count; i++) if (t[i - 1].lp >= t[i].lp) { m->resume_sorted = 0; break; }
        if (!m->resume_sorted) mpj_log("module %s: resume table not sorted by landing pad (linear search)", m->im->name);
        m->resume_checked = 1;
    }
    if (!m->resume_sorted) {
        for (int i = 0; i < m->resume_count; i++) if (t[i].lp == lp) return t[i].fn;
        return NULL;
    }
    int lo = 0, hi = m->resume_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (t[mid].lp == lp) return t[mid].fn;
        if (t[mid].lp < lp) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

MpjModule *mpj_module_named(const char *name) {
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i].im->name, name)) return &mods[i];
    return NULL;
}

void (*mpj_lookup_fn(uint64_t addr))(Ctx *) {
    MpjModule *m = mpj_module_at(addr);
    if (!m || m->unmapped) return NULL;
    int lo = 0, hi = m->fn_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint64_t a = m->fn_table[mid].addr;
        if (a == addr) return m->fn_table[mid].fn;
        if (a < addr) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

/* For crash reports: the lifted function whose host code contains host address `rip` (the entry with the highest
 * host address at or below it, in the module DLL that contains it). 0 if none. */
uint64_t mpj_guest_function_of(uint64_t rip) {
    for (int i = 0; i < nmods; i++) {
        HMODULE h;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)(uintptr_t)rip, &h) || h != mods[i].dll) continue;
        uint64_t best = 0, guest = 0;
        for (int k = 0; k < mods[i].fn_count; k++) {
            uint64_t f = (uint64_t)(uintptr_t)mods[i].fn_table[k].fn;
            if (f <= rip && f > best) { best = f; guest = mods[i].fn_table[k].addr; }
        }
        return guest;
    }
    return 0;
}
