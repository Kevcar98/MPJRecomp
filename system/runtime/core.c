/* SPDX-License-Identifier: GPL-3.0-or-later
 * Core exclusivity (NOTES 2026-11-23, owner OK): as on the console, at most one guest thread runs on each of the three
 * cores at a time. The game keeps per-core data without locks because two threads of one core never run at the same
 * moment (its particle workers: two per core sharing one buffer; in parallel they scrambled it -> the minigame crash).
 *
 * A guest thread holds its core's token while it runs guest code. It gives it up when it blocks or yields (kernel
 * park(), svcSleepThread yields) and takes it again before it returns to guest code. Waiting threads get the core by
 * guest priority (lower number first), then in arrival order, like Horizon's run queue. Lifted code cannot be
 * interrupted, so preemption happens at safe points: when a thread of strictly higher priority waits, the owner gives
 * way at its next svc or host call (mpj_core_safepoint) and takes the core back ahead of its own priority level. If
 * that does not happen within 2 ms, the urgent thread runs beside the owner without the token (no hang).
 * Threads of equal or lower priority wait until the owner blocks or yields. A watchdog logs a core held for more
 * than 2 s while others wait (a spin-wait between threads of one core would hang there).
 * MPJ_CORE_EXCL=0 turns it off (every thread runs freely, the old behaviour). */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "mpjrt.h"

#define NCORES 3

typedef struct Waiter {
    MpjThread *t;
    int prio;
    uint64_t seq;
    HANDLE ev;
    struct Waiter *next;
} Waiter;

typedef struct {
    MpjThread *owner;
    LARGE_INTEGER since;           /* when the owner took it */
    Waiter *waiters;               /* unsorted; the best is chosen on release */
    int reported;
    volatile LONG preempt;         /* a higher-priority thread waits: the owner gives way at its next safe point */
} Core;

static Core cores[NCORES];
static CRITICAL_SECTION cs;
static int enabled = -1;           /* -1: not decided yet */
static uint64_t seq;
static LARGE_INTEGER freq;
static volatile LONG g_preempts, g_beside;      /* counted: owner gave way at a safe point / urgent thread ran beside */

static _Thread_local int held = -1;      /* the core this host thread holds, -1 none */
static _Thread_local int preempting;     /* runs on its core beside a lower-priority owner, without the token */
static _Thread_local HANDLE my_ev;

static DWORD WINAPI watchdog(void *p) {
    (void)p;
    for (;;) {
        Sleep(1000);
        { static int tick; if (++tick % 60 == 0) mpj_log("cores: %ld give-ways at safe points, %ld urgent threads ran beside the owner (last 60 s)", (long)InterlockedExchange(&g_preempts, 0), (long)InterlockedExchange(&g_beside, 0)); }
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        EnterCriticalSection(&cs);
        for (int i = 0; i < NCORES; i++) {
            Core *k = &cores[i];
            if (!k->owner || !k->waiters) { k->reported = 0; continue; }
            double s = (double)(now.QuadPart - k->since.QuadPart) / (double)freq.QuadPart;
            if (s > 2.0 && !k->reported) {
                int n = 0; char wl[300]; int p = 0; wl[0] = 0;
                for (Waiter *w = k->waiters; w; w = w->next) { n++; if (p < 280) p += snprintf(wl + p, sizeof wl - p, " 0x%x/p%d", w->t->handle, w->prio); }
                mpj_log("core %d waiters:%s", i, wl);
                uint64_t off = 0; const char *fn = mpj_symbolize(k->owner->ctx.fn, &off);
                mpj_log("core %d: thread 0x%x has held it for %.1f s while %d thread(s) wait (last entered %s+0x%llx)", i,
                        k->owner->handle, s, n, fn ? fn : "?", (unsigned long long)off);
                k->reported = 1;
                static int full;
                if (!full++) { LeaveCriticalSection(&cs); void mpj_report_threads(const char *); mpj_report_threads("core held"); EnterCriticalSection(&cs); }
            }
        }
        LeaveCriticalSection(&cs);
    }
    return 0;
}

static int on(void) { return enabled; }              /* mpj_core_init runs at boot, before any guest thread */

void mpj_core_init(void) {
    const char *e = getenv("MPJ_CORE_EXCL");
    enabled = !(e && e[0] == '0');
    InitializeCriticalSection(&cs);
    QueryPerformanceFrequency(&freq);
    if (enabled) {
        CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
        mpj_log("cores: at most one guest thread runs per core (%d cores); MPJ_CORE_EXCL=0 turns this off", NCORES);
    } else mpj_log("cores: exclusivity OFF (MPJ_CORE_EXCL=0)");
}

/* [mpj] TEST ONLY (M11 performance pass): MPJ_CORETIME=1 - every wait for a core longer than 20 ms, to
 * run/coretime.log: the waiting thread, the core, the thread that held it when the wait began and where that one was */
static int coretime_on(void) { static int v = -1; if (v < 0) v = getenv("MPJ_CORETIME") && atoi(getenv("MPJ_CORETIME")); return v; }
static void coretime_report(MpjThread *t, int core, MpjThread *was, LARGE_INTEGER w0) {
    LARGE_INTEGER w1, f; QueryPerformanceCounter(&w1); QueryPerformanceFrequency(&f);
    double ms = (double)(w1.QuadPart - w0.QuadPart) * 1000.0 / (double)f.QuadPart;
    if (ms <= 20.0) return;
    uint64_t off = 0; const char *fn = was ? mpj_symbolize(was->ctx.fn, &off) : NULL;
    mpj_log_to("coretime.log", "%.2f s  thread 0x%x (prio %d, in %s) waited %.1f ms for core %d; held by 0x%x (prio %d) last in %s+0x%llx%s%s",
               mpj_uptime(), t->handle, t->priority, t->ctx.in_import ? t->ctx.in_import : "game code", ms, core,
               was ? was->handle : 0, was ? was->priority : -1, fn ? fn : "?", (unsigned long long)off,
               was && was->ctx.in_import ? " import " : "", was && was->ctx.in_import ? was->ctx.in_import : "");
}

static int core_of(MpjThread *t) { return t->core >= 0 && t->core < NCORES ? t->core : 0; }

static Waiter **best_waiter(Core *k) {
    Waiter **best = NULL;
    for (Waiter **p = &k->waiters; *p; p = &(*p)->next)
        if (!best || (*p)->prio < (*best)->prio || ((*p)->prio == (*best)->prio && (*p)->seq < (*best)->seq)) best = p;
    return best;
}

/* Take this thread's core (waits for it). front: go before the threads of the same priority (a preempted thread, as
 * on Horizon, where it keeps its place at the head of its priority). */
static void acquire(int front) {
    if (on() <= 0 || held >= 0) return;
    MpjThread *t = mpj_thread_current();
    if (!t) return;
    int i = core_of(t);
    Core *k = &cores[i];
    EnterCriticalSection(&cs);
    if (!k->owner && !k->waiters) {
        k->owner = t; QueryPerformanceCounter(&k->since); held = i;
        LeaveCriticalSection(&cs);
        return;
    }
    if (!my_ev) my_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    Waiter w = {t, t->priority, front ? 0 : ++seq, my_ev, k->waiters};
    k->waiters = &w;
    int urgent = k->owner && t->priority < k->owner->priority;
    if (urgent) k->preempt = 1;                  /* the owner gives way at its next safe point (mpj_core_safepoint) */
    MpjThread *was = k->owner;
    LeaveCriticalSection(&cs);
    if (!urgent) {
        LARGE_INTEGER w0; if (coretime_on()) QueryPerformanceCounter(&w0);
        WaitForSingleObject(my_ev, INFINITE); held = i;
        if (coretime_on()) coretime_report(t, i, was, w0);
        return;
    }
    /* Horizon would preempt the lower-priority owner at once. Here it gives way at its next svc or host call; if it
     * does not within 2 ms (a long stretch of pure game code), the urgent thread runs beside it without the token. */
    if (WaitForSingleObject(my_ev, 2) == WAIT_OBJECT_0) { held = i; return; }
    EnterCriticalSection(&cs);
    if (k->owner == t) {                         /* given to us just now */
        LeaveCriticalSection(&cs);
        WaitForSingleObject(my_ev, INFINITE);
        held = i;
        return;
    }
    for (Waiter **p = &k->waiters; *p; p = &(*p)->next) if (*p == &w) { *p = w.next; break; }
    { Waiter **b = best_waiter(k); k->preempt = b && k->owner && (*b)->prio < k->owner->priority; }
    InterlockedIncrement(&g_beside);
    LeaveCriticalSection(&cs);
    held = i; preempting = 1;
}

void mpj_core_acquire(void) { acquire(0); }

/* Give the core to the best waiting thread (or free it). */
void mpj_core_release(void) {
    if (on() <= 0 || held < 0) return;
    if (preempting) { preempting = 0; held = -1; return; }
    Core *k = &cores[held];
    held = -1;
    EnterCriticalSection(&cs);
    Waiter **best = best_waiter(k);
    if (best) {
        Waiter *w = *best;
        *best = w->next;
        k->owner = w->t; QueryPerformanceCounter(&k->since); k->reported = 0;
        Waiter **b = best_waiter(k);
        k->preempt = b && (*b)->prio < w->prio;
        SetEvent(w->ev);
    } else { k->owner = NULL; k->preempt = 0; }
    LeaveCriticalSection(&cs);
}

/* M10 A1: the game held (the PC menu is open, graphics/wt/pcmenu.c sets the flag): every guest thread stops at its next
 * safe point, without its core, until the flag is cleared (the console suspends an application the same way). */
static volatile LONG *hold_flag;
void mpj_set_hold_flag(volatile long *f) { hold_flag = (volatile LONG *)f; }
static void hold_here(void) {
    if (!mpj_thread_current()) return;                       /* host threads run on */
    int had = held >= 0 && !preempting;
    if (had) mpj_core_release();
    while (*hold_flag) Sleep(10);
    if (had) mpj_core_acquire();
}

/* Safe point (every svc and every call from game code into host code): if a thread of higher priority waits for this
 * core, give it the core and take it back afterwards, ahead of the threads of our own priority. */
void mpj_core_safepoint(void) {
    if (hold_flag && *hold_flag) hold_here();
    if (held < 0 || preempting || !cores[held].preempt) return;
    Core *k = &cores[held];
    MpjThread *t = mpj_thread_current();
    EnterCriticalSection(&cs);
    Waiter **b = best_waiter(k);
    int give = b && t && (*b)->prio < t->priority;
    if (!give) k->preempt = 0;
    LeaveCriticalSection(&cs);
    if (!give) return;
    InterlockedIncrement(&g_preempts);
    mpj_core_release();
    acquire(1);
}

/* A yield: let a waiting thread of this core run first, then queue up again. */
void mpj_core_yield(void) {
    if (on() <= 0 || held < 0 || preempting) { SwitchToThread(); return; }
    Core *k = &cores[held];
    EnterCriticalSection(&cs);
    int others = k->waiters != NULL;
    LeaveCriticalSection(&cs);
    if (!others) { SwitchToThread(); return; }
    mpj_core_release();
    mpj_core_acquire();
}

/* The core this thread holds, -1 none (for reports). */
int mpj_core_held(void) { return held; }
