/* SPDX-License-Identifier: GPL-3.0-or-later
 * The audio layer (audio/ -> mpjaudio.dll, NOTES > M9 design) behind the audren service (srv_audio.c). The service keeps
 * the IPC commands, the system event and the frame clock; the layer keeps the renderer's state, mixes and plays.
 * Without a layer (no mpjaudio.dll, or MPJ_AUDIO=0) the service stays silent (M7c behaviour). */
#ifndef MPJ_AUDIO_BACKEND_H
#define MPJ_AUDIO_BACKEND_H
#include <stdint.h>
#include <stddef.h>

typedef struct MpjAudioRenderer MpjAudioRenderer;
typedef struct {
    /* params: the OpenAudioRenderer parameter block (rate, sample count, mix buffers, sub mixes, voices, sinks, effects, ...) */
    MpjAudioRenderer *(*open)(const uint8_t *params);
    /* one RequestUpdate: applies the input block, writes the whole output block. 0 = ok; else err holds why */
    int (*update)(MpjAudioRenderer *r, const uint8_t *in, uint64_t in_size, uint8_t *out, uint64_t out_size, char *err, size_t errn);
    /* one audio frame (sample count samples): mixes and queues it for the speakers. Returns the milliseconds queued at the
     * device after it, which the frame clock uses to follow the sound card */
    int (*frame)(MpjAudioRenderer *r);
    uint64_t (*elapsed_frames)(MpjAudioRenderer *r);
    void (*close)(MpjAudioRenderer *r);
} MpjAudioBackend;

#ifdef __cplusplus
extern "C" {
#endif
void mpj_audio_set_backend(const MpjAudioBackend *b);      /* mpjrt: called by mpjaudio_init */
#ifdef __cplusplus
}
#endif
#endif
