/* SPDX-License-Identifier: GPL-3.0-or-later
 * Audio layer test (NOTES > M9 design, tests): the renderer driven with hand-built revision-12 input blocks, no sound
 * device. 1) a PCM16 voice through sub mix -> final mix -> device sink comes out at its level on the left only;
 * 2) its wave buffer is released and the played-sample count is right; 3) at pitch 0.5 the same buffer lasts twice as
 * long; 4) ADPCM frames decode to the known values. Exit 0 = pass. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include "renderer.h"

void mpja_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n"); }

#define NV 4
enum { HDR = 0x40, BEH = 0x10, CH = NV * 0x70, VO = NV * 0x170, MIXS = 0x20 + 2 * 0x930, SINK = 0x140 };
static uint8_t in[HDR + BEH + CH + VO + MIXS + SINK];
static uint8_t out[0x40 + NV * 0x10 + 0x20 + 0xB0 + 0x10 + 0x10];
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void w64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void wf(uint8_t *p, float v) { memcpy(p, &v, 4); }

/* fmt 2 (pcm16) or 6 (adpcm); new: first update of the voice */
static void build(int fmt, const void *data, uint64_t size, uint32_t samples, float pitch, int is_new, int sent, const int16_t *coef) {
    memset(in, 0, sizeof in);
    w32(in, 0x3c564552); w32(in + 4, BEH); w32(in + 0xC, VO); w32(in + 0x10, CH); w32(in + 0x18, MIXS); w32(in + 0x1C, SINK);
    w32(in + 0x3C, sizeof in);
    uint8_t *ch = in + HDR + BEH, *vo = ch + CH, *mx = vo + VO, *sk = mx + MIXS;
    for (int i = 0; i < NV; i++) w32(ch + i * 0x70, (uint32_t)i);
    wf(ch + 4, 1.0f); ch[0x64] = 1;                                     /* resource 0 -> buffer 0 of its mix at full volume */
    uint8_t *v = vo;                                                    /* voice 0 */
    v[8] = (uint8_t)is_new; v[9] = 1; v[0xA] = 0; v[0xB] = (uint8_t)fmt;
    w32(v + 0xC, 48000); w32(v + 0x18, 1); wf(v + 0x1C, pitch); wf(v + 0x20, 1.0f);
    if (coef) { w64(v + 0x48, (uint64_t)(uintptr_t)coef); w64(v + 0x50, 32); }
    w32(v + 0x58, 1); w32(v + 0x5C, 0xFFFFFFFFu);
    uint8_t *wb = v + 0x60;
    w64(wb, (uint64_t)(uintptr_t)data); w64(wb + 8, size); w32(wb + 0x14, samples); wb[0x1A] = (uint8_t)sent;
    for (int k = 1; k < 4; k++) v[0x60 + k * 0x38 + 0x1A] = 1;
    w32(v + 0x140, 0); for (int c = 1; c < 6; c++) w32(v + 0x140 + c * 4, 0xFFFFFFFFu);
    w32(mx, 0x1234); w32(mx + 4, 2);                                     /* dirty-only header, two mixes */
    uint8_t *m0 = mx + 0x20, *m1 = m0 + 0x930;
    wf(m0, 1.0f); w32(m0 + 4, 48000); w32(m0 + 8, 6); m0[0xC] = 1; w32(m0 + 0x10, 0); w32(m0 + 0x924, 0x7FFFFFFF); w32(m0 + 0x928, 0xFFFFFFFFu);
    wf(m1, 1.0f); w32(m1 + 4, 48000); w32(m1 + 8, 24); m1[0xC] = 1; w32(m1 + 0x10, 1); wf(m1 + 0x24, 1.0f); w32(m1 + 0x924, 0); w32(m1 + 0x928, 0xFFFFFFFFu);
    sk[0] = 1; sk[1] = 1;                                                /* device sink, 6 inputs 0 1 4 5 2 3 */
    w32(sk + 0x20 + 0x100, 6); uint8_t map[6] = {0, 1, 4, 5, 2, 3}; memcpy(sk + 0x20 + 0x104, map, 6);
}
static MpjaRenderer *open_r(void) {
    uint8_t p[0x40] = {0};
    w32(p, 48000); w32(p + 4, 240); w32(p + 8, 30); w32(p + 0xC, 1); w32(p + 0x10, NV); w32(p + 0x14, 1); w32(p + 0x18, 0);
    return mpja_open(p);
}
static int update(MpjaRenderer *r) { char e[200] = ""; int bad = mpja_update(r, in, sizeof in, out, sizeof out, e, sizeof e); if (bad) printf("update: %s\n", e); return bad; }
static uint64_t played(void) { uint64_t v; memcpy(&v, out + 0x40, 8); return v; }
static uint32_t consumed(void) { uint32_t v; memcpy(&v, out + 0x48, 4); return v; }

int main(void) {
    int16_t frame[480];
    /* 1, 2: PCM16 constant 1000, 2400 samples = 10 frames */
    static int16_t pcm[2400]; for (int i = 0; i < 2400; i++) pcm[i] = 1000;
    MpjaRenderer *r = open_r();
    build(2, pcm, sizeof pcm, 2400, 1.0f, 1, 0, NULL); CHECK(!update(r), "update with a new PCM16 voice");
    mpja_render(r, frame);
    build(2, pcm, sizeof pcm, 2400, 1.0f, 0, 1, NULL); update(r);
    mpja_render(r, frame);
    CHECK(frame[200] == 1000 && frame[201] == 0, "PCM16 voice -> sub mix -> final mix -> sink: L %d (1000), R %d (0)", frame[200], frame[201]);
    for (int f = 2; f < 12; f++) mpja_render(r, frame);
    update(r);
    CHECK(consumed() == 1 && played() == 2400, "after 12 frames: wave buffers released %u (1), samples played %llu (2400)", consumed(), (unsigned long long)played());
    CHECK(frame[200] == 0, "starved voice is silent: %d", frame[200]);
    mpja_close(r);
    /* 3: pitch 0.5: 2400 samples last 20 frames */
    r = open_r();
    build(2, pcm, sizeof pcm, 2400, 0.5f, 1, 0, NULL); update(r);
    build(2, pcm, sizeof pcm, 2400, 0.5f, 0, 1, NULL);
    for (int f = 0; f < 19; f++) mpja_render(r, frame);
    update(r); uint32_t c19 = consumed();
    mpja_render(r, frame); mpja_render(r, frame); update(r);
    CHECK(c19 == 0 && consumed() == 1, "pitch 0.5: buffer still playing after 19 frames (%u), released after 21 (%u)", c19, consumed());
    mpja_close(r);
    /* 4: ADPCM: header scale 4, coefficient pair 0 = (2048, 0): every nibble 1 adds 16 to the last sample */
    static const int16_t coef[16] = {2048, 0};
    static uint8_t adpcm[8 * 20];
    for (int k = 0; k < 20; k++) { adpcm[k * 8] = 0x04; memset(adpcm + k * 8 + 1, 0x11, 7); }
    r = open_r();
    build(6, adpcm, sizeof adpcm, 14 * 20, 1.0f, 1, 0, coef); update(r);
    build(6, adpcm, sizeof adpcm, 14 * 20, 1.0f, 0, 1, coef);
    mpja_render(r, frame);
    /* resampler delay: output j is source j-2 (cubic between a[j+1] and a[j+2] over 3 history samples) */
    CHECK(frame[2 * 10] == 16 * 9 && frame[2 * 50] == 16 * 49, "ADPCM ramp: samples %d (144) and %d (784)", frame[20], frame[100]);
    mpja_close(r);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
