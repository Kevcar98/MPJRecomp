/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of movie:: on Media Foundation (system/runtime/hle_movie.c: NOTES > M9) on a clip the test makes itself (no game
 * data): Media Foundation's own encoders write a temporary .mp4 with 64 frames of H.264 video, 320x240 at 30 fps, frame f
 * uniformly at luma 40 + 2f, and one second of AAC, 48 kHz stereo. The handlers are then driven the way the game's
 * player drives the SDK's (Witch Time's notes): track configuration, SelectTrack, Decoder Start, then per sample
 * GetTrackIndexForAvailableData -> AcquireInputBufferIndex -> GetInputBuffer -> Read -> GetSampleTime ->
 * SendInputBufferForDecode -> Advance, outputs drained with AcquireOutputBufferIndex / GetOutputBufferFormat /
 * GetOutputBuffer / ReleaseOutputBufferIndex, end of stream sent with flags 4. movie::Buffer, movie::MediaData and
 * nn::os events are host stand-ins (mpj_movie_set_glue). Exit code 0 = pass. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "mpjrt.h"
#include "hle.h"
#include "hle_movie.h"

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { W = 320, H = 240, FRAMES = 64, RATE = 48000 };

/* ---------------------------------------------------------------- the clip */
static int make_clip(const wchar_t *path) {
    IMFSinkWriter *w = NULL;
    if (FAILED(MFCreateSinkWriterFromURL(path, NULL, NULL, &w))) return 0;
    IMFMediaType *vo, *vi, *ao, *ai;
    DWORD vs = 0, as = 0;
    MFCreateMediaType(&vo);
    IMFMediaType_SetGUID(vo, &MF_MT_MAJOR_TYPE, &MFMediaType_Video); IMFMediaType_SetGUID(vo, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    IMFMediaType_SetUINT32(vo, &MF_MT_AVG_BITRATE, 2000000); IMFMediaType_SetUINT32(vo, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT64(vo, &MF_MT_FRAME_SIZE, ((UINT64)W << 32) | H); IMFMediaType_SetUINT64(vo, &MF_MT_FRAME_RATE, (30ull << 32) | 1);
    IMFMediaType_SetUINT64(vo, &MF_MT_PIXEL_ASPECT_RATIO, (1ull << 32) | 1);
    HRESULT h = IMFSinkWriter_AddStream(w, vo, &vs);
    MFCreateMediaType(&vi);
    IMFMediaType_SetGUID(vi, &MF_MT_MAJOR_TYPE, &MFMediaType_Video); IMFMediaType_SetGUID(vi, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    IMFMediaType_SetUINT32(vi, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT64(vi, &MF_MT_FRAME_SIZE, ((UINT64)W << 32) | H); IMFMediaType_SetUINT64(vi, &MF_MT_FRAME_RATE, (30ull << 32) | 1);
    IMFMediaType_SetUINT64(vi, &MF_MT_PIXEL_ASPECT_RATIO, (1ull << 32) | 1);
    if (SUCCEEDED(h)) h = IMFSinkWriter_SetInputMediaType(w, vs, vi, NULL);
    if (FAILED(h)) { printf("movie_test: no H.264 encoder (0x%08lx)\n", (unsigned long)h); return 0; }
    MFCreateMediaType(&ao);
    IMFMediaType_SetGUID(ao, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio); IMFMediaType_SetGUID(ao, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
    IMFMediaType_SetUINT32(ao, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16); IMFMediaType_SetUINT32(ao, &MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
    IMFMediaType_SetUINT32(ao, &MF_MT_AUDIO_NUM_CHANNELS, 2); IMFMediaType_SetUINT32(ao, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
    h = IMFSinkWriter_AddStream(w, ao, &as);
    MFCreateMediaType(&ai);
    IMFMediaType_SetGUID(ai, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio); IMFMediaType_SetGUID(ai, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(ai, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16); IMFMediaType_SetUINT32(ai, &MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
    IMFMediaType_SetUINT32(ai, &MF_MT_AUDIO_NUM_CHANNELS, 2); IMFMediaType_SetUINT32(ai, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    IMFMediaType_SetUINT32(ai, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, RATE * 4);
    if (SUCCEEDED(h)) h = IMFSinkWriter_SetInputMediaType(w, as, ai, NULL);
    if (FAILED(h)) { printf("movie_test: no AAC encoder (0x%08lx)\n", (unsigned long)h); return 0; }
    if (FAILED(IMFSinkWriter_BeginWriting(w))) return 0;
    const LONGLONG frame_dur = 10000000 / 30;
    int audio_done = 0;
    for (int f = 0; f < FRAMES; f++) {
        IMFMediaBuffer *b; IMFSample *s; BYTE *p;
        DWORD len = W * H * 3 / 2;
        MFCreateMemoryBuffer(len, &b);
        IMFMediaBuffer_Lock(b, &p, NULL, NULL);
        memset(p, 40 + 2 * f, W * H);                    /* luma ramp */
        memset(p + W * H, 128, W * H / 2);               /* neutral chroma */
        IMFMediaBuffer_Unlock(b); IMFMediaBuffer_SetCurrentLength(b, len);
        MFCreateSample(&s); IMFSample_AddBuffer(s, b);
        IMFSample_SetSampleTime(s, f * frame_dur); IMFSample_SetSampleDuration(s, frame_dur);
        IMFSinkWriter_WriteSample(w, vs, s);
        IMFSample_Release(s); IMFMediaBuffer_Release(b);
        /* audio in blocks of 1/30 s, up to one second */
        for (; audio_done < RATE && audio_done < (f + 1) * (RATE / 30); audio_done += RATE / 30) {
            int n = RATE / 30;
            MFCreateMemoryBuffer((DWORD)n * 4, &b);
            IMFMediaBuffer_Lock(b, &p, NULL, NULL);
            int16_t *pcm = (int16_t *)p;
            for (int i = 0; i < n; i++) { int16_t v = (int16_t)(8000 * sin(2 * 3.14159265 * 440 * (audio_done + i) / RATE)); pcm[2 * i] = v; pcm[2 * i + 1] = v; }
            IMFMediaBuffer_Unlock(b); IMFMediaBuffer_SetCurrentLength(b, (DWORD)n * 4);
            MFCreateSample(&s); IMFSample_AddBuffer(s, b);
            IMFSample_SetSampleTime(s, (LONGLONG)audio_done * 10000000 / RATE); IMFSample_SetSampleDuration(s, (LONGLONG)n * 10000000 / RATE);
            IMFSinkWriter_WriteSample(w, as, s);
            IMFSample_Release(s); IMFMediaBuffer_Release(b);
        }
    }
    h = IMFSinkWriter_Finalize(w);
    IMFSinkWriter_Release(w);
    return SUCCEEDED(h);
}

/* ---------------------------------------------------------------- stand-ins for movie::Buffer / MediaData / nn::os */
typedef struct { uint64_t base, cap; int32_t off, size; } FakeBuf;
typedef struct { int n; struct { char key[32]; int kind; int64_t i; char s[32]; } e[32]; } FakeMd;
static uint64_t fb_base(Ctx *c, uint64_t b) { (void)c; return ((FakeBuf *)(uintptr_t)b)->base; }
static uint64_t fb_cap(Ctx *c, uint64_t b) { (void)c; return ((FakeBuf *)(uintptr_t)b)->cap; }
static void fb_range(Ctx *c, uint64_t b, int32_t o, int32_t s) { (void)c; ((FakeBuf *)(uintptr_t)b)->off = o; ((FakeBuf *)(uintptr_t)b)->size = s; }
static void fb_data(Ctx *c, uint64_t b, uint64_t p, uint64_t cap) { (void)c; ((FakeBuf *)(uintptr_t)b)->base = p; ((FakeBuf *)(uintptr_t)b)->cap = cap; }
static void fm_clear(Ctx *c, uint64_t m) { (void)c; ((FakeMd *)(uintptr_t)m)->n = 0; }
static void *fm_put(uint64_t m, const char *k, int kind) {
    FakeMd *d = (FakeMd *)(uintptr_t)m;
    for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) { d->e[i].kind = kind; return &d->e[i]; }
    if (d->n >= 32) return NULL;
    snprintf(d->e[d->n].key, 32, "%s", k); d->e[d->n].kind = kind;
    return &d->e[d->n++];
}
static void fm_i32(Ctx *c, uint64_t m, const char *k, int32_t v) { (void)c; FakeMd *d = (FakeMd *)(uintptr_t)m; fm_put(m, k, 1); for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) d->e[i].i = v; }
static void fm_i64(Ctx *c, uint64_t m, const char *k, int64_t v) { (void)c; FakeMd *d = (FakeMd *)(uintptr_t)m; fm_put(m, k, 2); for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) d->e[i].i = v; }
static void fm_str(Ctx *c, uint64_t m, const char *k, const char *v) { (void)c; FakeMd *d = (FakeMd *)(uintptr_t)m; fm_put(m, k, 3); for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) snprintf(d->e[i].s, 32, "%s", v); }
static int fm_find(Ctx *c, uint64_t m, const char *k, int32_t *v) { (void)c; FakeMd *d = (FakeMd *)(uintptr_t)m; for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) { *v = (int32_t)d->e[i].i; return 1; } return 0; }
static int64_t md_get(FakeMd *d, const char *k) { for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) return d->e[i].i; return -1; }
static const char *md_gets(FakeMd *d, const char *k) { for (int i = 0; i < d->n; i++) if (!strcmp(d->e[i].key, k)) return d->e[i].s; return ""; }
static uint64_t events[2][4];                            /* fake nn::os::EventType objects: their address is all that counts */
static int signals[2][4];
static void fsignal(Ctx *c, uint64_t ev) {
    (void)c;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 4; i++) if (ev == (uint64_t)(uintptr_t)&events[k][i]) signals[k][i]++;
}
static const MovieGlue glue = {fb_base, fb_cap, fb_range, fb_data, fm_clear, fm_i32, fm_i64, fm_str, fm_find, fsignal};

/* ---------------------------------------------------------------- calls */
static Ctx ctx;
static uint64_t call(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    HleFn f = mpj_hle_find(name);
    if (!f) { CHECK(0, "%s has a handler", name); return ~0ull; }
    ctx.x[0] = a0; ctx.x[1] = a1; ctx.x[2] = a2; ctx.x[3] = a3; ctx.x[4] = a4; ctx.x[5] = a5;
    f(&ctx);
    return ctx.x[0];
}
#define P(x) ((uint64_t)(uintptr_t)(x))
#define EXT(m) "_ZN5movie9Extractor" m
#define DEC(m) "_ZN5movie7Decoder" m

static uint8_t outmem[W * H * 2];
static int vframes, eos_seen[2], format_ok, order_ok = 1, luma_ok = 1;
static int64_t last_vtime = -1, abytes;
static void drain(int k, uint64_t dec) {
    for (;;) {
        int32_t idx = -1, more = 0; int64_t t = 0; uint32_t flags = 0;
        uint64_t r = call(DEC("24AcquireOutputBufferIndexEPiPlPjS1_"), dec, P(&idx), P(&t), P(&flags), P(&more), 0);
        if (r == 0x100e) return;
        CHECK(r == 0, "AcquireOutputBufferIndex ok (0x%llx)", (unsigned long long)r);
        if (r) return;
        FakeMd md = {0};
        call(DEC("21GetOutputBufferFormatEiPNS_9MediaDataE"), dec, (uint64_t)idx, P(&md), 0, 0, 0);
        FakeBuf ob = {P(outmem), sizeof outmem, 0, 0};
        call(DEC("15GetOutputBufferEiPNS_6BufferE"), dec, (uint64_t)idx, P(&ob), 0, 0, 0);
        if (flags & 4) eos_seen[k] = 1;
        if (k == 0 && ob.size) {
            if (md_get(&md, "width") == W && md_get(&md, "height") == H && md_get(&md, "nv12-uv-offset") == W * H && !strcmp(md_gets(&md, "mime"), "video/raw")) format_ok++;
            CHECK(ob.size == W * H * 3 / 2, "video frame is tight NV12 (%d bytes)", ob.size);
            long sum = 0;
            for (int i = 0; i < W * H; i += 97) sum += outmem[i];
            double mean = (double)sum / ((W * H + 96) / 97);
            int f = (int)((t + 16666) / 33333);
            if (fabs(mean - (40 + 2 * f)) > 8) { if (luma_ok) printf("frame at %lld us: mean luma %.1f, expected %d\n", (long long)t, mean, 40 + 2 * f); luma_ok = 0; }
            if (t <= last_vtime) order_ok = 0;
            last_vtime = t;
            vframes++;
        }
        if (k == 1) abytes += ob.size;
        call(DEC("24ReleaseOutputBufferIndexEi"), dec, (uint64_t)idx, 0, 0, 0, 0);
    }
}

int main(void) {
    mpj_log_open(".");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    wchar_t path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    wcscat(path, L"mpj_movie_test.mp4");
    if (!make_clip(path)) { printf("movie_test: could not make the test clip\n"); return 2; }
    HANDLE fh = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size = GetFileSize(fh, NULL), got = 0;
    uint8_t *data = malloc(size);
    ReadFile(fh, data, size, &got, NULL);
    CloseHandle(fh);
    DeleteFileW(path);
    printf("movie_test: clip of %lu bytes\n", (unsigned long)size);
    mpj_movie_set_glue(&glue);

    uint64_t ext[2] = {0};
    call(EXT("C1ENS_13ContainerTypeE"), P(ext), 1, 0, 0, 0, 0);
    CHECK(ext[1] != 0, "Extractor has a host impl");
    CHECK(call(EXT("13SetDataSourceEPKvi"), P(ext), P(data), size, 0, 0, 0) == 0, "SetDataSource(memory)");
    int32_t n = 0;
    CHECK(call(EXT("13GetTrackCountEPi"), P(ext), P(&n), 0, 0, 0, 0) == 0 && n == 2, "two tracks (%d)", n);
    int vt = -1, at = -1;
    for (int i = 0; i < n; i++) {
        FakeMd md = {0};
        call(EXT("21GetTrackConfigurationEiPNS_9MediaDataE"), P(ext), (uint64_t)i, P(&md), 0, 0, 0);
        const char *mime = md_gets(&md, "mime");
        if (!strcmp(mime, "video/avc")) { vt = i; CHECK(md_get(&md, "width") == W && md_get(&md, "height") == H, "video track %dx%d", (int)md_get(&md, "width"), (int)md_get(&md, "height")); }
        else if (!strcmp(mime, "audio/mp4a-latm")) { at = i; CHECK(md_get(&md, "sample-rate") == RATE && md_get(&md, "channel-count") == 2, "audio track %d Hz %d ch", (int)md_get(&md, "sample-rate"), (int)md_get(&md, "channel-count")); }
        CHECK(md_get(&md, "durationUs") > 900000, "track %d duration %lld us", i, (long long)md_get(&md, "durationUs"));
    }
    CHECK(vt >= 0 && at >= 0, "an H.264 and an AAC track");
    call(EXT("11SelectTrackEi"), P(ext), (uint64_t)vt, 0, 0, 0, 0);
    call(EXT("11SelectTrackEi"), P(ext), (uint64_t)at, 0, 0, 0, 0);

    uint64_t dec[2][2] = {{0}};
    call(DEC("C1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi"), P(dec[0]), 1, 4, 1, 0, 0);
    call(DEC("C1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi"), P(dec[1]), 4, 1, 1, 0, 0);
    for (int k = 0; k < 2; k++) {
        uint64_t evs[4] = {P(&events[k][0]), P(&events[k][1]), P(&events[k][2]), P(&events[k][3])};
        FakeMd cfg = {0};
        call(DEC("20RegisterClientEventsEPNS_13DecoderEventsE"), P(dec[k]), P(evs), 0, 0, 0, 0);
        call(DEC("9ConfigureEPNS_9MediaDataE"), P(dec[k]), P(&cfg), 0, 0, 0, 0);
        call(DEC("5StartEv"), P(dec[k]), 0, 0, 0, 0, 0);
        CHECK(signals[k][0] == 1, "decoder %d: Start signals input available", k);
    }
    int samples = 0, stalls = 0;
    for (;;) {
        uint64_t track = 0;
        uint64_t r = call(EXT("29GetTrackIndexForAvailableDataEPm"), P(ext), P(&track), 0, 0, 0, 0);
        if (r == 0x2000) break;
        CHECK(r == 0, "GetTrackIndexForAvailableData ok (0x%llx)", (unsigned long long)r);
        if (r) break;
        int k = (int)track == vt ? 0 : 1;
        int32_t idx = -1, more = 0;
        if (call(DEC("23AcquireInputBufferIndexEPiS1_"), P(dec[k]), P(&idx), P(&more), 0, 0, 0)) {   /* no room: drain, try again */
            drain(k, P(dec[k]));
            if (++stalls > 100000) { CHECK(0, "input never available"); break; }
            continue;
        }
        FakeBuf ib = {0};
        call(DEC("14GetInputBufferEiPNS_6BufferE"), P(dec[k]), (uint64_t)idx, P(&ib), 0, 0, 0);
        CHECK(call(EXT("4ReadEPNS_6BufferE"), P(ext), P(&ib), 0, 0, 0, 0) == 0, "Read");
        int64_t t = -1;
        call(EXT("13GetSampleTimeEPl"), P(ext), P(&t), 0, 0, 0, 0);
        CHECK(t >= 0, "sample time after Read (%lld)", (long long)t);
        call(DEC("24SendInputBufferForDecodeEiiilj"), P(dec[k]), (uint64_t)idx, (uint64_t)ib.off, (uint64_t)ib.size, (uint64_t)t, 0);
        call(EXT("7AdvanceEv"), P(ext), 0, 0, 0, 0, 0);
        samples++;
        drain(k, P(dec[k]));
    }
    for (int k = 0; k < 2; k++) {                        /* end of stream */
        int32_t idx = -1, more = 0;
        CHECK(call(DEC("23AcquireInputBufferIndexEPiS1_"), P(dec[k]), P(&idx), P(&more), 0, 0, 0) == 0, "input for the end of stream");
        call(DEC("24SendInputBufferForDecodeEiiilj"), P(dec[k]), (uint64_t)idx, 0, 0, 0, 4);
        drain(k, P(dec[k]));
        CHECK(eos_seen[k], "decoder %d: end of stream comes out with flags 4", k);
        CHECK(signals[k][2] >= 1, "decoder %d: format changed signalled (%d)", k, signals[k][2]);
        CHECK(signals[k][1] >= 2, "decoder %d: output available signalled (%d)", k, signals[k][1]);
    }
    printf("movie_test: %d samples, %d video frames, %lld audio bytes\n", samples, vframes, (long long)abytes);
    CHECK(vframes == FRAMES, "all %d video frames decoded (%d)", FRAMES, vframes);
    CHECK(format_ok == vframes, "every frame's format: %dx%d NV12 offsets (%d of %d)", W, H, format_ok, vframes);
    CHECK(order_ok, "frame times rise");
    CHECK(luma_ok, "each frame has its luma (40 + 2f, within 8)");
    CHECK(llabs(abytes / 4 - RATE) < 4096, "about one second of 48 kHz stereo PCM (%lld frames)", (long long)(abytes / 4));
    /* seek back and read again */
    CHECK(call(EXT("6SeekToEl"), P(ext), 0, 0, 0, 0, 0) == 0, "SeekTo(0)");
    uint64_t track = 99;
    CHECK(call(EXT("29GetTrackIndexForAvailableDataEPm"), P(ext), P(&track), 0, 0, 0, 0) == 0, "data again after the seek");
    for (int k = 0; k < 2; k++) call(DEC("D1Ev"), P(dec[k]), 0, 0, 0, 0, 0);
    call(EXT("D1Ev"), P(ext), 0, 0, 0, 0, 0);
    CHECK(ext[1] == 0, "Extractor impl released");
    printf("movie_test: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
