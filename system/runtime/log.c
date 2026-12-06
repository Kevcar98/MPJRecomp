/* SPDX-License-Identifier: GPL-3.0-or-later
 * Logging and fatal reports. Logs go to <work>/run/. */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

const char *mpj_work_dir;
const char *mpj_dump_dir;
static char run_dir[MAX_PATH];
static FILE *main_log;
static CRITICAL_SECTION log_lock;

void mpj_log_open(const char *work_dir) {
    InitializeCriticalSection(&log_lock);
    mpj_work_dir = work_dir;
    snprintf(run_dir, sizeof run_dir, "%s\\run", work_dir);
    CreateDirectoryA(run_dir, NULL);
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\mpj.log", run_dir);
    main_log = fopen(p, "w");
}

static void vlog(FILE *f, int to_stderr, const char *fmt, va_list ap) {
    char buf[2048];
    vsnprintf(buf, sizeof buf, fmt, ap);
    EnterCriticalSection(&log_lock);
    if (f) { fputs(buf, f); fputc('\n', f); fflush(f); }
    if (to_stderr) { fputs(buf, stderr); fputc('\n', stderr); }
    LeaveCriticalSection(&log_lock);
}

/* seconds since the process was created (boot timing: a first start after the PC is switched on reads everything from disk) */
double mpj_uptime(void) {
    FILETIME c, e, k, u, now;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a, b; a.LowPart = c.dwLowDateTime; a.HighPart = c.dwHighDateTime; b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    return (double)(b.QuadPart - a.QuadPart) / 1e7;
}

void mpj_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vlog(main_log, 1, fmt, ap); va_end(ap);
}

typedef struct { char name[64]; FILE *f; } NamedLog;
static NamedLog logs[32];

void mpj_log_to(const char *file, const char *fmt, ...) {
    FILE *f = NULL;
    EnterCriticalSection(&log_lock);
    for (int i = 0; i < 32; i++) {
        if (logs[i].f && !strcmp(logs[i].name, file)) { f = logs[i].f; break; }
        if (!logs[i].f) {
            char p[MAX_PATH];
            snprintf(p, sizeof p, "%s\\%s", run_dir, file);
            logs[i].f = fopen(p, "w");
            snprintf(logs[i].name, sizeof logs[i].name, "%s", file);
            f = logs[i].f;
            break;
        }
    }
    LeaveCriticalSection(&log_lock);
    va_list ap; va_start(ap, fmt); vlog(f, 0, fmt, ap); va_end(ap);
}

static void where(char *out, size_t n, uint64_t addr) {
    MpjModule *m = mpj_module_at(addr);
    uint64_t off;
    const char *sym = m ? mpj_symbolize(addr, &off) : NULL;
    if (m && sym) snprintf(out, n, "%s+0x%llx (%s+0x%llx)", m->im->name, (unsigned long long)(addr - m->im->base), sym,
                           (unsigned long long)off);
    else if (m) snprintf(out, n, "%s+0x%llx", m->im->name, (unsigned long long)(addr - m->im->base));
    else snprintf(out, n, "0x%llx", (unsigned long long)addr);
}

/* Guest call chain from the frame-pointer chain: [x29] = caller's x29, [x29 + 8] = return address. */
static void guest_backtrace(Ctx *c) {
    uint64_t fp = c->x[29];
    char w[512];
    for (int i = 0; i < 24 && fp; i++) {
        if (!mpj_mem_find(fp) || (fp & 7)) break;
        uint64_t next = ((uint64_t *)(uintptr_t)fp)[0], lr = ((uint64_t *)(uintptr_t)fp)[1];
        if (!lr) break;
        where(w, sizeof w, lr);
        mpj_log("  frame %2d: return to %s", i, w);
        if (next <= fp) break;
        fp = next;
    }
}

void mpj_log_backtrace(Ctx *c) { guest_backtrace(c); }   /* the guest call chain of c, to mpj.log (diagnostics) */

/* a fatal stop reports every guest thread: where it is and what it waits for (2026-11-20: which thread the game's save
 * manager uses, and whether it waits) */
void mpj_thread_each(void (*fn)(MpjThread *t, void *arg), void *arg);     /* threads.c */
static void report_thread(MpjThread *t, void *arg) {
    const Ctx *c = &t->ctx;
    char fn[512], lr[512];
    (void)arg;
    where(fn, sizeof fn, c->fn);
    where(lr, sizeof lr, c->x[30]);
    mpj_log("thread 0x%x prio %d%s: wait state %d (tag 0x%x, addr 0x%llx); last entered %s; x30 %s%s%s", t->handle, t->priority,
            t == mpj_thread_current() ? " (THIS ONE)" : t->exited ? " (exited)" : "", t->k.state, t->k.tag, (unsigned long long)t->k.addr,
            fn, lr, c->in_import ? "; in import " : "", c->in_import ? c->in_import : "");
    if (t->k.state == 4 && !t->exited)                  /* waits on handles: which, and who made them */
        for (int i = 0; i < t->k.nh && i < 64; i++) { char d[160]; mpj_k_describe_handle(t->k.handles[i], d, sizeof d); mpj_log("    handle %d: %s", i, d); }
    if (t != mpj_thread_current() && !t->exited) {
        uint64_t fp = c->x[29];
        char w[512];
        for (int i = 0; i < 8 && fp; i++) {
            if (!mpj_mem_find(fp) || (fp & 7)) break;
            uint64_t next = ((uint64_t *)(uintptr_t)fp)[0], ra = ((uint64_t *)(uintptr_t)fp)[1];
            if (!ra) break;
            where(w, sizeof w, ra);
            mpj_log("    frame %d: %s", i, w);
            if (next <= fp) break;
            fp = next;
        }
    }
}

/* Every guest thread's kernel wait and guest position, without stopping (the graphics layer's freeze watchdog calls it). */
void mpj_report_threads(const char *why) {
    mpj_log("--- every guest thread (%s; registers as of its last switch into the host; wait state 1 mutex, 2 condition variable, 3 address, 4 handles, 5 sleep)", why);
    mpj_thread_each(report_thread, NULL);
    mpj_log("--- end of the thread report");
    if (strstr(why, "freeze")) mpj_modreport_end("freeze");     /* M11 module report: the graphics freeze watchdog */
}

/* The window was closed and the graphics layer shuts Vulkan down (writing the pipeline cache) while the game's threads
 * still run for a moment: a stop of the game in that time (svcBreak when its rendering is gone) is not a crash. */
static volatile LONG g_exiting;
void mpj_exit_begin(void) { InterlockedExchange(&g_exiting, 1); }

_Noreturn void mpj_fatal(Ctx *c, const char *fmt, ...) {
    char msg[2048];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    if (g_exiting) {
        mpj_log("exit: the game stopped after the window was closed (%s): part of the exit, not a crash", msg);
        mpj_modreport_end("process end");
        fflush(NULL);
        ExitProcess(0);
    }
    mpj_log("FATAL: %s", msg);
    if (c) {
        char fn[512], lr[512];
        where(fn, sizeof fn, c->fn);
        where(lr, sizeof lr, c->x[30]);
        mpj_log("  last entered function: %s   x30 (return address): %s   sp: 0x%llx", fn, lr,
                (unsigned long long)c->x[31]);
        if (c->in_import) mpj_log("  inside host import: %s", c->in_import);
        guest_backtrace(c);
        mpj_log("--- every guest thread (registers as of its last switch into the host; a thread that runs now is approximate)");
        mpj_thread_each(report_thread, NULL);
        for (int i = 0; i < 31; i += 4)
            mpj_log("  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx", i, (unsigned long long)c->x[i],
                    i + 1, (unsigned long long)c->x[i + 1], i + 2, (unsigned long long)c->x[i + 2],
                    i + 3, (unsigned long long)(i + 3 < 32 ? c->x[i + 3] : 0));
    }
    {   /* diagnostic: MPJ_PEEK=<hex addr>[,<hex addr>...] - the 8-byte values there (pointers, no data dump), named when
         * they are host functions handed to the game (NVN functions from nvnDeviceGetProcAddress and the like) */
        const char *pk = getenv("MPJ_PEEK");
        while (pk && *pk) {
            char *end;
            unsigned long long a = strtoull(pk, &end, 16);
            if (end == pk) break;
            const MpjRegion *r = mpj_mem_find(a);
            if (r || a >= 0x7100000000ull) {
                uint64_t v;
                memcpy(&v, (const void *)(uintptr_t)a, 8);
                const char *nm = NULL;
                if (v >= MPJ_HOSTFN_BASE && v < MPJ_HOSTFN_BASE + (uint64_t)MPJ_HOSTFN_MAX * 16) nm = mpj_hostfn_info((int)((v - MPJ_HOSTFN_BASE) / 16), NULL);
                char w[512];
                where(w, sizeof w, v);
                mpj_log("  peek 0x%llx = 0x%llx  %s%s", a, (unsigned long long)v, nm ? "host function " : "", nm ? nm : w);
            }
            pk = *end == ',' ? end + 1 : end;
        }
    }
    mpj_modreport_end("FATAL");                       /* M11 module report: the open modules ended here */
    fflush(NULL);
    ExitProcess(1);
}

uint64_t mpj_ticks(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (uint64_t)((unsigned __int128)now.QuadPart * 19200000u / (uint64_t)freq.QuadPart);
}
