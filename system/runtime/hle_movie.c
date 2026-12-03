/* SPDX-License-Identifier: GPL-3.0-or-later
 * movie:: (the SDK's video player library) on Windows Media Foundation (NOTES > M9 design, option A).
 *
 * The SDK's movie library is a port of Android stagefright in subsdk0; lifted as it is, its decoder (android::ACodec)
 * allocates buffers through the NVIDIA driver and the SDK aborts. Here the methods of movie::Extractor and
 * movie::Decoder (subsdk0's exported wrappers, which are what the classes' vtables point at) are host handlers bound
 * by name; the objects keep the SDK's own vtables, their impl pointer (+8) is a host object. movie::Buffer and
 * movie::MediaData stay lifted: this file calls their exported methods.
 *
 * How the protocol is served (the game's player follows it; protocol notes from Witch Time runtime/nnmovie_mf.c @
 * f8b24aa, GPL-3.0: followed, no code copied):
 *   Extractor  SetDataSource opens a Media Foundation source reader on the file (path through our fs layer) and asks it
 *              for DECODED output (NV12 video, 16-bit PCM audio): demuxing and decoding happen together here. Read()
 *              therefore hands the game a token {magic, Sample *, time} in place of the compressed sample.
 *   Decoder    SendInputBufferForDecode moves the token's decoded sample to its output queue; GetOutputBuffer copies
 *              it into the game's buffer (tight NV12: Y rows of w bytes, then interleaved UV rows; or PCM);
 *              ReleaseOutputBufferIndex frees it. Its four nn::os events (input, output, format changed, error) are
 *              signalled with the SDK's nn::os::SignalEvent on the calling guest thread.
 * Logs: run/movie.log (calls seen, the file's container / codecs / size / duration, vtable slots). MPJ_MOVIE_LOG=1
 * logs every call. */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"
#include "hle_movie.h"

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define A3 (c->x[3])
#define A4 (c->x[4])
#define RET(v) (c->x[0] = (uint64_t)(v))

/* results [Witch Time's notes, subsdk]: 0 ok, 0x1000 failed, 0x100b invalid, 0x2000 end of data, 0x100e no output, 0x1011 no input */
enum { ST_OK = 0, ST_FAILED = 0x1000, ST_INVALID = 0x100b, ST_END = 0x2000, ST_NO_OUTPUT = 0x100e, ST_NO_INPUT = 0x1011 };
#define FLAG_EOS 4
#define TOKEN_MAGIC 0x4d4f564945544f4bULL             /* "MOVIETOK" */
#define MAX_TRACKS 8
#define IN_SLOTS 8
#define OUT_SLOTS 16
#define SLOT_BYTES 64

int mpj_fs_host_path(const char *guest, char *out);   /* hle_fs.c */
int cxxrt_readable(uint64_t p, size_t n);             /* eh/nncxxrt.c */
HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream *stream, IMFByteStream **out);   /* mfplat.dll; not declared by this mingw header */

static int g_log_all;
static void mlog(const char *fmt, ...) {
    char b[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    mpj_log_to("movie.log", "%s", b);
}
#define ONCE(what, ...) do { static volatile LONG once_; if (g_log_all || !InterlockedExchange(&once_, 1)) mlog(what, __VA_ARGS__); } while (0)

/* ---------------------------------------------------------------- guest calls (movie::Buffer, movie::MediaData, nn::os) */
static uint64_t gcall(Ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2) {
    uint64_t save[9], lr = c->x[30];
    memcpy(save, c->x, sizeof save);
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2;
    call_indirect(c, fn);
    uint64_t r = c->x[0];
    memcpy(c->x, save, sizeof save);
    c->x[30] = lr;
    return r;
}
static uint64_t sym(const char *name) {
    uint64_t a;
    if (!mpj_lookup_global(name, &a)) mpj_fatal(NULL, "movie: the sdk's %s is missing", name);
    return a;
}
#define GUEST(var, name) static uint64_t var; if (!var) var = sym(name)
static uint64_t g_buf_base(Ctx *c, uint64_t b) { GUEST(f, "_ZNK5movie6Buffer4BaseEv"); return gcall(c, f, b, 0, 0); }
static uint64_t g_buf_capacity(Ctx *c, uint64_t b) { GUEST(f, "_ZNK5movie6Buffer8CapacityEv"); return gcall(c, f, b, 0, 0); }
static void g_buf_set_range(Ctx *c, uint64_t b, int32_t off, int32_t size) { GUEST(f, "_ZN5movie6Buffer8SetRangeEii"); gcall(c, f, b, (uint32_t)off, (uint32_t)size); }
static void g_buf_set_data(Ctx *c, uint64_t b, uint64_t p, uint64_t cap) { GUEST(f, "_ZN5movie6Buffer18SetDataAndCapacityEPvm"); gcall(c, f, b, p, cap); }
static void g_md_clear(Ctx *c, uint64_t m) { GUEST(f, "_ZN5movie9MediaData5ClearEv"); gcall(c, f, m, 0, 0); }
static void g_md_i32(Ctx *c, uint64_t m, const char *k, int32_t v) { GUEST(f, "_ZN5movie9MediaData8SetInt32EPKci"); gcall(c, f, m, (uint64_t)(uintptr_t)k, (uint32_t)v); }
static void g_md_i64(Ctx *c, uint64_t m, const char *k, int64_t v) { GUEST(f, "_ZN5movie9MediaData8SetInt64EPKcl"); gcall(c, f, m, (uint64_t)(uintptr_t)k, (uint64_t)v); }
static void g_md_str(Ctx *c, uint64_t m, const char *k, const char *v) { GUEST(f, "_ZN5movie9MediaData9SetStringEPKcS2_"); gcall(c, f, m, (uint64_t)(uintptr_t)k, (uint64_t)(uintptr_t)v); }
static int g_md_find_i32(Ctx *c, uint64_t m, const char *k, int32_t *v) {
    GUEST(f, "_ZNK5movie9MediaData9FindInt32EPKcPi");
    return (int)(gcall(c, f, m, (uint64_t)(uintptr_t)k, (uint64_t)(uintptr_t)v) & 1);
}
static void g_signal(Ctx *c, uint64_t ev) { GUEST(f, "_ZN2nn2os11SignalEventEPNS0_9EventTypeE"); if (ev) gcall(c, f, ev, 0, 0); }
static const MovieGlue g_default_glue = {g_buf_base, g_buf_capacity, g_buf_set_range, g_buf_set_data, g_md_clear, g_md_i32, g_md_i64,
                                         g_md_str, g_md_find_i32, g_signal};
static const MovieGlue *G = &g_default_glue;
void mpj_movie_set_glue(const MovieGlue *glue) { G = glue ? glue : &g_default_glue; }

/* ---------------------------------------------------------------- Media Foundation */
static void com_init(void) {
    static _Thread_local int done;
    if (done) return;
    HRESULT h = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    done = 1;
    (void)h;                                           /* S_FALSE / RPC_E_CHANGED_MODE: COM already set up on this thread */
    static volatile LONG started;
    if (!InterlockedExchange(&started, 1)) {
        HRESULT s = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        mlog("Media Foundation start-up: 0x%08lx", (unsigned long)s);
    }
}

typedef struct Sample {                                /* one decoded frame or block of PCM */
    size_t len;
    int64_t time_us;
    int track, w, h;
    unsigned char data[];
} Sample;

typedef struct {
    DWORD stream;                                      /* MF stream index */
    int video;
    char mime[32], codec[32];
    int w, h, coded_h, stride;                         /* video: display size, plane height and pitch of MF's buffers */
    int rate, ch;                                      /* audio */
    int selected, ended, ok;                           /* ok: MF delivers decoded output for it */
} Track;

typedef struct {
    CRITICAL_SECTION lock;
    IMFSourceReader *rd;
    int ntracks;
    Track tr[MAX_TRACKS];
    int64_t duration_us;
    Sample *cur;                                       /* current sample, fetched lazily; stays current until Advance */
    int taken;                                         /* Read handed cur to a token: Advance must not free it */
    int eos;
    int container;
    uint64_t frames, bytes;
} Ext;

typedef struct { uint64_t magic; Sample *s; int64_t time_us; } Token;

static void codec_name(const GUID *g, int video, char *out, size_t n, const char **mime) {
    DWORD d = g->Data1;
    if (video) {
        char cc[5] = {(char)(d & 0xff), (char)((d >> 8) & 0xff), (char)((d >> 16) & 0xff), (char)(d >> 24), 0};
        snprintf(out, n, "%s", cc);
        *mime = !memcmp(cc, "H264", 4) ? "video/avc" : !memcmp(cc, "HEVC", 4) ? "video/hevc" : !memcmp(cc, "VP90", 4) ? "video/x-vnd.on2.vp9"
              : !memcmp(cc, "VP80", 4) ? "video/x-vnd.on2.vp8" : "video/unknown";
    } else {
        *mime = d == 0x1610 || d == 0xff ? "audio/mp4a-latm" : d == 0x704f ? "audio/opus" : d == 0x55 ? "audio/mpeg" : d == 1 ? "audio/raw" : "audio/unknown";
        snprintf(out, n, "%s (wave tag 0x%lx)", d == 0x1610 || d == 0xff ? "AAC" : d == 0x704f ? "Opus" : d == 0x55 ? "MP3" : d == 1 ? "PCM" : "?", (unsigned long)d);
    }
}

/* the current (decoded) type of a stream: plane height, pitch, display size; audio rate / channels */
static void read_current_type(Ext *e, Track *t) {
    IMFMediaType *mt = NULL;
    if (FAILED(IMFSourceReader_GetCurrentMediaType(e->rd, t->stream, &mt))) return;
    UINT64 v;
    if (t->video) {
        if (SUCCEEDED(IMFMediaType_GetUINT64(mt, &MF_MT_FRAME_SIZE, &v))) {
            int cw = (int)(v >> 32), ch = (int)(uint32_t)v;
            t->coded_h = ch;
            if (!t->w) { t->w = cw; t->h = ch; }
            UINT32 stride;
            t->stride = SUCCEEDED(IMFMediaType_GetUINT32(mt, &MF_MT_DEFAULT_STRIDE, &stride)) ? (int)stride : cw;
        }
        MFVideoArea area; UINT32 sz = 0;
        if (SUCCEEDED(IMFMediaType_GetBlob(mt, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof area, &sz)) && sz == sizeof area &&
            area.Area.cx > 0 && area.Area.cy > 0) { t->w = (int)area.Area.cx; t->h = (int)area.Area.cy; }
    } else {
        UINT32 r, ch;
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &r))) t->rate = (int)r;
        if (SUCCEEDED(IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_NUM_CHANNELS, &ch))) t->ch = (int)ch;
    }
    IMFMediaType_Release(mt);
}

static int ext_open(Ext *e, IMFSourceReader *rd, const char *what) {
    e->rd = rd;
    PROPVARIANT pv; PropVariantInit(&pv);
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(rd, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &pv)) && pv.vt == VT_UI8)
        e->duration_us = (int64_t)(pv.uhVal.QuadPart / 10);
    PropVariantClear(&pv);
    mlog("open %s: duration %.3f s", what, e->duration_us / 1e6);
    for (DWORD i = 0; e->ntracks < MAX_TRACKS; i++) {
        IMFMediaType *nt = NULL;
        HRESULT h = IMFSourceReader_GetNativeMediaType(rd, i, 0, &nt);
        if (h == MF_E_INVALIDSTREAMNUMBER) break;
        if (FAILED(h)) continue;
        GUID major, sub;
        IMFMediaType_GetGUID(nt, &MF_MT_MAJOR_TYPE, &major);
        IMFMediaType_GetGUID(nt, &MF_MT_SUBTYPE, &sub);
        int video = IsEqualGUID(&major, &MFMediaType_Video), audio = IsEqualGUID(&major, &MFMediaType_Audio);
        if (!video && !audio) { IMFMediaType_Release(nt); IMFSourceReader_SetStreamSelection(rd, i, FALSE); continue; }
        Track *t = &e->tr[e->ntracks];
        memset(t, 0, sizeof *t);
        t->stream = i; t->video = video;
        const char *mime;
        codec_name(&sub, video, t->codec, sizeof t->codec, &mime);
        snprintf(t->mime, sizeof t->mime, "%s", mime);
        UINT64 fs;
        if (video && SUCCEEDED(IMFMediaType_GetUINT64(nt, &MF_MT_FRAME_SIZE, &fs))) { t->w = (int)(fs >> 32); t->h = (int)(uint32_t)fs; }
        IMFMediaType_Release(nt);
        /* decoded output: NV12 / 16-bit PCM */
        IMFMediaType *ot = NULL;
        MFCreateMediaType(&ot);
        IMFMediaType_SetGUID(ot, &MF_MT_MAJOR_TYPE, video ? &MFMediaType_Video : &MFMediaType_Audio);
        IMFMediaType_SetGUID(ot, &MF_MT_SUBTYPE, video ? &MFVideoFormat_NV12 : &MFAudioFormat_PCM);
        if (audio) IMFMediaType_SetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        h = IMFSourceReader_SetCurrentMediaType(rd, i, NULL, ot);
        IMFMediaType_Release(ot);
        t->ok = SUCCEEDED(h);
        if (t->ok) read_current_type(e, t);
        IMFSourceReader_SetStreamSelection(rd, i, FALSE);          /* the game selects the tracks it decodes */
        mlog("  track %d (stream %lu): %s %s, %s", e->ntracks, (unsigned long)i, video ? "video" : "audio", t->codec, t->mime);
        if (video) mlog("    %dx%d (MF planes: height %d, pitch %d)", t->w, t->h, t->coded_h, t->stride);
        else mlog("    %d Hz, %d channels", t->rate, t->ch);
        if (!t->ok) mlog("    Media Foundation cannot decode it (0x%08lx): no codec for this format on this PC", (unsigned long)h);
        e->ntracks++;
    }
    return e->ntracks > 0;
}

static Sample *fetch(Ext *e) {                         /* next decoded sample of a selected track, NULL at the end */
    for (;;) {
        int any = 0;
        for (int i = 0; i < e->ntracks; i++) if (e->tr[i].selected && !e->tr[i].ended) any = 1;
        if (!any) return NULL;
        DWORD stream = 0, flags = 0; LONGLONG ts = 0;
        IMFSample *s = NULL;
        HRESULT h = IMFSourceReader_ReadSample(e->rd, (DWORD)MF_SOURCE_READER_ANY_STREAM, 0, &stream, &flags, &ts, &s);
        int ti = -1;
        for (int i = 0; i < e->ntracks; i++) if (e->tr[i].stream == stream) ti = i;
        if (FAILED(h)) { mlog("ReadSample failed 0x%08lx: end of the movie", (unsigned long)h); for (int i = 0; i < e->ntracks; i++) e->tr[i].ended = 1; return NULL; }
        if (ti < 0) { if (s) IMFSample_Release(s); continue; }
        Track *t = &e->tr[ti];
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) { read_current_type(e, t); mlog("track %d: format now %dx%d / %d Hz %d ch", ti, t->w, t->h, t->rate, t->ch); }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) t->ended = 1;
        if (!s) continue;
        IMFMediaBuffer *mb = NULL;
        Sample *out = NULL;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &mb))) {
            if (t->video) {
                int w = t->w & ~1, hh = t->h & ~1;
                size_t len = (size_t)w * hh + (size_t)w * (hh / 2);
                out = malloc(sizeof *out + len);
                BYTE *p = NULL; LONG pitch = 0; DWORD cur = 0;
                IMF2DBuffer *b2 = NULL;
                int locked2 = 0;
                if (SUCCEEDED(IMFMediaBuffer_QueryInterface(mb, &IID_IMF2DBuffer, (void **)&b2)) && SUCCEEDED(IMF2DBuffer_Lock2D(b2, &p, &pitch))) locked2 = 1;
                else if (FAILED(IMFMediaBuffer_Lock(mb, &p, NULL, &cur))) p = NULL;
                if (!locked2) pitch = t->stride > 0 ? t->stride : t->w;
                if (p && out) {
                    int ph = t->coded_h >= t->h ? t->coded_h : t->h;
                    for (int y = 0; y < hh; y++) memcpy(out->data + (size_t)y * w, p + (size_t)y * pitch, (size_t)w);
                    const BYTE *uv = p + (size_t)pitch * ph;
                    for (int y = 0; y < hh / 2; y++) memcpy(out->data + (size_t)w * hh + (size_t)y * w, uv + (size_t)y * pitch, (size_t)w);
                    out->len = len; out->w = w; out->h = hh;
                }
                if (locked2) IMF2DBuffer_Unlock2D(b2); else if (p) IMFMediaBuffer_Unlock(mb);
                if (b2) IMF2DBuffer_Release(b2);
            } else {
                BYTE *p = NULL; DWORD len = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(mb, &p, NULL, &len))) {
                    out = malloc(sizeof *out + len);
                    if (out) { memcpy(out->data, p, len); out->len = len; out->w = out->h = 0; }
                    IMFMediaBuffer_Unlock(mb);
                }
            }
            IMFMediaBuffer_Release(mb);
        }
        IMFSample_Release(s);
        if (!out) continue;
        out->time_us = ts / 10; out->track = ti;
        e->frames++; e->bytes += out->len;
        return out;
    }
}

/* ---------------------------------------------------------------- the objects: {SDK vtable, host impl} */
static uint64_t vtable_of(const char *zt) {             /* object vptr = _ZTV + 0x10; 0 when the symbol is not there (tests) */
    uint64_t a;
    return mpj_lookup_global(zt, &a) ? a + 0x10 : 0;
}
static void check_vtable(const char *what, uint64_t vp) {   /* once per class: every slot must reach a handler here */
    if (!vp) return;
    int missing = 0;
    mlog("%s vtable slots:", what);
    for (int i = 0; i < 40; i++) {
        uint64_t f = rd64(vp + 8ull * i);
        MpjModule *m = mpj_module_at(f);
        if (!m) break;
        uint64_t off = 0;
        const char *n = mpj_symbolize(f, &off);
        int handled = mpj_hle_at(f) != NULL;
        if (!handled) missing++;
        mlog("  +0x%02x %s%s%s", i * 8, n ? n : "?", off ? "+?" : "", handled ? "" : "   (lifted)");
    }
    if (missing) mlog("%s: %d slots are not handled here (the deleting destructor is fine: it calls the destructor above, then operator delete)", what, missing);
}
static void *impl(uint64_t obj) { return obj ? (void *)(uintptr_t)rd64(obj + 8) : NULL; }

/* ---- Extractor */
static void ext_ctor(Ctx *c) {                          /* Extractor(ContainerType[, CacheSize]) */
    static volatile LONG checked;
    uint64_t obj = A0, vp = vtable_of("_ZTVN5movie9ExtractorE");
    Ext *e = calloc(1, sizeof *e);
    InitializeCriticalSection(&e->lock);
    e->container = (int)A1;
    wr64(obj, vp); wr64(obj + 8, (uint64_t)(uintptr_t)e);
    mlog("Extractor created (container type %d)", e->container);
    if (!InterlockedExchange(&checked, 1)) check_vtable("movie::Extractor", vp);
    RET(obj);
}
static void ext_dtor(Ctx *c) {
    Ext *e = impl(A0);
    if (e) {
        mlog("Extractor destroyed: %llu samples, %llu bytes decoded", (unsigned long long)e->frames, (unsigned long long)e->bytes);
        if (!e->taken) free(e->cur);
        if (e->rd) IMFSourceReader_Release(e->rd);
        DeleteCriticalSection(&e->lock);
        free(e);
        wr64(A0 + 8, 0);
    }
    RET(A0);
}
static uint32_t ext_open_path(Ext *e, const char *guest) {
    char host[MAX_PATH];
    if (!mpj_fs_host_path(guest, host)) { mlog("SetDataSource(\"%s\"): not found", guest); return ST_FAILED; }
    wchar_t w[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, host, -1, w, MAX_PATH)) return ST_FAILED;
    com_init();
    IMFSourceReader *rd = NULL;
    HRESULT h = MFCreateSourceReaderFromURL(w, NULL, &rd);
    if (FAILED(h)) { mlog("SetDataSource(\"%s\"): Media Foundation cannot open it (0x%08lx)", guest, (unsigned long)h); return ST_FAILED; }
    return ext_open(e, rd, guest) ? ST_OK : ST_FAILED;
}
static void ext_source_path(Ctx *c) {                   /* SetDataSource(const char *path) */
    Ext *e = impl(A0);
    const char *p = (const char *)(uintptr_t)A1;
    ONCE("Extractor::SetDataSource(path \"%s\")", p ? p : "");
    RET(e && p ? ext_open_path(e, p) : ST_INVALID);
}
static void ext_source_reader(Ctx *c) {                 /* SetDataSource(ClientStreamReader *, const char *path): the path through our fs */
    Ext *e = impl(A0);
    const char *p = (const char *)(uintptr_t)A2;
    ONCE("Extractor::SetDataSource(reader 0x%llx, path \"%s\")", (unsigned long long)A1, p ? p : "");
    RET(e && p ? ext_open_path(e, p) : ST_INVALID);
}
static void ext_source_memory(Ctx *c) {                 /* SetDataSource(const void *data, int size) */
    Ext *e = impl(A0);
    ONCE("Extractor::SetDataSource(memory 0x%llx, %d bytes)", (unsigned long long)A1, (int)A2);
    if (!e || !A1 || (int)A2 <= 0) { RET(ST_INVALID); return; }
    com_init();
    IStream *st = SHCreateMemStream((const BYTE *)(uintptr_t)A1, (UINT)A2);
    IMFByteStream *bs = NULL;
    IMFSourceReader *rd = NULL;
    HRESULT h = st ? MFCreateMFByteStreamOnStream(st, &bs) : E_OUTOFMEMORY;
    if (SUCCEEDED(h)) h = MFCreateSourceReaderFromByteStream(bs, NULL, &rd);
    if (bs) IMFByteStream_Release(bs);
    if (st) IStream_Release(st);
    if (FAILED(h)) { mlog("SetDataSource(memory): Media Foundation cannot open it (0x%08lx)", (unsigned long)h); RET(ST_FAILED); return; }
    RET(ext_open(e, rd, "(memory)") ? ST_OK : ST_FAILED);
}
static void ext_track_count(Ctx *c) {
    Ext *e = impl(A0);
    ONCE("Extractor::GetTrackCount -> %d", e ? e->ntracks : 0);
    if (A1) wr32(A1, (uint32_t)(e ? e->ntracks : 0));
    RET(e && e->rd ? ST_OK : ST_FAILED);
}
static void ext_track_config(Ctx *c) {                  /* GetTrackConfiguration(int, MediaData *) */
    Ext *e = impl(A0);
    int i = (int)A1;
    uint64_t md = A2;
    ONCE("Extractor::GetTrackConfiguration(%d)", i);
    if (!e || i < 0 || i >= e->ntracks || !md) { RET(ST_INVALID); return; }
    Track *t = &e->tr[i];
    G->md_clear(c, md);
    G->md_str(c, md, "mime", t->mime);
    G->md_i64(c, md, "durationUs", e->duration_us);
    G->md_i32(c, md, "max-input-size", SLOT_BYTES);
    if (t->video) { G->md_i32(c, md, "width", t->w); G->md_i32(c, md, "height", t->h); }
    else { G->md_i32(c, md, "sample-rate", t->rate); G->md_i32(c, md, "channel-count", t->ch); }
    RET(ST_OK);
}
static void ext_select(Ctx *c, int on) {
    Ext *e = impl(A0);
    int i = (int)A1;
    if (!e || i < 0 || i >= e->ntracks) { RET(ST_INVALID); return; }
    EnterCriticalSection(&e->lock);
    if (on && !e->tr[i].ok) mlog("track %d (%s) selected, but Media Foundation cannot decode it", i, e->tr[i].codec);
    e->tr[i].selected = on && e->tr[i].ok;
    IMFSourceReader_SetStreamSelection(e->rd, e->tr[i].stream, e->tr[i].selected);
    LeaveCriticalSection(&e->lock);
    mlog("Extractor::%sTrack(%d) %s", on ? "Select" : "Unselect", i, e->tr[i].mime);
    RET(on && !e->tr[i].ok ? ST_FAILED : ST_OK);
}
static void ext_select_track(Ctx *c) { ext_select(c, 1); }
static void ext_unselect_track(Ctx *c) { ext_select(c, 0); }
static void ext_seek(Ctx *c) {                           /* SeekTo(int64 us) */
    Ext *e = impl(A0);
    if (!e || !e->rd) { RET(ST_FAILED); return; }
    mlog("Extractor::SeekTo(%lld us)", (long long)A1);
    EnterCriticalSection(&e->lock);
    PROPVARIANT pv; PropVariantInit(&pv);
    pv.vt = VT_I8; pv.hVal.QuadPart = (LONGLONG)A1 * 10;
    HRESULT h = IMFSourceReader_SetCurrentPosition(e->rd, &GUID_NULL, &pv);
    if (!e->taken) free(e->cur);
    e->cur = NULL; e->taken = 0;
    for (int i = 0; i < e->ntracks; i++) e->tr[i].ended = 0;
    LeaveCriticalSection(&e->lock);
    RET(SUCCEEDED(h) ? ST_OK : ST_FAILED);
}
static Sample *current(Ext *e) { if (!e->cur) e->cur = fetch(e); return e->cur; }
static void ext_track_available(Ctx *c) {               /* GetTrackIndexForAvailableData(size_t *) */
    Ext *e = impl(A0);
    if (!e || !e->rd) { RET(ST_FAILED); return; }
    EnterCriticalSection(&e->lock);
    Sample *s = current(e);
    LeaveCriticalSection(&e->lock);
    if (!s) { ONCE("Extractor: end of data (%llu samples)", (unsigned long long)e->frames); RET(ST_END); return; }
    if (A1) wr64(A1, (uint64_t)s->track);
    RET(ST_OK);
}
static void ext_read(Ctx *c) {                           /* Read(Buffer *): a token for the decoder */
    Ext *e = impl(A0);
    uint64_t b = A1;
    if (!e || !b) { RET(ST_INVALID); return; }
    EnterCriticalSection(&e->lock);
    Sample *s = current(e);
    int taken = e->taken;
    LeaveCriticalSection(&e->lock);
    if (!s) { RET(ST_END); return; }
    if (taken) { ONCE("Extractor::Read twice without Advance%s", ""); RET(ST_FAILED); return; }
    uint64_t base = G->buf_base(c, b), cap = G->buf_capacity(c, b);
    if (!base || cap < sizeof(Token)) { mlog("Extractor::Read: buffer 0x%llx has no room (base 0x%llx, capacity %llu)", (unsigned long long)b, (unsigned long long)base, (unsigned long long)cap); RET(ST_FAILED); return; }
    Token t = {TOKEN_MAGIC, s, s->time_us};
    memcpy((void *)(uintptr_t)base, &t, sizeof t);
    G->buf_set_range(c, b, 0, (int32_t)sizeof t);
    EnterCriticalSection(&e->lock);
    e->taken = 1;                                        /* the token owns it now; it stays current until Advance */
    LeaveCriticalSection(&e->lock);
    RET(ST_OK);
}
static void ext_advance(Ctx *c) {                       /* the sample was read (or skipped): go to the next one */
    Ext *e = impl(A0);
    if (!e) { RET(ST_INVALID); return; }
    EnterCriticalSection(&e->lock);
    if (!current(e)) { LeaveCriticalSection(&e->lock); RET(ST_END); return; }
    if (!e->taken) free(e->cur);                         /* skipped without Read */
    e->cur = NULL; e->taken = 0;                         /* the next one is fetched when asked for */
    LeaveCriticalSection(&e->lock);
    RET(ST_OK);
}
static void ext_sample_time(Ctx *c) {
    Ext *e = impl(A0);
    if (!e) { RET(ST_INVALID); return; }
    EnterCriticalSection(&e->lock);
    Sample *s = current(e);
    int64_t t = s ? s->time_us : 0;
    LeaveCriticalSection(&e->lock);
    if (A1) wr64(A1, (uint64_t)t);
    RET(s ? ST_OK : ST_END);
}
static void ext_sample_meta(Ctx *c) { ONCE("Extractor::GetSampleMetaData%s", ""); if (A1) G->md_clear(c, A1); RET(ST_OK); }
static void ext_buffered(Ctx *c) {
    Ext *e = impl(A0);
    if (A1) wr64(A1, 0);
    if (A2) wr64(A2, (uint64_t)(e ? e->duration_us : 0));
    RET(ST_OK);
}
static void ext_init(Ctx *c) { ONCE("Extractor::Init(container %d)", (int)A1); RET(ST_OK); }

/* ---- Decoder */
typedef struct { int used, acquired; Sample *s; int64_t time_us; uint32_t flags; } OutSlot;
typedef struct {
    CRITICAL_SECTION lock;
    int type, format, mode;
    uint64_t ev[4];                                      /* input available, output available, format changed, error */
    unsigned char in_mem[IN_SLOTS][SLOT_BYTES];
    int in_busy[IN_SLOTS];
    OutSlot out[OUT_SLOTS];
    int video, w, h, rate, ch, format_sent, started;
    size_t max_len;
    uint64_t decoded;
} Dec;
enum { EV_INPUT, EV_OUTPUT, EV_FORMAT, EV_ERROR };

static void dec_ctor(Ctx *c) {                          /* Decoder(DecoderType, DecoderOutputFormat, DecoderMode, int) */
    static volatile LONG checked;
    uint64_t obj = A0, vp = vtable_of("_ZTVN5movie7DecoderE");
    Dec *d = calloc(1, sizeof *d);
    InitializeCriticalSection(&d->lock);
    d->type = (int)A1; d->format = (int)A2; d->mode = (int)A3;
    d->video = d->type >= 1 && d->type <= 3;             /* 1 H.264, 2 VP8, 3 VP9; 4 AAC, 5 Vorbis [Witch Time's notes] */
    wr64(obj, vp); wr64(obj + 8, (uint64_t)(uintptr_t)d);
    mlog("Decoder created (type %d, output format %d, mode %d, %d)", d->type, d->format, d->mode, (int)A4);
    if (!InterlockedExchange(&checked, 1)) check_vtable("movie::Decoder", vp);
    RET(obj);
}
static void dec_clear(Dec *d) {
    for (int i = 0; i < OUT_SLOTS; i++) { free(d->out[i].s); memset(&d->out[i], 0, sizeof d->out[i]); }
    memset(d->in_busy, 0, sizeof d->in_busy);
}
static void dec_dtor(Ctx *c) {
    Dec *d = impl(A0);
    if (d) {
        mlog("Decoder destroyed (type %d): %llu outputs", d->type, (unsigned long long)d->decoded);
        dec_clear(d);
        DeleteCriticalSection(&d->lock);
        free(d);
        wr64(A0 + 8, 0);
    }
    RET(A0);
}
static void dec_configure(Ctx *c) {
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    int32_t v;
    if (A1 && G->md_find_i32(c, A1, "width", &v)) d->w = v;
    if (A1 && G->md_find_i32(c, A1, "height", &v)) d->h = v;
    if (A1 && G->md_find_i32(c, A1, "sample-rate", &v)) d->rate = v;
    if (A1 && G->md_find_i32(c, A1, "channel-count", &v)) d->ch = v;
    mlog("Decoder::Configure (type %d): %dx%d, %d Hz %d ch", d->type, d->w, d->h, d->rate, d->ch);
    RET(ST_OK);
}
static void dec_register_events(Ctx *c) {
    Dec *d = impl(A0);
    if (!d || !A1) { RET(ST_INVALID); return; }
    for (int i = 0; i < 4; i++) d->ev[i] = rd64(A1 + 8ull * i);
    RET(ST_OK);
}
static int out_count(Dec *d) { int n = 0; for (int i = 0; i < OUT_SLOTS; i++) n += d->out[i].used; return n; }
static int in_count(Dec *d) { int n = 0; for (int i = 0; i < IN_SLOTS; i++) n += d->in_busy[i]; return n; }
static void dec_start(Ctx *c) {
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    d->started = 1;
    mlog("Decoder::Start (type %d)", d->type);
    G->signal(c, d->ev[EV_INPUT]);
    RET(ST_OK);
}
static void dec_stop(Ctx *c) {
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    EnterCriticalSection(&d->lock); d->started = 0; dec_clear(d); LeaveCriticalSection(&d->lock);
    mlog("Decoder::Stop (type %d)", d->type);
    RET(ST_OK);
}
static void dec_flush(Ctx *c) {
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    EnterCriticalSection(&d->lock); dec_clear(d); LeaveCriticalSection(&d->lock);
    mlog("Decoder::Flush/Reset (type %d)", d->type);
    if (d->started) G->signal(c, d->ev[EV_INPUT]);
    RET(ST_OK);
}
static void dec_acquire_input(Ctx *c) {                 /* AcquireInputBufferIndex(int *index, int *moreAvailable) */
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    EnterCriticalSection(&d->lock);
    int idx = -1, room = OUT_SLOTS - out_count(d) - in_count(d);
    for (int i = 0; i < IN_SLOTS && room > 0; i++) if (!d->in_busy[i]) { idx = i; break; }
    if (idx >= 0) d->in_busy[idx] = 1;
    int more = 0;
    if (idx >= 0) { room--; for (int i = 0; i < IN_SLOTS; i++) if (!d->in_busy[i] && room-- > 0) more++; }
    LeaveCriticalSection(&d->lock);
    if (idx < 0) { RET(ST_NO_INPUT); return; }
    if (A1) wr32(A1, (uint32_t)idx);
    if (A2) wr32(A2, (uint32_t)more);
    RET(ST_OK);
}
static void dec_input_buffer(Ctx *c) {                  /* GetInputBuffer(int, Buffer *): our slot memory */
    Dec *d = impl(A0);
    int i = (int)A1;
    if (!d || i < 0 || i >= IN_SLOTS || !A2) { RET(ST_INVALID); return; }
    G->buf_set_data(c, A2, (uint64_t)(uintptr_t)d->in_mem[i], SLOT_BYTES);
    G->buf_set_range(c, A2, 0, 0);
    RET(ST_OK);
}
static void dec_send_input(Ctx *c) {                    /* SendInputBufferForDecode(int index, int offset, int size, int64 timeUs, unsigned flags) */
    Dec *d = impl(A0);
    int i = (int)A1, off = (int)A2, size = (int)A3;
    int64_t time_us = (int64_t)A4;
    uint32_t flags = (uint32_t)c->x[5];
    if (!d || i < 0 || i >= IN_SLOTS) { RET(ST_INVALID); return; }
    Token t = {0};
    if (size >= (int)sizeof t && off >= 0 && off + size <= SLOT_BYTES) memcpy(&t, d->in_mem[i] + off, sizeof t);
    Sample *s = t.magic == TOKEN_MAGIC ? t.s : NULL;
    if (!s && !(flags & FLAG_EOS)) ONCE("Decoder::SendInputBufferForDecode: input without a token (size %d, flags 0x%x): ignored", size, flags);
    int send_format = 0, queued = 0;
    EnterCriticalSection(&d->lock);
    d->in_busy[i] = 0;
    if (s || (flags & FLAG_EOS)) {
        for (int k = 0; k < OUT_SLOTS; k++) if (!d->out[k].used) {
            d->out[k].used = 1; d->out[k].acquired = 0; d->out[k].s = s; d->out[k].time_us = s ? s->time_us : time_us; d->out[k].flags = flags;
            queued = 1;
            break;
        }
        if (!queued) { free(s); mlog("Decoder: output queue full, a sample was dropped"); }
        if (s) {
            if (s->len > d->max_len) d->max_len = s->len;
            if (d->video && (s->w != d->w || s->h != d->h)) { d->w = s->w; d->h = s->h; d->format_sent = 0; }
            if (!d->format_sent) { d->format_sent = 1; send_format = 1; }
        }
    }
    LeaveCriticalSection(&d->lock);
    if (send_format) G->signal(c, d->ev[EV_FORMAT]);
    if (queued) G->signal(c, d->ev[EV_OUTPUT]);
    G->signal(c, d->ev[EV_INPUT]);
    RET(ST_OK);
}
static void dec_acquire_output(Ctx *c) {                /* AcquireOutputBufferIndex(int *index, int64 *timeUs, unsigned *flags, int *more) */
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    EnterCriticalSection(&d->lock);
    int idx = -1, more = 0;
    int64_t best = 0;
    for (int k = 0; k < OUT_SLOTS; k++)                 /* oldest first (the queue fills in decode order; times only rise) */
        if (d->out[k].used && !d->out[k].acquired && (idx < 0 || d->out[k].time_us < best)) { idx = k; best = d->out[k].time_us; }
    if (idx >= 0) {
        d->out[idx].acquired = 1;
        for (int k = 0; k < OUT_SLOTS; k++) more += d->out[k].used && !d->out[k].acquired;
    }
    OutSlot o = idx >= 0 ? d->out[idx] : (OutSlot){0};
    LeaveCriticalSection(&d->lock);
    if (idx < 0) { RET(ST_NO_OUTPUT); return; }
    if (A1) wr32(A1, (uint32_t)idx);
    if (A2) wr64(A2, (uint64_t)o.time_us);
    if (A3) wr32(A3, o.flags);
    if (A4) wr32(A4, (uint32_t)more);
    RET(ST_OK);
}
/* texture mode (output format 3): Buffer::Base() is the game's NVNtexture; the graphics layer writes the frame into it */
typedef int (*TexUpload)(uint64_t tex, const uint8_t *nv12, int w, int h, int *tw, int *th, int *tf);
static TexUpload tex_upload(void) {
    static TexUpload f;
    static volatile LONG looked;
    if (!InterlockedExchange(&looked, 1)) {
        HMODULE g = GetModuleHandleA("mpjgfx.dll");
        f = g ? (TexUpload)(void *)GetProcAddress(g, "mpjgfx_texture_from_nv12") : NULL;
        if (!f) mlog("texture mode: mpjgfx.dll has no mpjgfx_texture_from_nv12: frames are not shown");
    }
    return f;
}
static void copy_out(Ctx *c, Dec *d, int idx, uint64_t b) {
    Sample *s = d->out[idx].s;
    size_t len = s ? s->len : 0;
    uint64_t base = G->buf_base(c, b), cap = G->buf_capacity(c, b);
    if (d->video && d->format == 3) {
        TexUpload up = tex_upload();
        int tw = 0, th = 0, tf = 0, r = up && s && base ? up(base, s->data, s->w, s->h, &tw, &th, &tf) : -3;
        if (r && s) ONCE("texture mode: frame not written (result %d; texture 0x%llx %dx%d format 0x%x)", r, (unsigned long long)base, tw, th, tf);
        else ONCE("texture mode: frames go into texture 0x%llx (%dx%d, NVN format 0x%x)", (unsigned long long)base, tw, th, tf);
        if (s) {
            d->decoded++;
            if (d->decoded == 1 || d->decoded % 300 == 0) mlog("texture mode: %llu frames shown (movie time %.2f s)", (unsigned long long)d->decoded, s->time_us / 1e6);
        }
        /* the SDK's decoder in texture mode copies AND releases here (DecoderImpl::CopyOutputBufferToClientTextureAndRelease):
         * the game never calls ReleaseOutputBufferIndex for these (trace of 2026-11-20: 16 outputs taken, none released, the
         * queue full, the movie stuck on its first frame) */
        EnterCriticalSection(&d->lock);
        free(d->out[idx].s);
        memset(&d->out[idx], 0, sizeof d->out[idx]);
        LeaveCriticalSection(&d->lock);
        G->signal(c, d->ev[EV_INPUT]);
        return;                                          /* the Buffer is the texture's handle: left as it is */
    }
    if (len && (!base || cap < len)) {
        ONCE("Decoder::GetOutputBuffer: the game's buffer is %s (capacity %llu, frame %zu bytes): it gets ours",
             base ? "too small" : "empty", (unsigned long long)cap, len);
        G->buf_set_data(c, b, (uint64_t)(uintptr_t)s->data, len);
    } else if (len) memcpy((void *)(uintptr_t)base, s->data, len);
    G->buf_set_range(c, b, 0, (int32_t)len);
    d->decoded++;
}
static void dec_output_buffer(Ctx *c) {                 /* GetOutputBuffer(int, Buffer *) */
    Dec *d = impl(A0);
    int i = (int)A1;
    if (!d || i < 0 || i >= OUT_SLOTS || !d->out[i].used || !A2) { RET(ST_INVALID); return; }
    copy_out(c, d, i, A2);
    RET(ST_OK);
}
static void set_format(Ctx *c, Dec *d, uint64_t md) {
    G->md_clear(c, md);
    if (d->video) {
        int w = d->w, h = d->h;
        G->md_str(c, md, "mime", "video/raw");
        G->md_i32(c, md, "width", w); G->md_i32(c, md, "height", h);
        G->md_i32(c, md, "stride", w); G->md_i32(c, md, "slice-height", h);
        G->md_i32(c, md, "crop-width", w); G->md_i32(c, md, "crop-height", h);
        G->md_i32(c, md, "color-format", 21);            /* OMX_COLOR_FormatYUV420SemiPlanar = NV12 */
        G->md_i32(c, md, "nv12-width", w); G->md_i32(c, md, "nv12-height", h);
        G->md_i32(c, md, "nv12-y-stride", w); G->md_i32(c, md, "nv12-uv-stride", w);
        G->md_i32(c, md, "nv12-y-offset", 0); G->md_i32(c, md, "nv12-uv-offset", w * h);
        G->md_i32(c, md, "nv12-colorspace", 0);
    } else {
        G->md_str(c, md, "mime", "audio/raw");
        G->md_i32(c, md, "sample-rate", d->rate); G->md_i32(c, md, "channel-count", d->ch);
        G->md_i32(c, md, "pcm-encoding", 2);             /* 16-bit */
    }
}
static void dec_output_buffer_md(Ctx *c) {              /* GetOutputBuffer(int, Buffer *, MediaData *) */
    Dec *d = impl(A0);
    int i = (int)A1;
    if (!d || i < 0 || i >= OUT_SLOTS || !d->out[i].used || !A2) { RET(ST_INVALID); return; }
    copy_out(c, d, i, A2);
    if (A3) set_format(c, d, A3);
    RET(ST_OK);
}
static void dec_output_format(Ctx *c) {                 /* GetOutputFormat(MediaData *) */
    Dec *d = impl(A0);
    if (!d || !A1) { RET(ST_INVALID); return; }
    set_format(c, d, A1);
    RET(ST_OK);
}
static void dec_output_buffer_format(Ctx *c) {          /* GetOutputBufferFormat(int, MediaData *) */
    Dec *d = impl(A0);
    if (!d || !A2) { RET(ST_INVALID); return; }
    set_format(c, d, A2);
    RET(ST_OK);
}
static void dec_output_size(Ctx *c) {                   /* GetOutputBufferSize(int *size, int *count) */
    Dec *d = impl(A0);
    if (!d) { RET(ST_INVALID); return; }
    size_t sz = d->video ? (size_t)d->w * d->h * 3 / 2 : (d->max_len ? d->max_len : 0x10000);
    if (A1) wr32(A1, (uint32_t)sz);
    if (A2) wr32(A2, OUT_SLOTS);
    RET(ST_OK);
}
static void dec_release_output(Ctx *c) {                /* ReleaseOutputBufferIndex(int) */
    Dec *d = impl(A0);
    int i = (int)A1;
    if (!d || i < 0 || i >= OUT_SLOTS) { RET(ST_INVALID); return; }
    EnterCriticalSection(&d->lock);
    free(d->out[i].s);
    memset(&d->out[i], 0, sizeof d->out[i]);
    LeaveCriticalSection(&d->lock);
    G->signal(c, d->ev[EV_INPUT]);
    RET(ST_OK);
}
static void dec_last_error(Ctx *c) { RET(ST_OK); }

/* ---- the library's setup functions stay lifted (allocator, core mask, priority: plain data) */

HleEntry hle_movie_table[] = {      /* not const: MPJ_MOVIE_LOG=1 routes every entry through movie_traced */
    {"_ZN5movie9ExtractorC1ENS_13ContainerTypeE", ext_ctor},
    {"_ZN5movie9ExtractorC2ENS_13ContainerTypeE", ext_ctor},
    {"_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE", ext_ctor},
    {"_ZN5movie9ExtractorC2ENS_13ContainerTypeENS_9CacheSizeE", ext_ctor},
    {"_ZN5movie9Extractor4InitENS_13ContainerTypeENS_9CacheSizeE", ext_init},
    {"_ZN5movie9ExtractorD1Ev", ext_dtor},
    {"_ZN5movie9ExtractorD2Ev", ext_dtor},
    {"_ZN5movie9Extractor13SetDataSourceEPKc", ext_source_path},
    {"_ZN5movie9Extractor13SetDataSourceEPNS_18ClientStreamReaderEPKc", ext_source_reader},
    {"_ZN5movie9Extractor13SetDataSourceEPKvi", ext_source_memory},
    {"_ZN5movie9Extractor13GetTrackCountEPi", ext_track_count},
    {"_ZN5movie9Extractor21GetTrackConfigurationEiPNS_9MediaDataE", ext_track_config},
    {"_ZN5movie9Extractor11SelectTrackEi", ext_select_track},
    {"_ZN5movie9Extractor13UnselectTrackEi", ext_unselect_track},
    {"_ZN5movie9Extractor6SeekToEl", ext_seek},
    {"_ZN5movie9Extractor7AdvanceEv", ext_advance},
    {"_ZN5movie9Extractor4ReadEPNS_6BufferE", ext_read},
    {"_ZN5movie9Extractor29GetTrackIndexForAvailableDataEPm", ext_track_available},
    {"_ZN5movie9Extractor13GetSampleTimeEPl", ext_sample_time},
    {"_ZN5movie9Extractor17GetSampleMetaDataEPNS_9MediaDataE", ext_sample_meta},
    {"_ZN5movie9Extractor16GetBufferedRangeEPlS1_", ext_buffered},
    {"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", dec_ctor},
    {"_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", dec_ctor},
    {"_ZN5movie7DecoderD1Ev", dec_dtor},
    {"_ZN5movie7DecoderD2Ev", dec_dtor},
    {"_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE", dec_configure},
    {"_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE", dec_register_events},
    {"_ZN5movie7Decoder5StartEv", dec_start},
    {"_ZN5movie7Decoder4StopEv", dec_stop},
    {"_ZN5movie7Decoder5ResetEv", dec_flush},
    {"_ZN5movie7Decoder5FlushEv", dec_flush},
    {"_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj", dec_send_input},
    {"_ZN5movie7Decoder24ReleaseOutputBufferIndexEi", dec_release_output},
    {"_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE", dec_output_format},
    {"_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_", dec_acquire_output},
    {"_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_", dec_output_size},
    {"_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE", dec_output_buffer},
    {"_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_", dec_acquire_input},
    {"_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE", dec_input_buffer},
    {"_ZN5movie7Decoder12GetLastErrorEv", dec_last_error},
    {"_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE", dec_output_buffer_md},
    {"_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE", dec_output_buffer_format},
    {NULL, NULL}
};

/* ---------------------------------------------------------------- nn::diag aborts: the message, not the observer
 * nn::diag::detail::VAbortImpl(const char *condition, const char *function, const char *file, int line, const Result *,
 * const os::UserExceptionInfo *, const char *format, va_list &): the SDK's abort observer reads nn::am (not set up
 * here) and crashed before the message was shown. The format string is shown as it is (its arguments are not
 * formatted: AArch64 va_list). */
static const char *gstr(uint64_t p) { return p && cxxrt_readable(p, 1) ? (const char *)(uintptr_t)p : "(null)"; }
static void diag_vabort(Ctx *c) {
    uint32_t result = A4 && cxxrt_readable(A4, 4) ? rd32(A4) : 0;
    uint64_t off = 0;
    const char *caller = mpj_symbolize(c->x[30], &off);
    mpj_log_to("errors.log", "SDK abort: condition \"%.200s\" in %.200s (%.200s:%d), result 0x%x, message \"%.300s\"; caller %s+0x%llx",
               gstr(A0), gstr(A1), gstr(A2), (int)A3, result, gstr(c->x[6]), caller ? caller : "?", (unsigned long long)off);
    mpj_fatal(c, "SDK abort: \"%.200s\" in %.200s (%.200s:%d), result 0x%x (%04u-%04u), message \"%.300s\"", gstr(A0), gstr(A1), gstr(A2),
              (int)A3, result, 2000 + (result & 0x1FF), (result >> 9) & 0x1FFF, gstr(c->x[6]));
}
const HleEntry hle_diag_table[] = {
    {"_ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_RSt9__va_list", diag_vabort},
    {NULL, NULL}
};

/* MPJ_MOVIE_LOG=1: every call of the table above is logged (arguments x0..x5, result x0), first 4000 lines: each entry is
 * routed through movie_traced, which finds the real handler by the name of the running handler (hle.c) */
static HleFn g_movie_real[64];
static void movie_traced(Ctx *c) {
    static volatile LONG lines;
    const char *n = mpj_hostfn_current_name();
    HleFn fn = NULL;
    for (int i = 0; hle_movie_table[i].name && i < 64; i++) if (!strcmp(hle_movie_table[i].name, n)) { fn = g_movie_real[i]; break; }
    if (!fn) mpj_fatal(c, "movie trace: no handler for %s", n);
    uint64_t a[6] = {c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5]};
    MpjThread *t = mpj_thread_current();
    fn(c);
    if (InterlockedIncrement(&lines) <= 4000) {
        const char *s = n + (strncmp(n, "_ZN5movie", 9) ? 0 : 9);
        mlog("call t%x %-48.48s (%llx, %llx, %llx, %llx, %llx, %llx) -> 0x%llx", t ? t->handle : 0, s, (unsigned long long)a[0], (unsigned long long)a[1],
             (unsigned long long)a[2], (unsigned long long)a[3], (unsigned long long)a[4], (unsigned long long)a[5], (unsigned long long)c->x[0]);
    }
}
void mpj_movie_init(void) {
    g_log_all = getenv("MPJ_MOVIE_LOG") != NULL;
    if (!g_log_all) return;
    for (int i = 0; hle_movie_table[i].name && i < 64; i++) { g_movie_real[i] = hle_movie_table[i].fn; hle_movie_table[i].fn = movie_traced; }
}
