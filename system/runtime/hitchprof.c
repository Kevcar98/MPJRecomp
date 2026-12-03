/* M11 performance pass: hitch profiler (MPJ_HITCHPROF=1, with MPJ_HITCHLOG=<ms>). TEST ONLY.
 *
 * A host thread samples every guest thread every 2 ms: the guest function it entered last (ctx.fn), the host import it
 * is inside (ctx.in_import) and whether it waits in the kernel (k.state). The samples of the current frame are counted
 * per (thread, function, import, waiting); at each frame (mpj_frame_tick) they are dropped, unless the frame was a hitch
 * (longer than MPJ_HITCHLOG ms): then run/hitch_prof.log gets, per thread that was busy, where its samples were.
 * Sampling reads other threads' contexts without stopping them: a value may be a moment old, which is fine for counts. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

void mpj_thread_each(void (*fn)(MpjThread *t, void *arg), void *arg);     /* threads.c */

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

typedef struct { uint32_t thread; int wait; uint64_t fn; const char *imp; uint32_t n; } Slot;
#define SLOTS 4096
static Slot g_win[SLOTS];
static int g_used;
static uint32_t g_samples;
static SRWLOCK g_lock = SRWLOCK_INIT;
static int g_on = -1;

static void add(uint32_t th, int wait, uint64_t fn, const char *imp) {
    uint64_t h = (fn * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)th << 20) ^ (uint64_t)(uintptr_t)imp ^ (uint64_t)wait;
    for (uint32_t k = 0; k < SLOTS; k++) {
        Slot *s = &g_win[(h + k) & (SLOTS - 1)];
        if (!s->n) {
            if (g_used >= SLOTS * 3 / 4) return;       /* full: drop (a frame this busy is reported anyway) */
            *s = (Slot){th, wait, fn, imp, 1};
            g_used++;
            return;
        }
        if (s->thread == th && s->wait == wait && s->fn == fn && s->imp == imp) { s->n++; return; }
    }
}

static void sample_one(MpjThread *t, void *arg) {
    (void)arg;
    if (!t->started || t->exited) return;
    add(t->handle, t->k.state != 0, t->ctx.fn, t->ctx.in_import);
}

static DWORD WINAPI sampler(void *arg) {
    (void)arg;
    HANDLE tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!tm) tm = CreateWaitableTimerW(NULL, FALSE, NULL);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
        LARGE_INTEGER due; due.QuadPart = -20000;      /* 2 ms */
        SetWaitableTimer(tm, &due, 0, NULL, NULL, FALSE);
        WaitForSingleObject(tm, INFINITE);
        AcquireSRWLockExclusive(&g_lock);
        mpj_thread_each(sample_one, NULL);
        g_samples++;
        ReleaseSRWLockExclusive(&g_lock);
    }
    return 0;
}

static int cmp_slot(const void *a, const void *b) {
    const Slot *x = a, *y = b;
    if (x->thread != y->thread) return x->thread < y->thread ? -1 : 1;
    return x->n > y->n ? -1 : x->n < y->n;
}

/* threads.c, at every game frame: ms = the time since the previous frame, limit = MPJ_HITCHLOG */
void mpj_hitchprof_frame(long long frame, double ms, double limit, const char *mods) {
    if (g_on < 0) {
        g_on = getenv("MPJ_HITCHPROF") && atoi(getenv("MPJ_HITCHPROF"));
        if (g_on) {
            CloseHandle(CreateThread(NULL, 0, sampler, NULL, 0, NULL));
            mpj_log("hitch profiler: on (MPJ_HITCHPROF): every guest thread sampled every 2 ms, hitches -> run/hitch_prof.log");
        }
    }
    if (!g_on) return;
    static Slot copy[SLOTS];
    int n = 0;
    uint32_t samples;
    AcquireSRWLockExclusive(&g_lock);
    if (ms > limit)
        for (int i = 0; i < SLOTS; i++) if (g_win[i].n) copy[n++] = g_win[i];
    samples = g_samples;
    memset(g_win, 0, sizeof g_win);
    g_used = 0; g_samples = 0;
    ReleaseSRWLockExclusive(&g_lock);
    if (ms <= limit || !n) return;

    qsort(copy, (size_t)n, sizeof *copy, cmp_slot);
    mpj_log_to("hitch_prof.log", "=== %.2f s  frame %lld  %.1f ms  %u samples  [%s]", mpj_uptime(), frame, ms, samples, mods);
    for (int i = 0; i < n;) {
        int j = i;
        uint32_t tot = 0, busy = 0;
        while (j < n && copy[j].thread == copy[i].thread) { tot += copy[j].n; if (!copy[j].wait || copy[j].imp) busy += copy[j].n; j++; }
        if (busy * 10 >= tot && busy >= 3) {           /* a thread that was busy for at least a tenth of the frame */
            mpj_log_to("hitch_prof.log", "  thread 0x%x: %u of %u samples busy", copy[i].thread, busy, tot);
            int shown = 0;
            for (int k = i; k < j && shown < 6; k++) {
                if (copy[k].wait && !copy[k].imp) continue;
                uint64_t off = 0;
                const char *name = copy[k].fn ? mpj_symbolize(copy[k].fn, &off) : NULL;
                mpj_log_to("hitch_prof.log", "    %5u  %s%s%s%s  %s+0x%llx", copy[k].n, copy[k].imp ? "in " : "",
                           copy[k].imp ? copy[k].imp : "game code", copy[k].wait ? " (waiting)" : "", "",
                           name ? name : "?", (unsigned long long)off);
                shown++;
            }
        }
        i = j;
    }
}
