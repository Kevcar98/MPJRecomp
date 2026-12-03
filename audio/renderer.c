/* SPDX-License-Identifier: GPL-3.0-or-later
 * Audio layer (NOTES > M9 design): the console's audio renderer, mixed on the host and played through SDL3.
 *
 * The game's user-side renderer library (lifted) sends one input block per update (audren RequestUpdate, srv_audio.c);
 * here it is applied to the renderer's state and the output block is written; every 5 ms frame the voices are decoded
 * (ADPCM, PCM16, PCM float), resampled to 48 kHz, filtered (voice biquads), ramped to their volume, added into mix
 * buffers by their channel resources' mix volumes, the sub mixes are added into their destination mixes, the final mix
 * goes to the device sink (5.1 folded to stereo) and the frame is queued at the sound card.
 *
 * Formats and behaviour follow Ryujinx's audio renderer (MIT, Copyright (c) Ryujinx Team and Contributors; read from
 * the Ryubing repository at git.ryujinx.app, see THIRD_PARTY.md): parameter layouts (revision 12: VoiceInParameter1,
 * channel resources, effects version 2, dirty-only mixes, device sinks), the wave buffer / voice state rules
 * (VoiceInfo, DataSourceHelper.ProcessWaveBuffers), the ADPCM decoder (AdpcmHelper), the voice biquad (BiquadFilterHelper),
 * the volume / mix ramps and the default 5.1 down-mix coefficients. Rewritten in C, not copied.
 * Differences, on purpose for now: the resampler is a 4-point cubic (the console's polyphase filter is not ported); no
 * effects (they pass the dry sound); no splitters (logged); no depop; no performance data. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "renderer.h"

#define NWB 4                       /* wave buffers per voice */
#define MAXBUF 24                   /* mix buffers a mix can have */
#define VOICE_IN 0x170
#define CHAN_IN 0x70
#define POOL_IN 0x20
#define MIX_IN 0x930
#define SINK_IN 0x140
#define EFFECT_IN 0xC0

enum { S_STARTED, S_STOPPED, S_STOPPING, S_PAUSED };

typedef struct {
    uint64_t addr, size, ctx_addr, ctx_size;
    uint32_t start, end, loop_start, loop_end;
    int32_t loop_count;
    uint8_t loop, eos;
    uint8_t sent;                   /* already handed to the DSP (Ryujinx: IsSendToAudioProcessor) */
} WaveBuf;

typedef struct {                    /* the DSP's state of one channel resource (Ryujinx: VoiceState) */
    uint64_t played;
    uint32_t consumed;
    int offset, wbi, loops;
    uint8_t valid[NWB];
    double frac;
    int16_t ps, h0, h1;             /* ADPCM: predictor/scale, history */
    float hist[3];                  /* resampler: the last three source samples */
    float bq[2][2];                 /* voice biquads */
} VState;

typedef struct { float mix[MAXBUF], prev[MAXBUF]; uint8_t used; } ChanRes;

typedef struct {
    uint8_t is_new, play, prev_play, fmt, src;
    uint32_t rate, channels;
    float pitch, vol, prev_vol;
    struct { uint8_t on; float n[3], d[2]; } bq[2];
    uint8_t bq_was[2];
    uint64_t ds_addr, ds_size;
    int32_t mix_id;
    uint32_t splitter, flush, wbuf_index;
    uint16_t dec;
    WaveBuf wb[NWB];
    int32_t chan[6];
} Voice;

typedef struct {
    float volume;
    uint32_t nbuf, off, neff;
    int32_t dst;
    uint32_t dst_spl;
    uint8_t used;
    float mat[MAXBUF][MAXBUF];
} Mix;

struct MpjaRenderer {
    uint32_t rate, nsamp, nbuf, nmix, nvoice, nsink, neff;
    Voice *v;
    ChanRes *cr;
    VState *vs;                     /* per channel resource */
    Mix *mix;
    struct { uint8_t used, type, ninput, input[6], downmix; float dm[4]; } sink[4];
    uint8_t *eff_on;                /* last enabled flag per effect slot (output status) */
    float *buf;                     /* nbuf x nsamp, then 6 voice channel scratch buffers */
    uint64_t frames;
    int warned_splitter, warned_rate;
};

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static int16_t rd16(const uint8_t *p) { int16_t v; memcpy(&v, p, 2); return v; }
static float rdf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static const uint8_t *gptr(uint64_t a) { return (const uint8_t *)(uintptr_t)a; }   /* guest addresses are host addresses */

/* ---------------------------------------------------------------- open / close */
MpjaRenderer *mpja_open(const uint8_t *p) {
    MpjaRenderer *r = calloc(1, sizeof *r);
    r->rate = rd32(p); r->nsamp = rd32(p + 4); r->nbuf = rd32(p + 8); r->nmix = rd32(p + 0xC) + 1;
    r->nvoice = rd32(p + 0x10); r->nsink = rd32(p + 0x14); r->neff = rd32(p + 0x18);
    if (r->nsink > 4) r->nsink = 4;
    r->v = calloc(r->nvoice + 1, sizeof *r->v);
    r->cr = calloc(r->nvoice + 1, sizeof *r->cr);
    r->vs = calloc(r->nvoice + 1, sizeof *r->vs);
    r->mix = calloc(r->nmix, sizeof *r->mix);
    r->eff_on = calloc(r->neff + 1, 1);
    r->buf = calloc((size_t)(r->nbuf + 6) * r->nsamp, sizeof(float));
    for (uint32_t i = 0; i < r->nvoice; i++) { r->v[i].play = S_STOPPED; r->v[i].prev_play = S_STOPPED; for (int k = 0; k < NWB; k++) r->v[i].wb[k].sent = 1; }
    for (uint32_t i = 0; i < r->nmix; i++) r->mix[i].dst = 0x7FFFFFFF;
    return r;
}
void mpja_close(MpjaRenderer *r) {
    if (!r) return;
    free(r->v); free(r->cr); free(r->vs); free(r->mix); free(r->eff_on); free(r->buf); free(r);
}
uint64_t mpja_elapsed_frames(MpjaRenderer *r) { return r->frames; }

/* ---------------------------------------------------------------- update (input block -> state, output block) */
static void voice_reset_states(MpjaRenderer *r, Voice *v) {
    for (uint32_t c = 0; c < v->channels && c < 6; c++) {
        int id = v->chan[c];
        if (id < 0 || (uint32_t)id >= r->nvoice) continue;
        memset(&r->vs[id], 0, sizeof r->vs[id]);
        memcpy(r->cr[id].prev, r->cr[id].mix, sizeof r->cr[id].prev);
    }
}

int mpja_update(MpjaRenderer *r, const uint8_t *ib, uint64_t in_size, uint8_t *ob, uint64_t out_size, char *err, size_t errn) {
    if (in_size < 0x40) { snprintf(err, errn, "input block of %llu bytes", (unsigned long long)in_size); return 1; }
    uint32_t revision = rd32(ib), beh_sz = rd32(ib + 4), pool_sz = rd32(ib + 8), voice_sz = rd32(ib + 0xC), chan_sz = rd32(ib + 0x10),
             eff_sz = rd32(ib + 0x14), mix_sz = rd32(ib + 0x18), sink_sz = rd32(ib + 0x1C), perf_sz = rd32(ib + 0x20), spl_sz = rd32(ib + 0x24);
    (void)perf_sz;
    if (voice_sz != r->nvoice * VOICE_IN || chan_sz != r->nvoice * CHAN_IN || pool_sz % POOL_IN || (eff_sz && eff_sz != r->neff * EFFECT_IN) ||
        (sink_sz && sink_sz != r->nsink * SINK_IN)) {
        snprintf(err, errn, "input sizes do not fit revision-12 layouts (voices %u, channels %u, pools %u, effects %u, sinks %u; revision 0x%x)",
                 voice_sz, chan_sz, pool_sz, eff_sz, sink_sz, revision);
        return 1;
    }
    const uint8_t *pools = ib + 0x40 + beh_sz, *chans = pools + pool_sz, *voices = chans + chan_sz, *effects = voices + voice_sz,
                  *mixes = effects + eff_sz + spl_sz, *sinks = mixes + mix_sz;
    uint32_t npools = pool_sz / POOL_IN;

    /* output layout: the combination whose total equals the SDK's output buffer (as the silent renderer found it) */
    static const uint32_t eff_out[2] = {0x10, 0x90}, err_out[2] = {0xB0, 0}, ri_out[2] = {0x10, 0}, pf_out[2] = {0x10, 0};
    uint32_t fixed = 0x40 + npools * 0x10 + r->nvoice * 0x10 + r->nsink * 0x20, e_el = 0, eo = 0, ri = 0, pf = 0;
    int found = 0;
    for (int a = 0; a < 2 && !found; a++) for (int b = 0; b < 2 && !found; b++) for (int d = 0; d < 2 && !found; d++) for (int f = 0; f < 2 && !found; f++)
        if (fixed + r->neff * eff_out[a] + err_out[b] + ri_out[d] + pf_out[f] == out_size) { e_el = eff_out[a]; eo = err_out[b]; ri = ri_out[d]; pf = pf_out[f]; found = 1; }
    if (!found) { snprintf(err, errn, "no known output layout fits %llu bytes", (unsigned long long)out_size); return 1; }

    /* channel resources (index = resource id) */
    for (uint32_t i = 0; i < r->nvoice; i++) {
        const uint8_t *c = chans + (size_t)i * CHAN_IN;
        uint32_t id = rd32(c);
        if (id >= r->nvoice) continue;
        memcpy(r->cr[id].mix, c + 4, sizeof r->cr[id].mix);
        r->cr[id].used = c[0x64];
    }
    memset(ob, 0, out_size);
    uint8_t *o = ob + 0x40;
    for (uint32_t i = 0; i < npools; i++, o += 0x10) {                     /* memory pools: attach / detach requests granted */
        uint32_t s = rd32(pools + (size_t)i * POOL_IN + 0x10);
        uint32_t ns = s == 4 ? 5 : s == 2 ? 3 : s;
        memcpy(o, &ns, 4);
    }
    /* voices (index = voice slot) */
    for (uint32_t i = 0; i < r->nvoice; i++, o += 0x10) {
        const uint8_t *p = voices + (size_t)i * VOICE_IN;
        if (!p[9]) continue;                                               /* not in use: status stays zero */
        Voice *v = &r->v[i];
        if (p[8]) {                                                        /* new: everything starts over */
            memset(v, 0, sizeof *v);
            v->play = v->prev_play = S_STOPPED;
            for (int k = 0; k < NWB; k++) v->wb[k].sent = 1;
            v->is_new = 1;
        }
        uint8_t user = p[0xA];                                             /* 0 start, 1 stop, 2 pause */
        v->prev_play = v->play;
        if (user == 0) v->play = S_STARTED;
        else if (user == 1) { if (v->play != S_STOPPED) v->play = S_STOPPING; }
        else if (user == 2) v->play = S_PAUSED;
        v->fmt = p[0xB]; v->rate = rd32(p + 0xC); v->channels = rd32(p + 0x18);
        if (v->channels > 6) v->channels = 6;
        v->pitch = rdf(p + 0x1C); v->vol = rdf(p + 0x20);
        for (int k = 0; k < 2; k++) {
            const uint8_t *b = p + 0x24 + k * 0xC;
            v->bq[k].on = b[0];
            for (int j = 0; j < 3; j++) v->bq[k].n[j] = rd16(b + 2 + j * 2) / 16384.0f;
            for (int j = 0; j < 2; j++) v->bq[k].d[j] = rd16(b + 8 + j * 2) / 16384.0f;
        }
        v->ds_addr = rd64(p + 0x48); v->ds_size = rd64(p + 0x50);
        v->mix_id = (int32_t)rd32(p + 0x58); v->splitter = rd32(p + 0x5C);
        for (int c = 0; c < 6; c++) v->chan[c] = (int32_t)rd32(p + 0x140 + c * 4);
        v->flush += p[0x159]; v->wbuf_index = rd32(p + 0x40) % NWB;
        memcpy(&v->dec, p + 0x15C, 2);
        v->src = p[0x15E];
        if (p[8]) for (uint32_t c = 0; c < v->channels; c++) { int id = v->chan[c]; if (id >= 0 && (uint32_t)id < r->nvoice) memset(r->vs[id].valid, 0, NWB); }
        for (int k = 0; k < NWB; k++) {                                    /* wave buffers the client has not sent before */
            const uint8_t *w = p + 0x60 + k * 0x38;
            if (w[0x1A]) continue;                                         /* SentToServer */
            WaveBuf *b = &v->wb[k];
            b->addr = rd64(w); b->size = rd64(w + 8); b->start = rd32(w + 0x10); b->end = rd32(w + 0x14);
            b->loop = w[0x18]; b->eos = w[0x19]; b->loop_count = (int32_t)rd32(w + 0x1C);
            b->ctx_addr = rd64(w + 0x20); b->ctx_size = rd64(w + 0x28); b->loop_start = rd32(w + 0x30); b->loop_end = rd32(w + 0x34);
            b->sent = 0;
        }
        if (!p[8] && !v->is_new && v->channels && v->chan[0] >= 0 && (uint32_t)v->chan[0] < r->nvoice) {
            VState *s = &r->vs[v->chan[0]];
            memcpy(o, &s->played, 8); memcpy(o + 8, &s->consumed, 4);
        }
    }
    /* effects: their state reported, the sound passes dry */
    for (uint32_t i = 0; i < r->neff; i++, o += e_el) {
        const uint8_t *e = effects + (size_t)i * EFFECT_IN;
        if (eff_sz) r->eff_on[i] = e[2];
        o[0] = r->eff_on[i] ? 2 : 3;
    }
    /* splitter: not routed (logged once) */
    if (spl_sz >= 0x20 && rd32(effects + eff_sz + 4) && !r->warned_splitter) { r->warned_splitter = 1; mpja_log("audio: the game uses splitters (%u); voices routed through them are not heard yet", rd32(effects + eff_sz + 4)); }
    /* mixes: dirty-only form (a 0x20 header with the count, then the changed mixes) */
    if (mix_sz >= 0x20) {
        uint32_t n = rd32(mixes + 4);
        for (uint32_t i = 0; i < n && 0x20 + (size_t)(i + 1) * MIX_IN <= mix_sz; i++) {
            const uint8_t *m = mixes + 0x20 + (size_t)i * MIX_IN;
            int32_t id = (int32_t)rd32(m + 0x10);
            if (id < 0 || (uint32_t)id >= r->nmix) continue;
            Mix *x = &r->mix[id];
            x->volume = rdf(m); x->nbuf = rd32(m + 8); if (x->nbuf > MAXBUF) x->nbuf = MAXBUF;
            x->used = m[0xC]; x->neff = rd32(m + 0x14);
            memcpy(x->mat, m + 0x24, sizeof x->mat);
            x->dst = (int32_t)rd32(m + 0x924); x->dst_spl = rd32(m + 0x928);
        }
        uint32_t off = 0;
        for (uint32_t i = 0; i < r->nmix; i++) { r->mix[i].off = off; off += r->mix[i].nbuf; }
    }
    /* sinks */
    for (uint32_t i = 0; i < r->nsink && sink_sz; i++) {
        const uint8_t *s = sinks + (size_t)i * SINK_IN, *d = s + 0x20;
        r->sink[i].type = s[0]; r->sink[i].used = s[1];
        if (s[0] == 1) {
            r->sink[i].ninput = (uint8_t)rd32(d + 0x100); if (r->sink[i].ninput > 6) r->sink[i].ninput = 6;
            memcpy(r->sink[i].input, d + 0x104, 6);
            r->sink[i].downmix = d[0x10B];
            memcpy(r->sink[i].dm, d + 0x10C, 16);
        }
    }
    o += (size_t)r->nsink * 0x20 + pf + eo;
    if (ri) memcpy(o, &r->frames, 8);
    uint32_t hdr[16] = {0};
    hdr[0] = revision; hdr[1] = eo; hdr[2] = npools * 0x10; hdr[3] = r->nvoice * 0x10; hdr[5] = r->neff * e_el;
    hdr[7] = r->nsink * 0x20; hdr[8] = pf; hdr[10] = ri; hdr[15] = (uint32_t)out_size;
    memcpy(ob, hdr, 0x40);
    return 0;
}

/* ---------------------------------------------------------------- decoding (Ryujinx AdpcmHelper / DataSourceHelper) */
static int16_t sat16(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static int adpcm_nibbles(int samples) { return samples % 14 + 16 * (samples / 14) + (samples % 14 ? 2 : 0); }

/* count samples from sample `offset` of the wave buffer's [start, end) range */
static int decode_adpcm(float *out, const uint8_t *in, uint64_t in_size, int start, int end, int offset, int count, const int16_t *coef, int ncoef, VState *s) {
    if (!in || end < start) return 0;
    int n = end - start - offset; if (n > count) n = count; if (n <= 0) return 0;
    int ps = s->ps, scale = ps & 15, ci = (ps >> 4) & 15;
    int c0 = ci * 2 + 1 < ncoef ? coef[ci * 2] : 0, c1 = ci * 2 + 1 < ncoef ? coef[ci * 2 + 1] : 0;
    int h0 = s->h0, h1 = s->h1, nib = adpcm_nibbles(offset + start), done = 0;
    while (done < n) {
        if ((uint64_t)(nib / 2) >= in_size) break;                          /* past the buffer: stop (a broken buffer) */
        if (nib % 16 == 0) {
            ps = in[nib / 2]; scale = ps & 15; ci = (ps >> 4) & 15;
            c0 = ci * 2 + 1 < ncoef ? coef[ci * 2] : 0; c1 = ci * 2 + 1 < ncoef ? coef[ci * 2 + 1] : 0;
            nib += 2;
            continue;
        }
        int byte = in[nib / 2], v = (nib & 1) ? ((byte << 28) >> 28) : ((byte << 24) >> 28);
        nib++;
        int x = (v * (2048 << scale) + c0 * h0 + c1 * h1 + 1024) >> 11;
        int16_t sv = sat16(x);
        h1 = h0; h0 = sv;
        out[done++] = sv;
    }
    s->ps = (int16_t)ps; s->h0 = (int16_t)h0; s->h1 = (int16_t)h1;
    return done;
}
static int decode_pcm(float *out, const uint8_t *in, uint64_t in_size, int start, int end, int offset, int count, int ci, int ch, int fmt) {
    if (!in || end < start) return 0;
    int n = end - start - offset; if (n > count) n = count; if (n <= 0) return 0;
    int bps = fmt == 5 ? 4 : 2;
    for (int k = 0; k < n; k++) {
        uint64_t at = ((uint64_t)(start + offset + k) * (uint64_t)ch + (uint64_t)ci) * (uint64_t)bps;
        if (at + (uint64_t)bps > in_size) return k;
        if (fmt == 5) { float f; memcpy(&f, in + at, 4); out[k] = f * 32767.0f; }
        else out[k] = rd16(in + at);
    }
    return n;
}

static void end_of_buffer(VState *s, WaveBuf *b, uint64_t *played) {
    s->valid[s->wbi] = 0; s->loops = 0; s->consumed++;
    s->wbi = (s->wbi + 1) % NWB;
    if (b->eos) *played = 0;
}

/* `need` source samples of one channel into src (zeros where the voice starves) */
static void fetch(MpjaRenderer *r, Voice *v, VState *s, int ci, float *src, int need) {
    int y = 0;
    uint64_t played = s->played;
    const int16_t *coef = v->ds_addr ? (const int16_t *)gptr(v->ds_addr) : NULL;
    int ncoef = coef ? (int)(v->ds_size / 2 < 16 ? v->ds_size / 2 : 16) : 0;
    (void)r;
    while (y < need) {
        if (!s->valid[s->wbi]) break;                                      /* starving */
        WaveBuf *b = &v->wb[s->wbi];
        if (s->offset == 0 && v->fmt == 6 && b->ctx_addr && b->ctx_size >= 6) {      /* the buffer's own ADPCM start context */
            const uint8_t *c = gptr(b->ctx_addr); s->ps = rd16(c); s->h0 = rd16(c + 2); s->h1 = rd16(c + 4);
        }
        int ts, te;
        if (s->loops > 0 && b->loop_start && b->loop_end && b->loop_start <= b->loop_end) { ts = (int)b->loop_start; te = (int)b->loop_end; }
        else { ts = (int)b->start; te = (int)b->end; }
        int got;
        if (v->fmt == 6) got = decode_adpcm(src + y, b->addr ? gptr(b->addr) : NULL, b->size, ts, te, s->offset, need - y, coef, ncoef, s);
        else if (v->fmt == 2 || v->fmt == 5) got = decode_pcm(src + y, b->addr ? gptr(b->addr) : NULL, b->size, ts, te, s->offset, need - y, ci, (int)(v->channels ? v->channels : 1), v->fmt);
        else { got = 0; }
        y += got; s->offset += got; played += (uint64_t)got;
        if (s->offset >= te - ts || got == 0) {
            s->offset = 0;
            if (b->loop) {
                s->loops++;
                if (b->loop_count >= 0 && (got == 0 || s->loops > b->loop_count)) end_of_buffer(s, b, &played);
                if (got == 0) break;
                if (v->dec & 1) played = 0;
            } else end_of_buffer(s, b, &played);
        }
    }
    for (; y < need; y++) src[y] = 0;
    s->played = played;
}

/* one channel of a voice: frame of nsamp samples at 48 kHz into out */
static void voice_channel(MpjaRenderer *r, Voice *v, VState *s, int ci, float *out) {
    double ratio = (double)(v->rate ? v->rate : r->rate) / (double)r->rate * (v->pitch > 0 ? v->pitch : 1.0);
    int n = (int)r->nsamp, need = (int)floor(s->frac + ratio * n);
    if (need < 0) need = 0;
    if (need > 0x3F00) { if (!r->warned_rate) { r->warned_rate = 1; mpja_log("audio: a voice asks %d source samples a frame (rate %u, pitch %.2f): clamped", need, v->rate, v->pitch); } need = 0x3F00; }
    static __thread float a[0x3F00 + 8];
    a[0] = s->hist[0]; a[1] = s->hist[1]; a[2] = s->hist[2];
    fetch(r, v, s, ci, a + 3, need);
    double x = s->frac;
    for (int i = 0; i < n; i++, x += ratio) {                              /* 4-point cubic between a[k+1] and a[k+2] */
        int k = (int)x; float t = (float)(x - k);
        float p0 = a[k], p1 = a[k + 1], p2 = a[k + 2], p3 = a[k + 3];
        out[i] = p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
    }
    s->frac = s->frac + ratio * n - need;
    if (s->frac < 0) s->frac = 0;
    s->hist[0] = a[need]; s->hist[1] = a[need + 1]; s->hist[2] = a[need + 2];
}

/* ---------------------------------------------------------------- one frame */
static void ramp_add(float *dst, const float *src, int n, float v0, float v1) {
    float d = (v1 - v0) / (float)n, v = v0;
    for (int i = 0; i < n; i++, v += d) dst[i] += src[i] * v;
}

/* the voice's per-frame state change (Ryujinx VoiceInfo.UpdateParametersForCommandGeneration); 1 = it plays this frame */
static int voice_prepare(MpjaRenderer *r, Voice *v, int *was_playing) {
    *was_playing = 0;
    if (v->is_new) { voice_reset_states(r, v); v->prev_vol = v->vol; v->is_new = 0; }
    VState *ss[6]; int nc = 0;
    for (uint32_t c = 0; c < v->channels; c++) { int id = v->chan[c]; if (id >= 0 && (uint32_t)id < r->nvoice) ss[nc++] = &r->vs[id]; }
    if (!nc) return 0;
    if (v->flush) {                                                         /* FlushWaveBuffers */
        int idx = (int)v->wbuf_index;
        for (uint32_t f = 0; f < v->flush && f < NWB; f++) {
            for (int c = 0; c < nc; c++) if (ss[c]->valid[idx]) { ss[c]->wbi = (ss[c]->wbi + 1) % NWB; ss[c]->consumed++; ss[c]->valid[idx] = 0; }
            v->wb[idx].sent = 1;
            idx = (idx + 1) % NWB;
        }
        v->flush = 0;
    }
    switch (v->play) {
    case S_STARTED:
        for (int k = 0; k < NWB; k++) if (!v->wb[k].sent) { for (int c = 0; c < nc; c++) ss[c]->valid[k] = 1; v->wb[k].sent = 1; }
        for (int k = 0; k < NWB; k++) if (ss[0]->valid[k]) return 1;
        return 0;
    case S_STOPPING:
        for (int k = 0; k < NWB; k++) {
            v->wb[k].sent = 1;
            for (int c = 0; c < nc; c++) { if (ss[c]->valid[k]) { ss[c]->wbi = (ss[c]->wbi + 1) % NWB; ss[c]->consumed++; } ss[c]->valid[k] = 0; }
        }
        for (int c = 0; c < nc; c++) { ss[c]->offset = 0; ss[c]->played = 0; ss[c]->frac = 0; memset(ss[c]->hist, 0, sizeof ss[c]->hist); ss[c]->ps = ss[c]->h0 = ss[c]->h1 = 0; }
        v->play = S_STOPPED;
        *was_playing = v->prev_play == S_STARTED;
        return 0;
    default:
        *was_playing = v->prev_play == S_STARTED;
        return 0;
    }
}

static int mix_depth(MpjaRenderer *r, uint32_t id) {
    int d = 0;
    while (id != 0 && id < r->nmix && d < 32) { int32_t t = r->mix[id].dst; if (t < 0 || (uint32_t)t >= r->nmix) break; id = (uint32_t)t; d++; }
    return d;
}

void mpja_render(MpjaRenderer *r, int16_t *stereo) {
    int n = (int)r->nsamp;
    float *mb = r->buf, *tmp = r->buf + (size_t)r->nbuf * n;
    memset(mb, 0, sizeof(float) * (size_t)r->nbuf * n);
    for (uint32_t i = 0; i < r->nvoice; i++) {
        Voice *v = &r->v[i];
        if (!v->channels) continue;
        int was;
        int playing = voice_prepare(r, v, &was);
        if (was) v->prev_vol = 0;
        if (!playing) continue;
        if (v->mix_id < 0 || (uint32_t)v->mix_id >= r->nmix) {
            if (v->splitter != 0xFFFFFFFFu && !r->warned_splitter) { r->warned_splitter = 1; mpja_log("audio: a voice is routed through a splitter: not heard yet"); }
            for (uint32_t c = 0; c < v->channels; c++) { int id = v->chan[c]; if (id >= 0 && (uint32_t)id < r->nvoice) voice_channel(r, v, &r->vs[id], (int)c, tmp); }   /* consumed as heard */
            v->prev_vol = v->vol;
            continue;
        }
        Mix *m = &r->mix[v->mix_id];
        for (uint32_t c = 0; c < v->channels; c++) {
            int id = v->chan[c];
            if (id < 0 || (uint32_t)id >= r->nvoice) continue;
            VState *s = &r->vs[id];
            voice_channel(r, v, s, (int)c, tmp);
            for (int k = 0; k < 2; k++) {                                   /* voice biquads (transposed direct form II) */
                if (!v->bq[k].on) { v->bq_was[k] = 0; continue; }
                if (!v->bq_was[k]) { s->bq[k][0] = s->bq[k][1] = 0; v->bq_was[k] = 1; }
                float a0 = v->bq[k].n[0], a1 = v->bq[k].n[1], a2 = v->bq[k].n[2], b1 = v->bq[k].d[0], b2 = v->bq[k].d[1], z0 = s->bq[k][0], z1 = s->bq[k][1];
                for (int j = 0; j < n; j++) { float x = tmp[j], y = x * a0 + z0; z0 = x * a1 + y * b1 + z1; z1 = x * a2 + y * b2; tmp[j] = y; }
                s->bq[k][0] = z0; s->bq[k][1] = z1;
            }
            float d = (v->vol - v->prev_vol) / (float)n, vol = v->prev_vol;  /* volume ramp */
            for (int j = 0; j < n; j++, vol += d) tmp[j] *= vol;
            ChanRes *cr = &r->cr[id];
            for (uint32_t b = 0; b < m->nbuf; b++)
                if (cr->mix[b] != 0.0f || cr->prev[b] != 0.0f) ramp_add(mb + (size_t)(m->off + b) * n, tmp, n, cr->prev[b], cr->mix[b]);
            memcpy(cr->prev, cr->mix, sizeof cr->prev);
        }
        v->prev_vol = v->vol;
    }
    /* sub mixes, deepest first, into their destinations */
    for (int depth = 8; depth >= 1; depth--)
        for (uint32_t id = 1; id < r->nmix; id++) {
            Mix *m = &r->mix[id];
            if (!m->used || mix_depth(r, id) != depth || m->dst < 0 || (uint32_t)m->dst >= r->nmix) continue;
            Mix *dm = &r->mix[m->dst];
            for (uint32_t b = 0; b < m->nbuf; b++)
                for (uint32_t d = 0; d < dm->nbuf; d++) {
                    float vol = m->volume * m->mat[b][d];
                    if (vol == 0.0f) continue;
                    float *src = mb + (size_t)(m->off + b) * n, *dst = mb + (size_t)(dm->off + d) * n;
                    for (int j = 0; j < n; j++) dst[j] += src[j] * vol;
                }
        }
    Mix *fm = &r->mix[0];
    if (fm->volume != 1.0f && fm->used)
        for (uint32_t b = 0; b < fm->nbuf; b++) for (int j = 0; j < n; j++) mb[(size_t)(fm->off + b) * n + j] *= fm->volume;
    /* device sink: 5.1 folded to stereo (Ryujinx's default coefficients unless the game gives its own) */
    memset(stereo, 0, sizeof(int16_t) * 2 * (size_t)n);
    for (uint32_t i = 0; i < r->nsink; i++) {
        if (!r->sink[i].used || r->sink[i].type != 1 || !r->sink[i].ninput) continue;
        const uint8_t *in = r->sink[i].input;
        float *ch[6];
        for (int c = 0; c < 6; c++) ch[c] = c < r->sink[i].ninput && fm->off + in[c] < r->nbuf ? mb + (size_t)(fm->off + in[c]) * n : NULL;
        float k0 = 1.0f, k1 = 0.707f, k2 = 0.251f, k3 = 0.707f;
        if (r->sink[i].downmix) { k0 = r->sink[i].dm[0]; k1 = r->sink[i].dm[1]; k2 = r->sink[i].dm[2]; k3 = r->sink[i].dm[3]; }
        for (int j = 0; j < n; j++) {
            float L, R;
            if (r->sink[i].ninput >= 6 && ch[2] && ch[3] && ch[4] && ch[5]) {
                L = k0 * ch[0][j] + k1 * ch[2][j] + k2 * ch[3][j] + k3 * ch[4][j];
                R = k0 * ch[1][j] + k1 * ch[2][j] + k2 * ch[3][j] + k3 * ch[5][j];
            } else { L = ch[0] ? ch[0][j] : 0; R = ch[1] ? ch[1][j] : L; }
            int l = stereo[2 * j] + (int)lrintf(L), rr = stereo[2 * j + 1] + (int)lrintf(R);
            stereo[2 * j] = sat16(l); stereo[2 * j + 1] = sat16(rr);
        }
        break;                                                              /* one device */
    }
    r->frames++;
}
