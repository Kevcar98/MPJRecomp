/* SPDX-License-Identifier: GPL-3.0-or-later
 * Audio layer entry (mpjaudio.dll, NOTES > M9 design): registers the renderer (renderer.c) as the audren service's backend
 * and plays each frame through an SDL3 audio stream (48 kHz, stereo, 16-bit) on the default sound device.
 * MPJ_AUDIO=0: not registered (the service stays silent). MPJ_VOLUME=0..100: output volume in percent (default 100). */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <SDL3/SDL.h>
#include "mpjrt.h"
#include "audio_backend.h"
#include "renderer.h"

typedef struct MpjAudioRenderer {
    MpjaRenderer *r;
    SDL_AudioStream *out;
    int16_t *frame;
    uint32_t nsamp, rate;
    float gain;
    LONG64 frames, starved;
    int peak;                           /* loudest sample this minute (log) */
} Out;

void mpja_log(const char *fmt, ...) {
    char b[512];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    mpj_log_to("audio.log", "%s", b);
}

static Out *volatile g_out;                /* the renderer that plays (the game opens one) */
/* M10 A2: the PC menu's Volume row, while the game runs (0..100); MPJ_VOLUME set by hand wins */
__declspec(dllexport) void mpjaudio_set_volume(int percent) {
    if (getenv("MPJ_VOLUME")) return;
    Out *o = g_out;
    if (o) o->gain = (float)(percent < 0 ? 0 : percent > 100 ? 100 : percent) / 100.0f;
}

static MpjAudioRenderer *be_open(const uint8_t *p) {
    Out *o = calloc(1, sizeof *o);
    o->r = mpja_open(p);
    o->rate = *(const uint32_t *)p; o->nsamp = *(const uint32_t *)(p + 4);
    o->frame = calloc((size_t)o->nsamp * 2, sizeof(int16_t));
    const char *v = getenv("MPJ_VOLUME");
    if (!v) { const char *mpj_ini(const char *key, const char *fallback); v = mpj_ini("volume", "100"); }      /* M10 A2: the PC menu's Volume row */
    o->gain = (float)atoi(v) / 100.0f;
    g_out = o;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) mpja_log("audio: SDL audio could not start: %s (silent)", SDL_GetError());
    else {
        SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)o->rate};
        o->out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (!o->out) mpja_log("audio: no sound device: %s (silent)", SDL_GetError());
        else { SDL_ResumeAudioStreamDevice(o->out); mpja_log("audio: playing on the default sound device, %u Hz stereo, %u samples a frame, volume %.0f%%", o->rate, o->nsamp, o->gain * 100.0f); }
    }
    return o;
}
static int be_update(MpjAudioRenderer *o, const uint8_t *in, uint64_t in_size, uint8_t *out, uint64_t out_size, char *err, size_t errn) {
    return mpja_update(o->r, in, in_size, out, out_size, err, errn);
}
static int be_frame(MpjAudioRenderer *o) {
    mpja_render(o->r, o->frame);
    o->frames++;
    if (!o->out) return -1;
    if (o->gain != 1.0f) for (uint32_t i = 0; i < o->nsamp * 2; i++) { float f = o->frame[i] * o->gain; o->frame[i] = (int16_t)(f > 32767 ? 32767 : f < -32768 ? -32768 : f); }
    for (uint32_t i = 0; i < o->nsamp * 2; i++) { int a = o->frame[i] < 0 ? -o->frame[i] : o->frame[i]; if (a > o->peak) o->peak = a; }
    int before = SDL_GetAudioStreamQueued(o->out);
    if (before == 0 && o->frames > 10) o->starved++;
    SDL_PutAudioStreamData(o->out, o->frame, (int)(o->nsamp * 4));
    if (o->frames % 12000 == 0) {                                       /* once a minute */
        mpja_log("audio: %lld frames, %lld times the device had run dry, %d ms queued, loudest sample %d (of 32767)", (long long)o->frames, (long long)o->starved, (int)((long long)before * 1000 / ((long long)o->rate * 4)), o->peak);
        o->starved = 0; o->peak = 0;
    }
    int q = SDL_GetAudioStreamQueued(o->out);
    return q < 0 ? -1 : (int)((long long)q * 1000 / ((long long)o->rate * 4));
}
static uint64_t be_elapsed(MpjAudioRenderer *o) { return mpja_elapsed_frames(o->r); }
static void be_close(MpjAudioRenderer *o) {
    if (g_out == o) g_out = NULL;
    if (o->out) SDL_DestroyAudioStream(o->out);
    mpja_close(o->r); free(o->frame); free(o);
}

static const MpjAudioBackend backend = {be_open, be_update, be_frame, be_elapsed, be_close};

__declspec(dllexport) int mpjaudio_init(void) {
    const char *e = getenv("MPJ_AUDIO");
    if (e && e[0] == '0') { mpj_log("audio: MPJ_AUDIO=0: the audio renderer stays silent"); return 0; }
    mpj_audio_set_backend(&backend);
    return 0;
}
