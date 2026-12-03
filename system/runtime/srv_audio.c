/* SPDX-License-Identifier: GPL-3.0-or-later
 * audren:u — the audio renderer service, SILENT (NOTES > M7c design). The SDK's user-side renderer library (lifted)
 * keeps voices, mixes and effects in the game's work buffer and sends one input block per update; this service applies
 * it and answers a consistent output block, and a 5 ms frame clock advances every started voice through its wave
 * buffers as if they were played: played-sample counts grow, wave buffers are released in order, the renderer's event
 * is signalled every frame. Nothing is mixed or output (real audio: M9).
 * Block layouts: as libnx's audren definitions (ISC), each checked against the size fields of the SDK's own input
 * header at run time; the output layout is the one whose total equals the output buffer the SDK passes. Command ids:
 * SwitchBrew "Audio services". */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "ipc.h"
#include "audio_backend.h"

#define R_OK 0u
#define VOICE_IN 0x170
#define WAVEBUF 0x38
#define MEMPOOL_IN 0x20

/* ---------------------------------------------------------------- renderer state */
typedef struct { uint64_t addr, size; int64_t samples; uint8_t loop; } WaveBuf;
typedef struct {
    int new_seen;
    uint8_t state;                      /* 0 started, 1 stopped, 2 paused */
    uint32_t rate;
    float pitch;
    WaveBuf q[8]; int qhead, qn;
    int64_t offset;
    double frac;
    uint64_t played;
    uint32_t consumed;
    uint64_t slot_addr[4]; int slot_queued[4];
} Voice;

typedef struct {
    uint32_t rate, sample_count, mix_buffers, voices, sinks, effects, revision;
    Voice *v;
    int started;
    uint64_t frames;
    uint32_t ev_w, ev_r;
    SRWLOCK lock;
    int registered;
    MpjAudioRenderer *be;               /* M9: the audio layer's renderer (NULL: silent) */
} Renderer;

static const MpjAudioBackend *backend;  /* set by mpjaudio.dll at boot (audio_backend.h) */
void mpj_audio_set_backend(const MpjAudioBackend *b) { backend = b; }

static Renderer *renderers[16];
static SRWLOCK list_lock = SRWLOCK_INIT;
static INIT_ONCE clock_once = INIT_ONCE_STATIC_INIT;

static int64_t wave_samples(uint8_t fmt, uint32_t ch, uint64_t size, int32_t start, int32_t end) {
    if (end > start) return end - start;
    if (!ch) ch = 1;
    switch (fmt) {                      /* 1 s8, 2 s16, 3 s24, 4 s32, 5 float, 6 adpcm */
    case 1: return (int64_t)(size / ch);
    case 2: return (int64_t)(size / (2 * ch));
    case 3: return (int64_t)(size / (3 * ch));
    case 4: case 5: return (int64_t)(size / (4 * ch));
    case 6: return (int64_t)(size / 8 * 14);
    }
    return (int64_t)(size / 2);
}

static void voice_flush(Voice *v) { v->consumed += (uint32_t)v->qn; v->qn = 0; v->qhead = 0; v->offset = 0; memset(v->slot_queued, 0, sizeof v->slot_queued); }

/* one audio frame of a renderer: renderer lock held */
static void advance(Renderer *r) {
    for (uint32_t i = 0; i < r->voices; i++) {
        Voice *v = &r->v[i];
        if (v->state != 0 || !v->qn) continue;
        double want = (double)r->sample_count * (v->pitch > 0 ? v->pitch : 1.0f) * (v->rate ? v->rate : r->rate) / r->rate + v->frac;
        int64_t n = (int64_t)want;
        v->frac = want - (double)n;
        while (n > 0 && v->qn) {
            WaveBuf *b = &v->q[v->qhead];
            int64_t left = b->samples - v->offset, take = n < left ? n : left;
            v->offset += take; v->played += (uint64_t)take; n -= take;
            if (v->offset >= b->samples) {
                v->offset = 0;
                if (b->loop) { if (b->samples <= 0) break; continue; }
                for (int s = 0; s < 4; s++) if (v->slot_queued[s] && v->slot_addr[s] == b->addr) { v->slot_queued[s] = 0; break; }
                v->qhead = (v->qhead + 1) % 8; v->qn--; v->consumed++;
            }
        }
    }
    r->frames++;
}

static DWORD WINAPI frame_clock(LPVOID p) {
    (void)p;
    HANDLE t = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due; due.QuadPart = -50000;                         /* 5 ms */
    SetWaitableTimer(t, &due, 5, NULL, NULL, FALSE);
    HANDLE pace = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    int qmin = -1;                                                    /* ms queued at the sound device after the last frame */
    for (;;) {
        /* M9: with the audio layer the sound card is the clock: frames are made while less than ~25 ms is queued
         * (behind: the next at once), otherwise after waiting until the queue is back there. Silent: every 5 ms. */
        if (qmin < 0) WaitForSingleObject(t, INFINITE);
        else if (qmin > 25) { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)(qmin - 25) * 10000; SetWaitableTimer(pace, &d, 0, NULL, NULL, FALSE); WaitForSingleObject(pace, INFINITE); }
        qmin = -1;
        AcquireSRWLockShared(&list_lock);
        for (int i = 0; i < 16; i++) {
            Renderer *r = renderers[i];
            if (!r) continue;
            AcquireSRWLockExclusive(&r->lock);
            int on = r->started;
            if (on && r->be) { int q = backend->frame(r->be); if (q >= 0 && (qmin < 0 || q < qmin)) qmin = q; }
            else if (on) advance(r);
            ReleaseSRWLockExclusive(&r->lock);
            if (on) mpj_k_signal_event(r->ev_w);
        }
        ReleaseSRWLockShared(&list_lock);
    }
}
static BOOL CALLBACK clock_start(PINIT_ONCE o, PVOID p, PVOID *x) {
    (void)o; (void)p; (void)x;
    return CreateThread(NULL, 0, frame_clock, NULL, 0, NULL) != NULL;
}

/* ---------------------------------------------------------------- RequestUpdate */
static uint32_t b_rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t b_rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* M9 step a (NOTES > M9 design): what the game asks of the renderer, logged once per distinct thing to audio.log, so the
 * mixing work matches it. Layouts (revision 12) as Ryujinx's renderer parameters (MIT; read, not copied): voice 0x170,
 * channel resource 0x70, effect (version 2) 0xC0, mix 0x930 after a 0x20 dirty-only header, sink 0x140, splitter header 0x20. */
static const char *const fmt_name[8] = {"invalid", "pcm8", "pcm16", "pcm24", "pcm32", "float", "adpcm", "?"};
static const char *const eff_name[10] = {"invalid", "buffer-mix", "aux", "delay", "reverb", "i3dl2-reverb", "biquad", "limiter", "capture", "compressor"};
static int seen(uint64_t key) {                     /* 1 the first time a key is met */
    static uint64_t keys[1024]; static int n; static SRWLOCK l = SRWLOCK_INIT;
    int found = 0;
    AcquireSRWLockExclusive(&l);
    for (int i = 0; i < n && !found; i++) found = keys[i] == key;
    if (!found && n < 1024) keys[n++] = key;
    ReleaseSRWLockExclusive(&l);
    return !found;
}
static void survey(Renderer *r, const uint8_t *ib, uint32_t pool_sz, uint32_t chan_sz, uint32_t voice_sz, uint32_t eff_sz,
                   uint32_t mix_sz, uint32_t sink_sz, uint32_t spl_sz, uint32_t beh_sz) {
    const uint8_t *chans = ib + 0x40 + beh_sz + pool_sz, *voices = chans + chan_sz, *effects = voices + voice_sz,
                  *spl = effects + eff_sz, *mixes = spl + spl_sz, *sinks = mixes + mix_sz;
    for (uint32_t i = 0; i < r->voices && (size_t)(i + 1) * VOICE_IN <= voice_sz; i++) {
        const uint8_t *p = voices + (size_t)i * VOICE_IN;
        if (!p[9] || p[0xA] != 0) continue;                                 /* in use and playing */
        int has = 0;
        for (int k = 0; k < 4; k++) if (b_rd64(p + 0x60 + k * WAVEBUF + 8)) has = 1;
        if (!has) continue;
        uint8_t fmt = p[0xB] & 7, src = p[0x15E], bq = (uint8_t)(p[0x24] | p[0x30] << 1);
        uint32_t ch = b_rd32(p + 0x18), rate = b_rd32(p + 0xC), mix = b_rd32(p + 0x58), splitter = b_rd32(p + 0x5C);
        uint16_t beh; memcpy(&beh, p + 0x15C, 2);
        int routed = (int32_t)mix >= 0 && mix != 0xFFFFFFFFu ? 1 : splitter != 0xFFFFFFFFu ? 2 : 0;
        uint64_t key = 1ull << 60 | (uint64_t)fmt << 52 | (uint64_t)ch << 44 | (uint64_t)rate << 16 | (uint64_t)src << 12 | (uint64_t)bq << 8 | (uint64_t)routed << 4 | (beh & 3);
        if (seen(key))
            mpj_log_to("audio.log", "voice kind: %s, %u channel(s), %u Hz, src quality %u, biquad filters on (mask) %u, routed to %s (mix %d / splitter %d), decoding flags 0x%x (first: voice %u)",
                       fmt_name[fmt], ch, rate, src, bq, routed == 1 ? "a mix" : routed == 2 ? "a splitter" : "nothing",
                       (int)mix, (int)splitter, beh, b_rd32(p));
    }
    uint32_t used = 0;
    for (uint32_t i = 0; (size_t)(i + 1) * 0x70 <= chan_sz; i++) used += chans[(size_t)i * 0x70 + 0x64] != 0;
    static volatile LONG most;                                              /* logged when a new maximum is reached */
    if ((LONG)used > most) { InterlockedExchange(&most, (LONG)used); if (used >= 8 && (used & (used - 1)) == 0) mpj_log_to("audio.log", "channel resources in use: %u of %u (new high)", used, chan_sz / 0x70); }
    if (r->effects && eff_sz == r->effects * 0xC0u)
        for (uint32_t i = 0; i < r->effects; i++) {
            const uint8_t *e = effects + (size_t)i * 0xC0;
            if (!e[0]) continue;
            int32_t mix; memcpy(&mix, e + 4, 4);
            uint64_t key = 3ull << 60 | (uint64_t)i << 32 | (uint64_t)e[0] << 16 | (uint64_t)e[2] << 8 | (uint64_t)(mix & 0xFF);
            if (seen(key))
                mpj_log_to("audio.log", "effect slot %u: %s, %s, on mix %d, order %u, buffer %llu bytes, channels in/out %u/%u", i,
                           e[0] < 10 ? eff_name[e[0]] : "?", e[2] ? "enabled" : "disabled", mix, b_rd32(e + 0x18),
                           (unsigned long long)b_rd64(e + 0x10), e[0x20], e[0x21]);
        }
    else if (eff_sz && seen(4ull << 60 | eff_sz)) mpj_log_to("audio.log", "effects: %u bytes for %u slots (not 0xC0 each)", eff_sz, r->effects);
    if (mix_sz >= 0x20) {
        uint32_t n = b_rd32(mixes + 4);
        for (uint32_t i = 0; i < n && 0x20 + (size_t)(i + 1) * 0x930 <= mix_sz; i++) {
            const uint8_t *m = mixes + 0x20 + (size_t)i * 0x930;
            int32_t id, dst; uint32_t dsp; float vol;
            memcpy(&id, m + 0x10, 4); memcpy(&dst, m + 0x924, 4); memcpy(&dsp, m + 0x928, 4); memcpy(&vol, m, 4);
            uint64_t key = 5ull << 60 | (uint64_t)(uint8_t)id << 40 | (uint64_t)b_rd32(m + 8) << 24 | (uint64_t)(uint16_t)dst << 8 | b_rd32(m + 0x14);
            if (seen(key))
                mpj_log_to("audio.log", "mix %d: %u buffers, %u Hz, volume %.2f, %u effect(s), %s, to mix %d / splitter %d", id, b_rd32(m + 8), b_rd32(m + 4),
                           vol, b_rd32(m + 0x14), m[0xC] ? "used" : "unused", dst, (int)dsp);
        }
    }
    for (uint32_t i = 0; (size_t)(i + 1) * 0x140 <= sink_sz; i++) {
        const uint8_t *s = sinks + (size_t)i * 0x140, *d = s + 0x20;
        if (!s[1]) continue;
        float dm[4]; memcpy(dm, d + 0x10C, 16);
        uint64_t key = 6ull << 60 | (uint64_t)s[0] << 32 | b_rd32(d + 0x100) << 8 | d[0x10B];
        if (seen(key))
            mpj_log_to("audio.log", "sink %u: type %u (1 device, 2 circular buffer), device '%.32s', %u inputs (%u %u %u %u %u %u), down-mix %s (%.2f %.2f %.2f %.2f)", i, s[0],
                       (const char *)d, b_rd32(d + 0x100), d[0x104], d[0x105], d[0x106], d[0x107], d[0x108], d[0x109], d[0x10B] ? "on" : "off", dm[0], dm[1], dm[2], dm[3]);
    }
    if (spl_sz >= 0x20 && seen(7ull << 60 | spl_sz))
        mpj_log_to("audio.log", "splitter section: %u bytes, magic 0x%x, %u splitters, %u destinations", spl_sz, b_rd32(spl), b_rd32(spl + 4), b_rd32(spl + 8));
}

static uint32_t request_update(Renderer *r, IpcReq *rq, IpcBuf in, IpcBuf out) {
    const uint8_t *ib = (const uint8_t *)(uintptr_t)in.addr;
    uint8_t *ob = (uint8_t *)(uintptr_t)out.addr;
    if (!ib || in.size < 0x40) mpj_fatal(rq->c, "audren: RequestUpdate without an input block (0x%llx bytes)", (unsigned long long)in.size);
    uint32_t revision = b_rd32(ib), beh_sz = b_rd32(ib + 4), pool_sz = b_rd32(ib + 8), voice_sz = b_rd32(ib + 0xC),
             chan_sz = b_rd32(ib + 0x10), eff_sz = b_rd32(ib + 0x14), mix_sz = b_rd32(ib + 0x18), sink_sz = b_rd32(ib + 0x1C),
             perf_sz = b_rd32(ib + 0x20), unk24 = b_rd32(ib + 0x24), rinfo_sz = b_rd32(ib + 0x28), total = b_rd32(ib + 0x3C);
    static volatile long logged;
    if (!InterlockedExchange(&logged, 1))
        mpj_log_to("audio.log", "audren input header: revision 0x%x behaviour %u pools %u voices %u channels %u effects %u "
                   "mixes %u sinks %u perf %u +0x24 %u render-info %u total %u; out buffer %llu bytes", revision, beh_sz,
                   pool_sz, voice_sz, chan_sz, eff_sz, mix_sz, sink_sz, perf_sz, unk24, rinfo_sz, total,
                   (unsigned long long)out.size);
    if (voice_sz != r->voices * VOICE_IN || pool_sz % MEMPOOL_IN)
        mpj_fatal(rq->c, "audren: input sizes do not match the voice/pool layouts (voices %u bytes for %u voices of 0x%x, "
                  "pools %u bytes): layouts need checking for revision 0x%x", voice_sz, r->voices, VOICE_IN, pool_sz, revision);
    survey(r, ib, pool_sz, chan_sz, voice_sz, eff_sz, mix_sz, sink_sz, unk24, beh_sz);
    if (r->be) {
        char why[200] = "";
        AcquireSRWLockExclusive(&r->lock);
        int bad = backend->update(r->be, ib, in.size, ob, out.size, why, sizeof why);
        ReleaseSRWLockExclusive(&r->lock);
        if (bad) mpj_fatal(rq->c, "audren (audio layer): %s", why);
        return R_OK;
    }
    uint32_t npools = pool_sz / MEMPOOL_IN, neff = r->effects;
    const uint8_t *pools = ib + 0x40 + beh_sz, *voices = pools + pool_sz + chan_sz, *effects = voices + voice_sz;

    /* output layout: the combination whose total equals the SDK's output buffer */
    static const uint32_t eff_out[2] = {0x10, 0x90}, err_out[2] = {0xB0, 0}, ri_out[2] = {0x10, 0}, pf_out[2] = {0x10, 0};
    uint32_t fixed = 0x40 + npools * 0x10 + r->voices * 0x10 + r->sinks * 0x20;
    int found = 0;
    uint32_t e_el = 0, err = 0, ri = 0, pf = 0;
    for (int a = 0; a < 2 && !found; a++) for (int b = 0; b < 2 && !found; b++)
    for (int d = 0; d < 2 && !found; d++) for (int f = 0; f < 2 && !found; f++)
        if (fixed + neff * eff_out[a] + err_out[b] + ri_out[d] + pf_out[f] == out.size) {
            e_el = eff_out[a]; err = err_out[b]; ri = ri_out[d]; pf = pf_out[f]; found = 1;
        }
    if (!found)
        mpj_fatal(rq->c, "audren: no known output layout fits the SDK's output buffer of %llu bytes (pools %u voices %u "
                  "effects %u sinks %u, revision 0x%x)", (unsigned long long)out.size, npools, r->voices, neff, r->sinks, revision);

    AcquireSRWLockExclusive(&r->lock);
    /* voices */
    for (uint32_t i = 0; i < r->voices; i++) {
        const uint8_t *p = voices + (size_t)i * VOICE_IN;
        if (!p[9]) continue;                                               /* in use */
        uint32_t id = b_rd32(p);
        if (id >= r->voices) continue;
        Voice *v = &r->v[id];
        if (p[8]) { memset(v, 0, sizeof *v); }                             /* new voice */
        uint8_t st = p[0xA];
        if (st == 1 && v->state != 1) voice_flush(v);                      /* stop releases every wave buffer */
        v->state = st;
        v->rate = b_rd32(p + 0xC);
        memcpy(&v->pitch, p + 0x1C, 4);
        uint32_t ch = b_rd32(p + 0x18);
        for (int k = 0; k < 4; k++) {
            const uint8_t *wb = p + 0x60 + k * WAVEBUF;
            uint64_t addr = b_rd64(wb), size = b_rd64(wb + 8);
            if (wb[0x1A] || !size || (v->slot_queued[k] && v->slot_addr[k] == addr)) continue;   /* already sent */
            if (v->qn >= 8) break;
            WaveBuf *q = &v->q[(v->qhead + v->qn) % 8];
            q->addr = addr; q->size = size; q->loop = wb[0x18];
            q->samples = wave_samples(p[0xB], ch, size, (int32_t)b_rd32(wb + 0x10), (int32_t)b_rd32(wb + 0x14));
            v->qn++;
            v->slot_addr[k] = addr; v->slot_queued[k] = 1;
        }
    }
    /* output */
    memset(ob, 0, out.size);
    uint8_t *o = ob + 0x40;
    for (uint32_t i = 0; i < npools; i++, o += 0x10) {                      /* memory pools */
        uint32_t s = b_rd32(pools + (size_t)i * MEMPOOL_IN + 0x10);
        uint32_t ns = s == 4 ? 5 : s == 2 ? 3 : s;                         /* RequestAttach -> Attached, RequestDetach -> Detached */
        memcpy(o, &ns, 4);
    }
    for (uint32_t i = 0; i < r->voices; i++, o += 0x10) {                   /* voices */
        memcpy(o, &r->v[i].played, 8);
        memcpy(o + 8, &r->v[i].consumed, 4);
    }
    size_t e_in = neff ? eff_sz / neff : 0;
    for (uint32_t i = 0; i < neff; i++, o += e_el)                          /* effects: enabled 2 / disabled 3 */
        o[0] = e_in && effects[i * e_in + 2] ? 2 : 3;
    o += (size_t)r->sinks * 0x20;                                          /* sinks: nothing written */
    o += pf;                                                               /* performance: empty */
    o += err;                                                              /* behaviour errors: none */
    if (ri) memcpy(o, &r->frames, 8);                                      /* render info: elapsed frames */
    ReleaseSRWLockExclusive(&r->lock);

    uint32_t hdr[16] = {0};
    hdr[0] = revision; hdr[1] = err; hdr[2] = npools * 0x10; hdr[3] = r->voices * 0x10; hdr[5] = neff * e_el;
    hdr[7] = r->sinks * 0x20; hdr[8] = pf; hdr[10] = ri; hdr[15] = (uint32_t)out.size;
    memcpy(ob, hdr, 0x40);
    return R_OK;
}

/* ---------------------------------------------------------------- IAudioRenderer */
static uint32_t renderer_cmd(IpcObject *o, IpcReq *rq, IpcResp *rs) {
    Renderer *r = o->state;
    switch (rq->cmd) {
    case 0: IPC_OUT32(rs, r->rate); return R_OK;
    case 1: IPC_OUT32(rs, r->sample_count); return R_OK;
    case 2: IPC_OUT32(rs, r->mix_buffers); return R_OK;
    case 3: IPC_OUT32(rs, r->started ? 0 : 1); return R_OK;
    case 4: case 10: return request_update(r, rq, ipc_in_buffer(rq, 0), ipc_out_buffer(rq, 0));
    case 5: r->started = 1; InitOnceExecuteOnce(&clock_once, clock_start, NULL, NULL); return R_OK;
    case 6: r->started = 0; return R_OK;
    case 7: rs->copy[rs->ncopy++] = mpj_handle_dup(r->ev_r); return R_OK;
    case 8: return R_OK;                                                   /* SetRenderingTimeLimit */
    case 9: IPC_OUT32(rs, 100); return R_OK;
    case 11: AcquireSRWLockExclusive(&r->lock); if (r->be) backend->frame(r->be); else advance(r); ReleaseSRWLockExclusive(&r->lock); return R_OK;
    case 12: return R_OK;                                                  /* SetVoiceDropParameter */
    case 13: { float one = 1.0f; ipc_out(rs, &one, 4); return R_OK; }
    }
    ipc_unimplemented(rq);
}
static void renderer_destroy(IpcObject *o) {
    Renderer *r = o->state;
    AcquireSRWLockExclusive(&list_lock);
    for (int i = 0; i < 16; i++) if (renderers[i] == r) renderers[i] = NULL;
    ReleaseSRWLockExclusive(&list_lock);
    mpj_k_close_handle(r->ev_w); mpj_k_close_handle(r->ev_r);
    if (r->be) backend->close(r->be);
    free(r->v); free(r);
}
static const IpcInterface renderer_iface = {"audren IAudioRenderer", renderer_cmd, renderer_destroy};

/* ---------------------------------------------------------------- IAudioDevice */
typedef struct { uint32_t ev_w, ev_r; } Device;
static const char *const device_names[] = {"AudioTvOutput", "AudioStereoJackOutput", "AudioBuiltInSpeakerOutput"};
static uint32_t device_cmd(IpcObject *o, IpcReq *rq, IpcResp *rs) {
    Device *d = o->state;
    switch (rq->cmd) {
    case 0: case 6: case 14: {                                             /* List(Audio(Output))DeviceName */
        IpcBuf b = ipc_out_buffer(rq, 0);
        int n = 0;
        for (; n < 3 && (uint64_t)(n + 1) * 0x100 <= b.size; n++) {
            char *dst = (char *)(uintptr_t)(b.addr + (uint64_t)n * 0x100);
            memset(dst, 0, 0x100); strcpy(dst, device_names[n]);
        }
        IPC_OUT32(rs, n);
        return R_OK;
    }
    case 1: case 7: return R_OK;                                           /* SetAudioDeviceOutputVolume */
    case 2: case 8: { float one = 1.0f; ipc_out(rs, &one, 4); return R_OK; }
    case 3: case 10: case 13: {                                            /* GetActive(Audio(Output))DeviceName */
        IpcBuf b = ipc_out_buffer(rq, 0);
        if (b.size) { memset((void *)(uintptr_t)b.addr, 0, b.size < 0x100 ? b.size : 0x100); strncpy((char *)(uintptr_t)b.addr, device_names[0], b.size); }
        return R_OK;
    }
    case 4: case 11: case 12: rs->copy[rs->ncopy++] = mpj_handle_dup(d->ev_r); return R_OK;
    case 5: IPC_OUT32(rs, 2); return R_OK;                                 /* GetActiveChannelCount */
    case 20: { uint8_t f = 0; ipc_out(rs, &f, 1); return R_OK; }            /* IsAudioDeviceOutputVolumeAutoTuneEnabled */
    case 19: return R_OK;
    case 21: { uint8_t f = 1; ipc_out(rs, &f, 1); return R_OK; }            /* IsActiveOutputDeviceEstimatedLowLatency */
    }
    ipc_unimplemented(rq);
}
static const IpcInterface device_iface = {"audren IAudioDevice", device_cmd, NULL};
static IpcObject *device_new(void) {
    Device *d = calloc(1, sizeof *d);
    mpj_k_create_event(&d->ev_w, &d->ev_r);
    return ipc_object_new(&device_iface, d);
}

/* ---------------------------------------------------------------- IAudioRendererManager (audren:u) */
static uint64_t work_buffer_size(const uint8_t *p) {
    /* UNVERIFIED estimate (the console's formula is not available here): the game only allocates this much as
     * transfer memory for the service, which does not use it */
    uint32_t sc = b_rd32(p + 4), mix = b_rd32(p + 8), sub = b_rd32(p + 0xC), voices = b_rd32(p + 0x10), sinks = b_rd32(p + 0x14),
             eff = b_rd32(p + 0x18), perf = b_rd32(p + 0x1C), spl = b_rd32(p + 0x24), spd = b_rd32(p + 0x28);
    uint64_t s = 0x10000 + (uint64_t)(mix + sub + 6) * sc * 4 * 2 + (uint64_t)voices * 0x400 + (uint64_t)eff * 0x800 +
                 (uint64_t)sinks * 0x200 + (uint64_t)spl * 0x100 + (uint64_t)spd * 0x100 + (uint64_t)(perf + 1) * 0x1000;
    return (s + 0xFFF) & ~0xFFFull;
}

static uint32_t manager_cmd(IpcObject *o, IpcReq *rq, IpcResp *rs) {
    (void)o;
    switch (rq->cmd) {
    case 0: case 3: {                                                      /* OpenAudioRenderer(ForManualExecution) */
        const uint8_t *p = rq->data;
        Renderer *r = calloc(1, sizeof *r);
        r->rate = b_rd32(p); r->sample_count = b_rd32(p + 4); r->mix_buffers = b_rd32(p + 8);
        r->voices = b_rd32(p + 0x10); r->sinks = b_rd32(p + 0x14); r->effects = b_rd32(p + 0x18); r->revision = b_rd32(p + 0x30);
        r->v = calloc(r->voices ? r->voices : 1, sizeof *r->v);
        InitializeSRWLock(&r->lock);
        mpj_k_create_event(&r->ev_w, &r->ev_r);
        if (backend) r->be = backend->open(p);
        AcquireSRWLockExclusive(&list_lock);
        for (int i = 0; i < 16; i++) if (!renderers[i]) { renderers[i] = r; break; }
        ReleaseSRWLockExclusive(&list_lock);
        mpj_log_to("audio.log", "audren: OpenAudioRenderer %u Hz, %u samples/frame, %u mix buffers, %u voices, %u sinks, "
                   "%u effects, revision 0x%x (%s)", r->rate, r->sample_count, r->mix_buffers, r->voices,
                   r->sinks, r->effects, r->revision, r->be ? "audio layer: mixed and played" : "silent: no audio layer");
        rs->objects[rs->nobjects++] = ipc_object_new(&renderer_iface, r);
        return R_OK;
    }
    case 1: IPC_OUT64(rs, work_buffer_size(rq->data)); return R_OK;        /* GetWorkBufferSize */
    case 2: case 4: rs->objects[rs->nobjects++] = device_new(); return R_OK;   /* GetAudioDeviceService(WithRevisionInfo) */
    }
    ipc_unimplemented(rq);
}
static const IpcInterface manager_iface = {"audren:u", manager_cmd, NULL};
static IpcObject *audren_open(void) { return ipc_object_new(&manager_iface, NULL); }

void mpj_srv_audio_register(void) { ipc_register_service("audren:u", audren_open); }
