/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] What Witch Time's nncxxrt.c / nnunwind.c take from Witch Time's own runtime (hostrt.h), mapped onto the system
 * layer of this project (NOTES > M7d design). Same approach as graphics/compat/. */
#ifndef MPJ_EH_COMPAT_H
#define MPJ_EH_COMPAT_H

#include <stdio.h>
#include "mpjrt.h"

#define printf(...) mpj_log(__VA_ARGS__)                                /* console lines -> run/mpj.log and stderr */
#define trace_printf(...) mpj_log_to("cxx.log", __VA_ARGS__)
uint64_t mpj_guest_function_of(uint64_t rip);                           /* modules.c */
#define guest_function_of(rip) mpj_guest_function_of(rip)

/* guest call that keeps x30 (cxxrt_call saves and restores it itself) */
#define call_guest(c, addr) call_indirect((c), (addr))

/* hle.c: the host-function name of this host thread, restored when a handler is left by longjmp */
const char *mpj_hle_name_get(void);
void mpj_hle_name_set(const char *name);

/* modules.c: the resume entry `u_<fn>` of the lifted function that owns landing pad lp, from the resume table of the
 * module that contains lp; NULL when there is none */
void (*mpj_resume_entry(uint64_t lp))(Ctx *, uint64_t);

#endif
