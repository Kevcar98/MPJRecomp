/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Witch Time's sdklift interface, reduced to what graphics/wt uses. Here the whole SDK is lifted (sdk.dll) and
 * mapped by the system layer; SDK_BASE is our sdk base and sdk_dispatch is an ordinary indirect call. */
#ifndef SDKLIFT_H
#define SDKLIFT_H
#include "runtime.h"
#include "hostrt.h"

extern uint64_t mpj_gfx_sdk_base;               /* set by graphics/compat/compat.c from the system layer */
#define SDK_BASE mpj_gfx_sdk_base

int sdk_image_ready(void);
ImportFn sdk_lifted(const char *name);
uint64_t sdk_symbol(const char *name);
void sdk_dispatch(Ctx *c, uint64_t addr);

#endif
