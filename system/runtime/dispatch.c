/* SPDX-License-Identifier: GPL-3.0-or-later
 * Calls that leave a lifted function's own module:
 *   call_indirect(c, addr)            BLR / BR to a computed address, function pointers, vtables
 *   mpj_host_import(c, module, sym)   a module's PLT stub for dynamic symbol `sym`
 * Import resolution (NOTES > M4 design, option C): host handler by name, else the lifted function of the
 * module that provides the symbol (global scope, as the loader binds), else a report. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mpjrt.h"
#include "hle.h"

void mpj_on_init_start(Ctx *c);     /* boot.c */

/* MPJ_NPLN_MAP=1 (online approach (a)): an indirect call into the NPLN client in main (between two keys, v2.2.0)
 * from code outside it is logged once per target to run/npln_map.log, with the caller */
static void npln_map(Ctx *c, uint64_t addr) {
    static int on = -1;
    if (on < 0) on = getenv("MPJ_NPLN_MAP") != NULL;
    if (!on) return;
    const uint64_t lo = MPJ_KEY("f:2f22cbf9462d4139+0xd0"), hi = MPJ_KEY("f:e2e91f23d486e528+0x8");
    uint64_t lr = c->x[30];
    if (addr < lo || addr >= hi || (lr >= lo && lr < hi)) return;
    static uint64_t seen[1024]; static volatile LONG n; static SRWLOCK l = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&l);
    int found = 0;
    for (LONG i = 0; i < n; i++) if (seen[i] == addr) { found = 1; break; }
    if (!found && n < 1024) seen[n++] = addr;
    ReleaseSRWLockExclusive(&l);
    if (found) return;
    uint64_t off = 0; const char *who = mpj_symbolize(lr, &off);
    mpj_log_to("npln_map.log", "%.2f s  indirect call to main+0x%llx  from 0x%llx (%s+0x%llx)  x0 %llx x1 %llx x2 %llx", mpj_uptime(),
               (unsigned long long)(addr - 0x7100000000ull), (unsigned long long)lr, who ? who : "?", (unsigned long long)off,
               (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
}

/* MPJ_ICALL_SITES=<hex return address>,...: the targets of the indirect calls at those sites, once per (site, target),
 * to run/npln_map.log (diagnostics: which virtual function a call site reaches) */
static void icall_sites(Ctx *c, uint64_t addr) {
    static int n = -1; static uint64_t site[16];
    if (n < 0) {
        int k = 0; const char *e = getenv("MPJ_ICALL_SITES");
        while (e && *e && k < 16) { char *end; uint64_t v = strtoull(e, &end, 16); if (end == e) break; site[k++] = v; e = *end ? end + 1 : end; }
        n = k;
    }
    if (!n) return;
    uint64_t lr = c->x[30];
    for (int i = 0; i < n; i++) if (site[i] == lr) {
        static uint64_t seen[64][2]; static volatile LONG ns; static SRWLOCK l = SRWLOCK_INIT;
        AcquireSRWLockExclusive(&l);
        int found = 0;
        for (LONG j = 0; j < ns; j++) if (seen[j][0] == lr && seen[j][1] == addr) { found = 1; break; }
        if (!found && ns < 64) { seen[ns][0] = lr; seen[ns][1] = addr; ns++; }
        ReleaseSRWLockExclusive(&l);
        if (!found) {
            uint64_t off = 0; const char *who = mpj_symbolize(addr, &off); MpjModule *m = mpj_module_at(addr);
            mpj_log_to("npln_map.log", "%.2f s  site 0x%llx calls %s+0x%llx (%s+0x%llx)  x0 %llx x1 %llx", mpj_uptime(), (unsigned long long)lr,
                       m ? m->im->name : "?", (unsigned long long)(m ? addr - m->im->base : addr), who ? who : "?", (unsigned long long)off,
                       (unsigned long long)c->x[0], (unsigned long long)c->x[1]);
        }
    }
}

void call_indirect(Ctx *c, uint64_t addr) {
    mpj_core_safepoint();                             /* core.c: indirect calls are safe points too */
    npln_map(c, addr);
    icall_sites(c, addr);
    /* MPJ_NPLN_PROBE=1 (online approach (a), diagnostic): the boot connect fiber (u_71001fa190) asks its task "done?" at
     * f:37b9731e22349f97+0x350 and then takes the success path only if the 32-bit code of its result struct (fiber sp+48) is 8. When
     * the task says done, the code is set to 8 here, to see what the game does after a connect that worked. */
    static int probe = -1;
    if (probe < 0) probe = getenv("MPJ_NPLN_PROBE") != NULL;
    if (probe && c->x[30] == MPJ_KEY("f:37b9731e22349f97+0x354")) {
        uint64_t st = c->x[31] + 48;
        if (!mpj_hle_call_at(c, addr)) { void (*f)(Ctx *) = mpj_lookup_fn(addr); if (!f) mpj_fatal(c, "probe: no function at 0x%llx", (unsigned long long)addr); f(c); }
        if ((c->x[0] & 1) && mpj_mem_find(st)) {
            uint32_t old; memcpy(&old, (void *)(uintptr_t)st, 4);
            if (old != 8) { uint32_t eight = 8; memcpy((void *)(uintptr_t)st, &eight, 4); mpj_log("npln probe: connect task done, result code %u set to 8", old); }
        }
        return;
    }
    if (mpj_hle_call_at(c, addr)) return;
    void (*fn)(Ctx *) = mpj_lookup_fn(addr);
    if (!fn) {
        MpjModule *m = mpj_module_at(addr);
        if (m) mpj_fatal(c, "indirect call to %s+0x%llx, which is %s", m->im->name, (unsigned long long)(addr - m->im->base),
                         m->unmapped ? "in a module ldr:ro has unloaded" : "not a lifted function entry");
        mpj_fatal(c, "indirect call to 0x%llx, outside every loaded module", (unsigned long long)addr);
    }
    fn(c);
}

static void report_first(MpjModule *m, int sym, const char *kind, const char *provider) {
    mpj_log_to("imports.log", "%-7s %-8s %s%s%s", kind, m->im->name, m->dyn_syms[sym].name,
               provider ? "   <- " : "", provider ? provider : "");
}

void mpj_host_import(Ctx *c, const char *module, int sym) {
    static _Thread_local MpjModule *last;
    MpjModule *m = (last && !strcmp(last->im->name, module)) ? last : mpj_module_named(module);
    if (!m) mpj_fatal(c, "import from unknown module %s", module);
    last = m;
    if (sym < 0 || sym >= m->dyn_count) mpj_fatal(c, "%s: import index %d out of range", module, sym);
    switch (m->import_state[sym]) {
    case 1: {
        mpj_core_safepoint();                         /* core.c */
        const char *prev = c->in_import;
        c->in_import = m->dyn_syms[sym].name;
        mpj_hle_enter(c, m->dyn_syms[sym].name, m->import_cache[sym]);
        c->in_import = prev;
        return;
    }
    case 2:
        call_indirect(c, m->import_addr[sym]);
        return;
    case 0: {
        const char *name = m->dyn_syms[sym].name;
        HleFn h = mpj_hle_find(name);
        if (h) {
            m->import_cache[sym] = h;
            m->import_state[sym] = 1;
            report_first(m, sym, "host", NULL);
            mpj_host_import(c, module, sym);
            return;
        }
        uint64_t a;
        if (!strcmp(m->im->name, "rtld") && !strncmp(name, "_ZN2nn4init5Start", 17)) mpj_on_init_start(c);
        if (mpj_lookup_global(name, &a)) {
            MpjModule *p = mpj_module_at(a);
            m->import_addr[sym] = a;
            m->import_state[sym] = 2;
            char prov[96];
            snprintf(prov, sizeof prov, "%s+0x%llx", p ? p->im->name : "?", (unsigned long long)(a - (p ? p->im->base : 0)));
            report_first(m, sym, "lifted", prov);
            call_indirect(c, a);
            return;
        }
        m->import_state[sym] = 3;
        report_first(m, sym, "MISSING", NULL);
    }   /* fall through */
    default:
        mpj_fatal(c, "%s imports %s: no host handler and no module defines it", module, m->dyn_syms[sym].name);
    }
}

/* ---------------------------------------------------------------- guest events from lifted code */
void guest_trap(const char *what, uint64_t addr) {
    MpjThread *t = mpj_thread_current();
    MpjModule *m = mpj_module_at(addr);
    if (m) mpj_fatal(t ? &t->ctx : NULL, "guest trap: %s at %s+0x%llx", what, m->im->name, (unsigned long long)(addr - m->im->base));
    mpj_fatal(t ? &t->ctx : NULL, "guest trap: %s at 0x%llx", what, (unsigned long long)addr);
}

void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) {
    (void)insn;
    MpjThread *t = mpj_thread_current();
    mpj_fatal(t ? &t->ctx : NULL, "untranslated instruction (%s) at 0x%llx", what, (unsigned long long)pc);
}

void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int bits) {
    (void)c; (void)a; (void)e; (void)s; (void)v; (void)bits;     /* failed store-exclusive: diagnostics only */
}

/* nro_catch_call: eh/nnunwind.c (M7d) */

uint64_t host_cntpct(void) { return mpj_ticks(); }
