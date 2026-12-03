/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host handler tables. Each hle_*.c file defines one table; hle.c searches them all. */
#ifndef MPJ_HLE_H
#define MPJ_HLE_H
#include "mpjrt.h"

typedef struct { const char *name; HleFn fn; } HleEntry;

extern const HleEntry hle_fs_table[];
extern const HleEntry hle_account_table[];
extern const HleEntry hle_time_table[];
extern const HleEntry hle_oe_table[];
extern const HleEntry hle_misc_table[];
extern const HleEntry hle_net_table[];
extern const HleEntry hle_codec_table[];
extern const HleEntry hle_ro_table[];
extern const HleEntry hle_pl_table[];
extern const HleEntry hle_eh_table[];
extern HleEntry hle_movie_table[];              /* hle_movie.c: movie:: on Media Foundation (M9) */
extern const HleEntry hle_diag_table[];
extern const HleEntry hle_swkbd_table[];    /* hle_swkbd.c: nn::swkbd software keyboard as a Windows text box */
extern const HleEntry hle_ldn_table[];      /* hle_ldn.c: nn::ldn local wireless, logging stand-in (M10 C2 step 4) */
extern const HleEntry hle_libc_table[];     /* hle_libc.c: the sdk C library string / memory functions on the host (M11) */
extern const HleEntry hle_nettrace_table[]; /* hle_nettrace.c: trace of the engine's network module (online research step 2) */
int mpj_net_fake(void);                     /* hle_net.c: MPJ_NIFM_FAKE=1, a network is reported (test aid) */
int mpj_hle_addr_of_label(const char *name, uint64_t *addr);   /* hle.c: "<module>+0x<off>" -> guest address */
/* Keys of the game's own functions and data (translation/lifter/hlekeys.py): the source holds no game names or
 * addresses; the lifter resolves the keys in the player's copy into <work>/gen/hle_keys.txt. */
uint64_t mpj_key(const char *key);          /* hle.c: f: / d: key -> guest address (fatal when not resolved) */
const char *mpj_key_name(const char *key);  /* hle.c: h: key -> the symbol name, or NULL */
#define MPJ_KEY(k) __extension__({ static uint64_t mpj_key_a_; mpj_key_a_ ? mpj_key_a_ : (mpj_key_a_ = mpj_key(k)); })
extern const HleEntry hle_watch_table[];    /* hle_watch.c: diagnostic pass-through watch (MPJ_WATCH=1) */     /* hle_movie.c: nn::diag abort messages */       /* eh/nncxxrt.c: the C++ exception family */

/* mpj.ini in the work folder (created with defaults on first use) */
const char *mpj_ini(const char *key, const char *fallback);
int mpj_ini_set(const char *key, const char *value);         /* M10 A2: written to mpj.ini, and read back from now on */

#endif
