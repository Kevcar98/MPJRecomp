/* SPDX-License-Identifier: GPL-3.0-or-later
 * Unit test of the IPC service layer (system/runtime/ipc.c) and the silent audio renderer (srv_audio.c): messages are
 * built by hand the way the SDK's client builds them and sent through guest_svc (SendSyncRequest on the thread's TLS).
 * No game files. Run: <build>\mpj_ipc_test.exe  (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint8_t *tls;                                        /* the test thread's TLS message buffer */
static uint64_t svc(uint32_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *o1) {
    Ctx *c = &mpj_thread_current()->ctx;
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2;
    guest_svc(c, n);
    if (o1) *o1 = c->x[1];
    return (uint32_t)c->x[0];
}

typedef struct { uint64_t addr, size; } Buf;
typedef struct {
    uint32_t type, cmd, domain_obj, domain_kind;
    const void *data; uint32_t size;
    int pid; uint32_t copy[4]; int ncopy;
    Buf a[2]; int na; Buf b[2]; int nb;
} Msg;

/* writes a HIPC message into tls */
static void build(const Msg *m) {
    uint32_t *w = (uint32_t *)tls;
    memset(tls, 0, 0x100);
    size_t off = 8;
    int special = m->pid || m->ncopy;
    if (special) {
        w[2] = (uint32_t)(m->pid ? 1 : 0) | (uint32_t)(m->ncopy << 1);
        off = 12;
        if (m->pid) { uint64_t pid = 0x51; memcpy(tls + off, &pid, 8); off += 8; }
        for (int i = 0; i < m->ncopy; i++, off += 4) memcpy(tls + off, &m->copy[i], 4);
    }
    for (int i = 0; i < m->na; i++, off += 12) { uint32_t d[3] = {(uint32_t)m->a[i].size, (uint32_t)m->a[i].addr, (uint32_t)((m->a[i].addr >> 32) & 0xF) << 28 | (uint32_t)((m->a[i].addr >> 36) & 0x7) << 2}; memcpy(tls + off, d, 12); }
    for (int i = 0; i < m->nb; i++, off += 12) { uint32_t d[3] = {(uint32_t)m->b[i].size, (uint32_t)m->b[i].addr, (uint32_t)((m->b[i].addr >> 32) & 0xF) << 28 | (uint32_t)((m->b[i].addr >> 36) & 0x7) << 2}; memcpy(tls + off, d, 12); }
    size_t raw = off, p;
    uint32_t words;
    if (m->type >= 16) {                                    /* TIPC */
        memcpy(tls + raw, m->data, m->size);
        words = (m->size + 3) / 4;
    } else {
        p = ((uintptr_t)tls + raw + 15 & ~(uintptr_t)15) - (uintptr_t)tls;
        size_t q = p;
        if (m->domain_obj) {
            uint8_t dh[16] = {0};
            dh[0] = (uint8_t)(m->domain_kind ? m->domain_kind : 1);
            uint16_t ds = (uint16_t)(16 + m->size);
            memcpy(dh + 2, &ds, 2); memcpy(dh + 4, &m->domain_obj, 4);
            memcpy(tls + q, dh, 16); q += 16;
        }
        uint32_t h[4] = {0x49434653u, 1, m->cmd, 0};
        memcpy(tls + q, h, 16); q += 16;
        memcpy(tls + q, m->data, m->size); q += m->size;
        words = (uint32_t)((q - p + 16 + 3) / 4);
    }
    w[0] = m->type | (uint32_t)m->na << 20 | (uint32_t)m->nb << 24;
    w[1] = words | (special ? 0x80000000u : 0);
}

typedef struct { uint32_t result; const uint8_t *data; uint32_t copy[4], move[4]; int ncopy, nmove; uint32_t objs[4]; int nobjs; } Reply;
static Reply parse(int tipc, int domain, uint32_t out_size) {
    Reply r; memset(&r, 0, sizeof r);
    const uint32_t *w = (const uint32_t *)tls;
    size_t off = 8;
    if (w[1] & 0x80000000u) {
        r.ncopy = (w[2] >> 1) & 0xF; r.nmove = (w[2] >> 5) & 0xF;
        off = 12;
        for (int i = 0; i < r.ncopy; i++, off += 4) memcpy(&r.copy[i], tls + off, 4);
        for (int i = 0; i < r.nmove; i++, off += 4) memcpy(&r.move[i], tls + off, 4);
    }
    if (tipc) { memcpy(&r.result, tls + off, 4); r.data = tls + off + 4; return r; }
    size_t p = ((uintptr_t)tls + off + 15 & ~(uintptr_t)15) - (uintptr_t)tls;
    if (domain) { memcpy(&r.nobjs, tls + p, 4); p += 16; }
    const uint32_t *h = (const uint32_t *)(tls + p);
    CHECK(h[0] == 0x4F434653u, "reply has an SFCO header");
    r.result = h[2];
    r.data = tls + p + 16;
    if (domain) for (int i = 0; i < r.nobjs && i < 4; i++) memcpy(&r.objs[i], r.data + out_size + 4 * i, 4);
    return r;
}

static uint32_t send_req(uint32_t h) { return (uint32_t)svc(0x21, h, 0, 0, NULL); }

int main(int argc, char **argv) {
    char tmp[MAX_PATH], work[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_ipc_test_%lu", tmp, GetCurrentProcessId());
    CreateDirectoryA(work, NULL);
    mpj_log_open(work);
    mpj_work_dir = work;
    MpjThread *me = mpj_thread_adopt(44);
    tls = (uint8_t *)(uintptr_t)me->ctx.tpidrro;
    uint64_t h64;

    CHECK(svc(0x1F, 0, (uint64_t)(uintptr_t)"sm:", 0, &h64) == 0, "ConnectToNamedPort(sm:)");
    uint32_t sm = (uint32_t)h64;

    if (argc > 1 && !strcmp(argv[1], "--unknown-service")) {        /* child: must stop with the name */
        uint64_t name = 0; memcpy(&name, "nosuch", 6);
        Msg m = {.type = 17, .data = &name, .size = 8};
        build(&m); send_req(sm);
        return 0;                                                   /* not reached */
    }

    /* sm over TIPC */
    Msg m = {.type = 16, .pid = 1};
    build(&m);
    CHECK(send_req(sm) == 0, "SendSyncRequest RegisterClient");
    CHECK(parse(1, 0, 0).result == 0, "RegisterClient result 0");
    uint64_t name = 0; memcpy(&name, "audren:u", 8);
    m = (Msg){.type = 17, .data = &name, .size = 8};
    build(&m); send_req(sm);
    Reply r = parse(1, 0, 0);
    CHECK(r.result == 0 && r.nmove == 1, "GetServiceHandle(audren:u) -> one move handle");
    uint32_t audren = r.move[0];

    /* CMIF on a plain session: GetWorkBufferSize */
    uint8_t param[0x34] = {0};
    uint32_t pv[13] = {48000, 240, 24, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0x3031564Eu};
    memcpy(param, pv, sizeof pv);
    m = (Msg){.type = 6, .cmd = 1, .data = param, .size = sizeof param};
    build(&m); send_req(audren);
    r = parse(0, 0, 8);
    uint64_t wbs; memcpy(&wbs, r.data, 8);
    CHECK(r.result == 0 && wbs > 0x10000 && (wbs & 0xFFF) == 0, "GetWorkBufferSize: page-aligned, non-trivial");

    /* control: QueryPointerBufferSize, ConvertCurrentObjectToDomain */
    m = (Msg){.type = 5, .cmd = 3};
    build(&m); send_req(audren);
    r = parse(0, 0, 2);
    CHECK(r.result == 0 && *(const uint16_t *)r.data == 0x8000, "QueryPointerBufferSize");
    m = (Msg){.type = 5, .cmd = 0};
    build(&m); send_req(audren);
    r = parse(0, 0, 4);
    CHECK(r.result == 0 && *(const uint32_t *)r.data == 1, "ConvertCurrentObjectToDomain -> object 1");

    /* domain: OpenAudioRenderer -> object id */
    uint8_t open_args[0x48] = {0};
    memcpy(open_args, param, sizeof param);
    uint64_t tm_size = wbs; memcpy(open_args + 0x38, &tm_size, 8);
    uint64_t tmh;
    static uint8_t tmem[0x20000];
    svc(0x15, 0, (uint64_t)(uintptr_t)tmem, sizeof tmem, &tmh);
    m = (Msg){.type = 6, .cmd = 0, .domain_obj = 1, .data = open_args, .size = sizeof open_args, .pid = 1,
              .copy = {(uint32_t)tmh, 0xFFFF8001u}, .ncopy = 2};
    build(&m); send_req(audren);
    r = parse(0, 1, 0);
    CHECK(r.result == 0 && r.nobjs == 1 && r.objs[0] >= 2, "OpenAudioRenderer in a domain -> a new object id");
    uint32_t ren = r.objs[0];

    m = (Msg){.type = 6, .cmd = 0, .domain_obj = ren};
    build(&m); send_req(audren);
    r = parse(0, 1, 4);
    CHECK(r.result == 0 && *(const uint32_t *)r.data == 48000, "IAudioRenderer::GetSampleRate = 48000");
    m = (Msg){.type = 6, .cmd = 7, .domain_obj = ren};
    build(&m); send_req(audren);
    r = parse(0, 1, 0);
    CHECK(r.result == 0 && r.ncopy == 1, "QuerySystemEvent -> one copy handle");
    uint32_t ev = r.copy[0];

    /* RequestUpdate: one PCM16 mono voice with two wave buffers of 480 samples (2 frames each) */
    /* IPC addresses are 39 bits, as on the console: the buffers live in guest memory (here: a guest stack) */
    enum { IN_SIZE = 0x40 + 0x10 + 4 * 0x20 + 0x170 + 0x140 + 0x10, OUT_SIZE = 0x40 + 4 * 0x10 + 0x10 + 0x20 + 0x10 + 0xB0 + 0x10 };
    uint8_t *gmem = (uint8_t *)(uintptr_t)(mpj_guest_stack(0x10000) - 0x10000);
    uint8_t *in = gmem, *out = gmem + 0x1000, *perf = gmem + 0x2000;
    int16_t (*pcm)[480] = (int16_t (*)[480])(gmem + 0x3000);
    uint32_t hdr[16] = {0x3031564Eu, 0x10, 4 * 0x20, 0x170, 0, 0, 0, 0x140, 0x10, 0, 0, 0, 0, 0, 0, IN_SIZE};
    memcpy(in, hdr, 0x40);
    uint8_t *pools = in + 0x50, *voice = pools + 4 * 0x20;
    uint32_t attach = 4; memcpy(pools + 0x10, &attach, 4);
    uint32_t vid = 0, rate = 48000, ch = 1; float pitch = 1.0f;
    memcpy(voice, &vid, 4); voice[8] = 1; voice[9] = 1; voice[0xA] = 0; voice[0xB] = 2;
    memcpy(voice + 0xC, &rate, 4); memcpy(voice + 0x18, &ch, 4); memcpy(voice + 0x1C, &pitch, 4);
    for (int k = 0; k < 2; k++) {
        uint8_t *wb = voice + 0x60 + k * 0x38;
        uint64_t a = (uint64_t)(uintptr_t)pcm[k], s = (480 * 2);
        int32_t end = 480;
        memcpy(wb, &a, 8); memcpy(wb + 8, &s, 8); memcpy(wb + 0x14, &end, 4);
    }
    m = (Msg){.type = 6, .cmd = 4, .domain_obj = ren, .na = 1, .a = {{(uint64_t)(uintptr_t)in, IN_SIZE}},
              .nb = 2, .b = {{(uint64_t)(uintptr_t)out, OUT_SIZE}, {(uint64_t)(uintptr_t)perf, 0x100}}};
    build(&m); send_req(audren);
    r = parse(0, 1, 0);
    CHECK(r.result == 0, "RequestUpdate");
    uint32_t pool_state; memcpy(&pool_state, out + 0x40, 4);
    CHECK(pool_state == 5, "memory pool RequestAttach -> Attached");
    uint32_t total; memcpy(&total, out + 0x3C, 4);
    CHECK(total == OUT_SIZE, "output header total = output buffer");

    m = (Msg){.type = 6, .cmd = 5, .domain_obj = ren};             /* Start */
    build(&m); send_req(audren);
    uint64_t idx;
    uint32_t hs[1] = {ev};
    Ctx *c = &me->ctx;
    c->x[1] = (uint64_t)(uintptr_t)hs; c->x[2] = 1; c->x[3] = 50000000;  /* 50 ms */
    guest_svc(c, 0x18);
    CHECK((uint32_t)c->x[0] == 0, "renderer event signalled within 50 ms after Start");
    Sleep(60);                                                       /* > 4 frames of 5 ms */
    for (int k = 0; k < 2; k++) voice[0x60 + k * 0x38 + 0x1A] = 1;    /* the client marks them sent */
    voice[8] = 0;
    build(&m); m.cmd = 4; build(&m);
    m = (Msg){.type = 6, .cmd = 4, .domain_obj = ren, .na = 1, .a = {{(uint64_t)(uintptr_t)in, IN_SIZE}},
              .nb = 2, .b = {{(uint64_t)(uintptr_t)out, OUT_SIZE}, {(uint64_t)(uintptr_t)perf, 0x100}}};
    build(&m); send_req(audren);
    uint64_t played; uint32_t consumed;
    memcpy(&played, out + 0x40 + 4 * 0x10, 8); memcpy(&consumed, out + 0x40 + 4 * 0x10 + 8, 4);
    printf("voice after 60 ms: %llu samples played, %u wave buffers released\n", (unsigned long long)played, consumed);
    CHECK(played == 960 && consumed == 2, "both wave buffers played (960 samples) and released");
    uint64_t frames; memcpy(&frames, out + OUT_SIZE - 0x10, 8);
    CHECK(frames >= 10 && frames <= 40, "render info: elapsed frames match 5 ms frames");
    printf("elapsed frames: %llu\n", (unsigned long long)frames);
    (void)idx;

    /* domain close of the renderer object */
    m = (Msg){.type = 6, .cmd = 0, .domain_obj = ren, .domain_kind = 2};
    build(&m);
    CHECK(send_req(audren) == 0, "domain close of the renderer");
    CHECK(svc(0x16, audren, 0, 0, NULL) == 0, "CloseHandle(audren session)");

    /* unknown service: a child process must stop with the service name */
    char cmd[MAX_PATH * 2], outp[MAX_PATH];
    GetModuleFileNameA(NULL, cmd + 1, MAX_PATH);
    cmd[0] = '"';
    strcat(cmd, "\" --unknown-service");
    snprintf(outp, sizeof outp, "%s\\child.txt", work);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE f = CreateFileA(outp, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = f; si.hStdError = f;
    CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(f);
    char text[4096] = {0};
    FILE *fp = fopen(outp, "rb"); if (fp) { fread(text, 1, sizeof text - 1, fp); fclose(fp); }
    CHECK(code != 0 && strstr(text, "\"nosuch\""), "unknown service stops the program with its name");

    printf("ipc_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
