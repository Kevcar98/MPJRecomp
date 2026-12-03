/* SPDX-License-Identifier: GPL-3.0-or-later
 * Guest threads: one host thread each, with its own Ctx, guest stack and TLS region.
 * Lifted code recurses on the host stack, so host threads get a large reservation. */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

#define HOST_STACK (512u << 20)          /* reserved, committed on demand */
#define TLS_SIZE 0x200
#define TLS_SLOTS 4096

static _Thread_local MpjThread *current;
static MpjThread *threads;
static SRWLOCK lock = SRWLOCK_INIT;
static uint64_t stack_next = MPJ_STACK_BASE;
static int tls_next;
static int tls_mapped;

MpjThread *mpj_thread_current(void) { return current; }
/* every guest thread, for reports (log.c: the thread report of a fatal stop) */
/* game frames queued for the window, counted by the graphics layer (nvnQueuePresentTexture), read by scripted input */
static volatile LONG64 g_frame_count;
void mpj_frame_tick(void) {
    LONG64 n = InterlockedIncrement64(&g_frame_count);
    /* M11 performance pass: MPJ_HITCHLOG=<ms> - every gap between two frames longer than that, to run/hitches.log, with
     * the nn::ro modules open at that moment (modreport.c). One clock read per frame. */
    static double limit = -1; static LARGE_INTEGER last, freq;
    if (limit < 0) { const char *e = getenv("MPJ_HITCHLOG"); limit = e ? atof(e) : 0; QueryPerformanceFrequency(&freq); }
    if (limit <= 0) return;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (last.QuadPart) {
        double ms = (double)(now.QuadPart - last.QuadPart) * 1000.0 / (double)freq.QuadPart;
        char mods[256] = "";
        if (ms > limit) {
            mpj_modreport_open(mods, sizeof mods);
            mpj_log_to("hitches.log", "%.2f s  frame %lld  %.1f ms  [%s]", mpj_uptime(), (long long)n, ms, mods);
        }
        mpj_hitchprof_frame((long long)n, ms, limit, mods);       /* hitchprof.c: MPJ_HITCHPROF=1 */
    }
    last = now;
}
int64_t mpj_frame_count(void) { return InterlockedCompareExchange64(&g_frame_count, 0, 0); }

void mpj_thread_each(void (*fn)(MpjThread *t, void *arg), void *arg) {
    AcquireSRWLockShared(&lock);
    for (MpjThread *t = threads; t; t = t->next) fn(t, arg);
    ReleaseSRWLockShared(&lock);
}

void mpj_k_thread_exited(MpjThread *t);                    /* kernel.c */
uint32_t mpj_handle_new(int type, void *obj);
void *mpj_handle_get(uint32_t h, int type);

/* The stack region (svcGetInfo 14/15) is reserved once: thread stacks and svcMapMemory aliases commit pages inside it
 * (Windows can only start reservations on 64 KiB boundaries; Horizon maps stacks page by page). */
static INIT_ONCE stack_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK stack_reserve(PINIT_ONCE o, PVOID p, PVOID *x) {
    (void)o; (void)p; (void)x;
    return mpj_mem_reserve(MPJ_STACK_BASE, MPJ_STACK_SIZE, "stack region") == 0;
}

int mpj_stack_region_ready(void) { return InitOnceExecuteOnce(&stack_once, stack_reserve, NULL, NULL) ? 1 : 0; }

uint64_t mpj_guest_stack(uint64_t size) {
    size = (size + 0xFFFF) & ~0xFFFFull;
    if (!mpj_stack_region_ready()) return 0;
    AcquireSRWLockExclusive(&lock);
    uint64_t base = stack_next + 0x10000;                /* leave an unmapped guard gap below each stack */
    stack_next = base + size;
    ReleaseSRWLockExclusive(&lock);
    if (mpj_mem_map_as(base, size, 0x0B, 3, "stack")) return 0;      /* MemoryState Stack */
    return base + size;
}

uint64_t mpj_tls_alloc(void) {
    AcquireSRWLockExclusive(&lock);
    if (!tls_mapped) {
        if (mpj_mem_map(MPJ_TLS_BASE, (uint64_t)TLS_SIZE * TLS_SLOTS, "tls")) { ReleaseSRWLockExclusive(&lock); return 0; }
        tls_mapped = 1;
    }
    uint64_t a = tls_next < TLS_SLOTS ? MPJ_TLS_BASE + (uint64_t)TLS_SIZE * tls_next++ : 0;
    ReleaseSRWLockExclusive(&lock);
    return a;
}

MpjThread *mpj_thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int priority, int core) {
    MpjThread *t = calloc(1, sizeof *t);
    t->entry = entry; t->arg = arg; t->stack_top = stack_top; t->priority = priority; t->core = core;
    t->ctx.tpidrro = mpj_tls_alloc();
    if (!t->ctx.tpidrro) { free(t); return NULL; }
    t->handle = mpj_handle_new(MPJ_H_THREAD, t);
    AcquireSRWLockExclusive(&lock);
    t->next = threads;
    threads = t;
    ReleaseSRWLockExclusive(&lock);
    return t;
}

MpjThread *mpj_thread_by_handle(uint32_t handle) {
    if (handle == 0xFFFF8000u) return current;
    return mpj_handle_get(handle, MPJ_H_THREAD);
}

MpjThread *mpj_thread_adopt(int priority) {
    MpjThread *t = mpj_thread_new(0, 0, 0, priority, 0);
    if (!t) return NULL;
    current = t;
    t->host_tid = GetCurrentThreadId();
    t->started = 1;
    mpj_core_acquire();
    return t;
}

static DWORD WINAPI host_entry(LPVOID p) {
    MpjThread *t = p;
    current = t;
    Ctx *c = &t->ctx;
    c->x[0] = t->arg;
    c->x[31] = t->stack_top;
    c->x[30] = 0;
    mpj_log("thread 0x%x: start at 0x%llx (arg 0x%llx, stack 0x%llx, priority %d)", t->handle,
            (unsigned long long)t->entry, (unsigned long long)t->arg, (unsigned long long)t->stack_top, t->priority);
    mpj_core_acquire();                                  /* core.c: run only while holding its core */
    call_indirect(c, t->entry);
    mpj_core_release();
    mpj_log("thread 0x%x: returned from its entry function", t->handle);
    mpj_k_thread_exited(t);
    return 0;
}

int mpj_thread_start(MpjThread *t) {
    DWORD tid;
    t->host_thread = CreateThread(NULL, HOST_STACK, host_entry, t, STACK_SIZE_PARAM_IS_A_RESERVATION, &tid);
    if (!t->host_thread) return -1;
    t->host_tid = tid;
    t->started = 1;
    return 0;
}

_Noreturn void mpj_thread_exit(void) {
    if (current) {
        mpj_log("thread 0x%x: svcExitThread", current->handle);
        mpj_k_thread_exited(current);
    }
    mpj_core_release();
    ExitThread(0);
}
