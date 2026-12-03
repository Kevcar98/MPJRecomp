/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Placeholder system layer (M2 only): every runtime entry point the lifted code calls exists here so
 * the per-module DLLs link. Each one reports its name and aborts. Replaced by the real runtime in M4. */
#include <stdio.h>
#include <stdlib.h>
#include "runtime.h"

#define STUB(name) do { fprintf(stderr, "mpjrt_stub: %s called (no system layer yet)\n", name); abort(); } while (0)

void call_indirect(Ctx *c, uint64_t addr) { (void)c; (void)addr; STUB("call_indirect"); }
void mpj_host_import(Ctx *c, const char *module, int sym) { (void)c; (void)module; (void)sym; STUB("mpj_host_import"); }
void guest_trap(const char *what, uint64_t addr) { (void)what; (void)addr; STUB("guest_trap"); }
void guest_unimpl(uint64_t pc, uint32_t insn, const char *what) { (void)pc; (void)insn; (void)what; STUB("guest_unimpl"); }
void guest_svc(Ctx *c, uint32_t number) { (void)c; (void)number; STUB("guest_svc"); }
void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int bits) { (void)c; (void)a; (void)e; (void)s; (void)v; (void)bits; STUB("stx_diag"); }
void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t)) { (void)c; (void)body; STUB("nro_catch_call"); }
uint64_t host_cntpct(void) { STUB("host_cntpct"); return 0; }
