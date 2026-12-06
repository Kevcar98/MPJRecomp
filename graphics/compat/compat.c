/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Witch Time's host runtime interface (hostrt.h, sdklift.h) over this project's system layer (mpjrt.dll), so the
 * graphics files in graphics/wt/ build unchanged. rpt_* is copied from Witch Time runtime/hostrt.c @ f8b24aa (GPL-3.0).
 *
 *   register_imports(defs)       -> mpj_hle_register: game imports / SDK functions answered by graphics handlers
 *   hostfn_address(name, fn)     -> mpj_hostfn_address: a guest address call_indirect routes to fn
 *   call_guest(c, addr)          -> call_indirect
 *   sdk_*                        -> the lifted sdk module (the whole SDK is lifted here)
 *   trace_printf                 -> run/gfx_trace.log when MPJ_GFX_TRACE=1
 *   report_and_exit(code)        -> flush, log, exit */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hostrt.h"
#include "sdklift.h"
#include "gfx_options.h"

/* ---------------------------------------------------------------- imports and host functions */
void register_imports(const ImportDef *defs, int count) {
    for (int i = 0; i < count; i++) mpj_hle_register(defs[i].name, defs[i].fn);
}
ImportFn import_lookup(const char *name) { return mpj_hle_find(name); }
ImportFn import_lookup_any(const char *name) { return mpj_hle_find(name); }

uint64_t hostfn_address(const char *name, ImportFn fn) { return mpj_hostfn_address(name, fn); }
const char *hostfn_current_name(void) { return mpj_hostfn_current_name(); }
unsigned long long hostfn_current_calls(void) { return mpj_hostfn_current_calls(); }

void print_hostfn_summary(FILE *out) {
    int n = mpj_hostfn_count(), used = 0;
    for (int i = 0; i < n; i++) { unsigned long long k; mpj_hostfn_info(i, &k); used += k != 0; }
    fprintf(out, "host functions handed out: %d, called: %d\n", n, used);
}
void print_import_summary(FILE *out) { (void)out; }     /* the system layer writes run/imports.log */

void call_guest(Ctx *c, uint64_t addr) { call_indirect(c, addr); }

uint64_t guest_function_of(uint64_t host_rip) { (void)host_rip; return 0; }

void *import_data(const char *name) {
    uint64_t a;
    return mpj_lookup_global(name, &a) ? (void *)(uintptr_t)a : NULL;
}
void import_set_address(const char *name, void *addr) {
    mpj_fatal(NULL, "graphics: import_set_address(%s, %p) is not supported here", name, addr);
}

/* Witch Time's C++ runtime (cxxrt) is not used here: the SDK's own lifted C++ runtime runs. */
void cxxrt_guest_region(uint64_t base, uint64_t size) { (void)base; (void)size; }
void cxxrt_mem_changed(uint64_t base, uint64_t size) { (void)base; (void)size; }

/* ---------------------------------------------------------------- reports */
static int trace_on = -1;
void trace_printf(const char *fmt, ...) {
    if (trace_on < 0) { const char *e = getenv("MPJ_GFX_TRACE"); trace_on = e && *e == '1'; }
    if (!trace_on) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    size_t n = strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    mpj_log_to("gfx_trace.log", "%s", buf);
}

/* from Witch Time hostrt.c: between rpt_begin and the outermost rpt_end, rpt_printf collects this thread's lines and
 * writes them in one call (periodic reports of the render thread) */
#define RPT_CAP 32768
static _Thread_local char *t_rpt;
static _Thread_local int t_rpt_len, t_rpt_depth;
/* [mpj] to-fix 6: the reports are written by a thread of their own. stdout is unbuffered (mpjgfx_init) and goes to
 * run/console.txt (console.log under the launcher); on a slow disk one write took 15-50 ms and the reports of a frame
 * (frame % 600: about 15 writes) held the present job 150-200 ms every 10 s. rpt_end now queues its buffer; the writer
 * thread writes each one with WriteFile on the stdout handle (no CRT stream lock held, so another thread's printf is not
 * kept waiting by the queue). Full queue or no thread: written at once, as before. rpt_drain() (report_and_exit) waits
 * for the queue to empty. */
#define RQ_N 64
static char *g_rq_buf[RQ_N]; static int g_rq_len[RQ_N];
static volatile LONG g_rq_head, g_rq_tail;               /* head: next to write (writer), tail: next free (producers, under g_rq_cs) */
static CRITICAL_SECTION g_rq_cs; static HANDLE g_rq_ev, g_rq_idle; static volatile LONG g_rq_state;      /* 0 none, 1 starting, 2 running, 3 failed */
static void rq_out(const char *p, int n) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE); DWORD w;
    if (h && h != INVALID_HANDLE_VALUE) { while (n > 0 && WriteFile(h, p, (DWORD)n, &w, NULL) && w) { p += w; n -= (int)w; } }
}
static DWORD WINAPI rq_thread(LPVOID unused) {
    (void)unused;
    for (;;) {
        WaitForSingleObject(g_rq_ev, INFINITE);
        while (g_rq_head != g_rq_tail) {
            int i = g_rq_head % RQ_N;
            rq_out(g_rq_buf[i], g_rq_len[i]);
            free(g_rq_buf[i]); g_rq_buf[i] = NULL;
            InterlockedIncrement(&g_rq_head);
        }
        SetEvent(g_rq_idle);
    }
    return 0;
}
static int rq_start(void) {
    LONG st = InterlockedCompareExchange(&g_rq_state, 1, 0);
    if (st == 0) {
        InitializeCriticalSection(&g_rq_cs);
        g_rq_ev = CreateEventW(NULL, FALSE, FALSE, NULL); g_rq_idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        HANDLE t = g_rq_ev && g_rq_idle ? CreateThread(NULL, 0, rq_thread, NULL, 0, NULL) : NULL;
        if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); }
        InterlockedExchange(&g_rq_state, t ? 2 : 3);
        return t != NULL;
    }
    while (g_rq_state == 1) Sleep(0);
    return g_rq_state == 2;
}
static int rq_push(const char *p, int n) {
    if (!rq_start()) return 0;
    char *b = malloc((size_t)n);
    if (!b) return 0;
    memcpy(b, p, (size_t)n);
    EnterCriticalSection(&g_rq_cs);
    if (g_rq_tail - g_rq_head >= RQ_N) { LeaveCriticalSection(&g_rq_cs); free(b); return 0; }
    int i = g_rq_tail % RQ_N; g_rq_buf[i] = b; g_rq_len[i] = n;
    ResetEvent(g_rq_idle);
    InterlockedIncrement(&g_rq_tail);
    LeaveCriticalSection(&g_rq_cs);
    SetEvent(g_rq_ev);
    return 1;
}
void rpt_drain(void) {
    if (g_rq_state != 2) return;
    for (int k = 0; k < 200 && g_rq_head != g_rq_tail; k++) { SetEvent(g_rq_ev); WaitForSingleObject(g_rq_idle, 25); }
}
static void rpt_write(void) {
    if (!t_rpt_len) return;
    if (!rq_push(t_rpt, t_rpt_len)) { fflush(stdout); rq_out(t_rpt, t_rpt_len); }
    t_rpt_len = 0;
}
void rpt_begin(void) { t_rpt_depth++; }
void rpt_end(void) { if (t_rpt_depth > 0 && --t_rpt_depth == 0) rpt_write(); }
int rpt_printf(const char *fmt, ...) {
    va_list ap;
    int n;
    if (t_rpt_depth > 0 && !t_rpt) t_rpt = malloc(RPT_CAP);
    if (t_rpt_depth <= 0 || !t_rpt) { va_start(ap, fmt); n = vprintf(fmt, ap); va_end(ap); return n; }
    va_start(ap, fmt); n = vsnprintf(t_rpt + t_rpt_len, (size_t)(RPT_CAP - t_rpt_len), fmt, ap); va_end(ap);
    if (n >= 0 && n < RPT_CAP - t_rpt_len) { t_rpt_len += n; return n; }
    rpt_write();
    va_start(ap, fmt); n = vsnprintf(t_rpt, RPT_CAP, fmt, ap); va_end(ap);
    if (n >= 0 && n < RPT_CAP) t_rpt_len = n;
    return n;
}

void display_report(FILE *out);                 /* display.c: frame report, then nvn_gl_report -> the Vulkan shutdown */

void report_and_exit(int code) {
    rpt_drain();                                 /* [mpj] to-fix 6: the queued reports first */
    print_hostfn_summary(stdout);
    /* [mpj] M11 performance pass: the display report ends in the Vulkan shutdown, which writes the driver's pipeline
     * cache (cache/vk/pipelines_*.bin). Without it every start compiled every pipeline again (NOTES 2026-11-28). */
    if (!code) { mpj_exit_begin(); display_report(stdout); }
    fflush(stdout);
    mpj_log("graphics: stopped with code %d (see run/console.txt for the graphics layer's report)", code);
    if (code) mpj_fatal(NULL, "graphics layer stopped (code %d)", code);
    ExitProcess(0);
}

/* nn::oe exit request (Witch Time nnmisc.c): closing the window. Not wired to nn::oe's message queue yet: 0 = the
 * window closes the program at once. */
int oe_exit_request(void) { return 0; }

/* ---------------------------------------------------------------- the lifted SDK */
uint64_t mpj_gfx_sdk_base;
int mpj_gfx_sdk_located(void);           /* nvn_sdk_mpj.c: fills mpj_sdka[] on first use */
int sdk_image_ready(void) { return mpj_gfx_sdk_base != 0 && mpj_gfx_sdk_located(); }
uint64_t sdk_symbol(const char *name) {
    uint64_t a;
    return mpj_lookup_global(name, &a) ? a : 0;
}
ImportFn sdk_lifted(const char *name) {
    uint64_t a = sdk_symbol(name);
    return a ? mpj_lookup_fn(a) : NULL;
}
void sdk_dispatch(Ctx *c, uint64_t addr) { call_indirect(c, addr); }

/* ---------------------------------------------------------------- entry from the system layer (boot.c) */
void register_nvn_imports(void);        /* wt/nvn_stub.c */
void register_display_imports(void);    /* wt/display.c */

/* The game's nvnBootstrapLoader calls: the first one locates what nvn_sdk.c needs in the SDK (rtld has relocated it and
 * the SDK is initialised by then; nvn_sdk.c reads the offsets before its own start-up check runs, so they must be in
 * place before any NVN function is handed out), then Witch Time's handler answers.
 * MPJ_GFX_SDK_SELFTEST=1: instead, run nvn_sdk.c's self-test (texture storage rules answered by the SDK's own code, the
 * texture path against the builder path over a sweep) and exit with the number of failures (Witch Time: WT_SDK_SELFTEST). */
int nvn_sdk_selftest(Ctx *c);           /* wt/nvn_sdk.c */
static ImportFn real_bootstrap;
static void first_bootstrap(Ctx *c) {
    static volatile LONG done;
    if (!InterlockedCompareExchange(&done, 1, 0)) {
        Ctx saved = *c;
        int ok = mpj_gfx_sdk_located();
        const char *st = getenv("MPJ_GFX_SDK_SELFTEST");
        if (st && *st == '1') {
            printf("nvn_sdk self-test (MPJ_GFX_SDK_SELFTEST), SDK located: %s\n", ok ? "yes" : "NO");
            int bad = ok ? nvn_sdk_selftest(c) : 1;
            printf("nvn_sdk self-test: %d failed\n", bad);
            mpj_log("graphics: nvn_sdk self-test: %d failed", bad);
            ExitProcess((UINT)bad);
        }
        *c = saved;
    }
    real_bootstrap(c);
}

/* M9: hle_movie.c (system layer) writes decoded movie frames into the game's NVN texture through this */
int mpj_gfx_texture_from_nv12(uint64_t guest_tex, const uint8_t *nv12, int w, int h, int *tw, int *th, int *tf);   /* wt/nvn_gl.c [mpj] */
__declspec(dllexport) int mpjgfx_texture_from_nv12(uint64_t guest_tex, const uint8_t *nv12, int w, int h, int *tw, int *th, int *tf) {
    return mpj_gfx_texture_from_nv12(guest_tex, nv12, w, h, tw, th, tf);
}

__declspec(dllexport) int mpjgfx_init(void) {
    setvbuf(stdout, NULL, _IONBF, 0);   /* as Witch Time's boot.c: nothing the graphics layer prints is lost at a stop */
    MpjImage *sdk = mpj_image("sdk");
    mpj_gfx_sdk_base = sdk ? sdk->base : 0;
    register_nvn_imports();
    register_display_imports();
    real_bootstrap = mpj_hle_find("nvnBootstrapLoader");
    mpj_hle_register("nvnBootstrapLoader", first_bootstrap);
    { extern volatile LONG g_guest_frozen; mpj_set_hold_flag(&g_guest_frozen); }      /* [mpj] M10 A1: the PC menu holds the game */
    mpj_log("graphics: NVN and nn::vi handlers registered (sdk at 0x%llx)", (unsigned long long)mpj_gfx_sdk_base);

    /* Witch Time's boot order: options, then the window and the render thread (display_init -> nvn_gl_start). Its
     * relative paths stay inside the work folder: graphics.ini in <work>\config (WT_GRAPHICS_CONFIG), the caches
     * ("../cache/...") in <work>\cache, because the current folder becomes <work>\gfx. */
    char dir[MAX_PATH], ini[MAX_PATH];
    snprintf(dir, sizeof dir, "%s\\config", mpj_work_dir); CreateDirectoryA(dir, NULL);
    snprintf(ini, sizeof ini, "%s\\config\\graphics.ini", mpj_work_dir);
    if (!getenv("WT_GRAPHICS_CONFIG")) SetEnvironmentVariableA("WT_GRAPHICS_CONFIG", ini), _putenv_s("WT_GRAPHICS_CONFIG", ini);
    snprintf(dir, sizeof dir, "%s\\gfx", mpj_work_dir); CreateDirectoryA(dir, NULL);
    if (!SetCurrentDirectoryA(dir)) { mpj_log("graphics: cannot enter %s", dir); return -1; }
    gfx_options();
    void display_init(void);                 /* wt/display.c: window thread, then nvn_gl_start (render thread, Vulkan) */
    display_init();
    mpj_log("graphics: window and render thread started (current folder %s)", dir);
    return 0;
}

/* nvn_sdk_addrs.h: offsets in our sdk, 0 = not located yet (filled by nvn_sdk_mpj.c) */
unsigned long long mpj_sdka[15];
