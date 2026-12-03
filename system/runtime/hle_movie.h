/* SPDX-License-Identifier: GPL-3.0-or-later
 * movie:: on Media Foundation (hle_movie.c): the calls it makes into the game's movie::Buffer / movie::MediaData and
 * nn::os events. The runtime uses the SDK's lifted functions; tests put host stand-ins in (mpj_movie_set_glue). */
#ifndef MPJ_HLE_MOVIE_H
#define MPJ_HLE_MOVIE_H
#include "mpjrt.h"

typedef struct {
    uint64_t (*buf_base)(Ctx *c, uint64_t buf);                          /* movie::Buffer::Base() */
    uint64_t (*buf_capacity)(Ctx *c, uint64_t buf);                      /* Capacity() */
    void (*buf_set_range)(Ctx *c, uint64_t buf, int32_t offset, int32_t size);
    void (*buf_set_data)(Ctx *c, uint64_t buf, uint64_t data, uint64_t capacity);   /* SetDataAndCapacity */
    void (*md_clear)(Ctx *c, uint64_t md);                               /* movie::MediaData */
    void (*md_i32)(Ctx *c, uint64_t md, const char *key, int32_t v);
    void (*md_i64)(Ctx *c, uint64_t md, const char *key, int64_t v);
    void (*md_str)(Ctx *c, uint64_t md, const char *key, const char *v);
    int (*md_find_i32)(Ctx *c, uint64_t md, const char *key, int32_t *v);
    void (*signal)(Ctx *c, uint64_t event);                              /* nn::os::SignalEvent */
} MovieGlue;
void mpj_movie_set_glue(const MovieGlue *glue);                         /* NULL: the SDK's functions */
void mpj_movie_init(void);

#endif
