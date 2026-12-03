/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Witch Time's host runtime interface (runtime/hostrt.h @ f8b24aa), provided over this project's system layer
 * by graphics/compat/compat.c. Same declarations so graphics/wt/ compiles unchanged. */
#ifndef RECOMP_HOSTRT_H
#define RECOMP_HOSTRT_H

#include <stdio.h>
#include <stdarg.h>
#include "runtime.h"

#define GUEST_BASE 0x7100000000ULL
#define IMPORT_BASE 0x7300000000ULL
#define IMPORT_SLOT 256ULL

typedef void (*ImportFn)(Ctx *c);
typedef struct { const char *name; ImportFn fn; } ImportDef;

/* [mpj] host functions handed out to the game get guest addresses here (Witch Time: 0x7400000000, our guest heap) */
#define HOSTFN_BASE 0x7A00000000ULL

uint64_t hostfn_address(const char *name, ImportFn fn);
const char *hostfn_current_name(void);
unsigned long long hostfn_current_calls(void);
void print_hostfn_summary(FILE *out);
void report_and_exit(int code);
void *import_data(const char *name);
void import_set_address(const char *name, void *addr);
void register_imports(const ImportDef *defs, int count);
ImportFn import_lookup(const char *name);
ImportFn import_lookup_any(const char *name);
void call_guest(Ctx *c, uint64_t addr);
uint64_t guest_function_of(uint64_t host_rip);
void print_import_summary(FILE *out);
void trace_printf(const char *fmt, ...);
void rpt_begin(void);
void rpt_end(void);
int rpt_printf(const char *fmt, ...);
void cxxrt_guest_region(uint64_t base, uint64_t size);
void cxxrt_mem_changed(uint64_t base, uint64_t size);
void mpj_frame_tick(void);
void mpj_core_release(void);   /* [mpj] system layer (core.c): a game thread gives up its core while it waits here */
void mpj_core_acquire(void);   /* [mpj] and takes it again before it returns to game code */
void mpj_report_threads(const char *why);   /* [mpj] system layer: guest threads' waits and positions (freeze watchdog) */      /* [mpj] system layer: count of game frames queued (frame-timed scripted input) */

#endif
