/* SPDX-License-Identifier: GPL-3.0-or-later
 * Audio layer: the renderer (renderer.c) without any output, so the test can drive it. */
#ifndef MPJA_RENDERER_H
#define MPJA_RENDERER_H
#include <stdint.h>
#include <stddef.h>

typedef struct MpjaRenderer MpjaRenderer;
MpjaRenderer *mpja_open(const uint8_t *params);           /* the OpenAudioRenderer parameter block */
int mpja_update(MpjaRenderer *r, const uint8_t *in, uint64_t in_size, uint8_t *out, uint64_t out_size, char *err, size_t errn);
void mpja_render(MpjaRenderer *r, int16_t *stereo);       /* one frame: sample count x 2 interleaved samples */
uint64_t mpja_elapsed_frames(MpjaRenderer *r);
void mpja_close(MpjaRenderer *r);
void mpja_log(const char *fmt, ...);                      /* mpjaudio.c: to run/audio.log */
#endif
