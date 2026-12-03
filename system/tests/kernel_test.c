/* SPDX-License-Identifier: GPL-3.0-or-later
 * Unit test of the kernel layer (system/runtime/kernel.c, svc.c MapMemory): host threads made guest threads call
 * guest_svc directly, with user-side code written the way Horizon's libraries use these SVCs. No game files.
 * Run: <build>\mpj_kernel_test.exe  (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

void mpj_k_thread_exited(MpjThread *t);

static volatile LONG failures, checks;
#define CHECK(cond, what) do { InterlockedIncrement(&checks); if (!(cond)) { InterlockedIncrement(&failures); \
    printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

#define R_TIMED_OUT 0xEA01u
#define R_CANCELLED 0xEC01u
#define R_INVALID_STATE 0xFA01u
#define R_INVALID_HANDLE 0xE401u
#define W 0x40000000u

static uint64_t svc(uint32_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *out1, uint64_t *out2) {
    Ctx *c = &mpj_thread_current()->ctx;
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3;
    guest_svc(c, n);
    if (out1) *out1 = c->x[1];
    if (out2) *out2 = c->x[2];
    return (uint32_t)c->x[0];
}
static uint32_t me(void) { return mpj_thread_current()->handle; }
static double now_ms(void) { LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }

/* ---- user-side mutex / condition variable as Horizon's libraries implement them */
static void mlock(volatile uint32_t *m) {
    uint32_t self = me();
    for (;;) {
        uint32_t cur = *m;
        if (cur == 0) { if (InterlockedCompareExchange((volatile LONG *)m, (LONG)self, 0) == 0) return; continue; }
        if ((cur & ~W) == self) return;                       /* handed over by the kernel */
        if (!(cur & W) && InterlockedCompareExchange((volatile LONG *)m, (LONG)(cur | W), (LONG)cur) != (LONG)cur) continue;
        svc(0x1A, cur & ~W, (uint64_t)(uintptr_t)m, self, 0, NULL, NULL);
    }
}
static void munlock(volatile uint32_t *m) {
    uint32_t self = me();
    for (;;) {
        uint32_t cur = *m;
        if (cur & W) { svc(0x1B, (uint64_t)(uintptr_t)m, 0, 0, 0, NULL, NULL); return; }
        if (InterlockedCompareExchange((volatile LONG *)m, 0, (LONG)self) == (LONG)self) return;
    }
}
static uint32_t cwait(volatile uint32_t *cv, volatile uint32_t *m, int64_t ns) {
    uint32_t r = (uint32_t)svc(0x1C, (uint64_t)(uintptr_t)m, (uint64_t)(uintptr_t)cv, me(), (uint64_t)ns, NULL, NULL);
    if (r == R_TIMED_OUT) mlock(m);
    return r;
}
static void csignal(volatile uint32_t *cv, int n) { svc(0x1D, (uint64_t)(uintptr_t)cv, (uint64_t)(int64_t)n, 0, 0, NULL, NULL); }

/* ---- guest-thread helper */
typedef struct { void (*fn)(void *); void *arg; int prio; MpjThread *t; HANDLE ready; } Spawn;
static DWORD WINAPI spawn_main(LPVOID p) {
    Spawn *s = p;
    s->t = mpj_thread_adopt(s->prio);
    SetEvent(s->ready);
    s->fn(s->arg);
    mpj_k_thread_exited(s->t);
    return 0;
}
static HANDLE spawn(Spawn *s, void (*fn)(void *), void *arg, int prio) {
    s->fn = fn; s->arg = arg; s->prio = prio; s->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE h = CreateThread(NULL, 0, spawn_main, s, 0, NULL);
    WaitForSingleObject(s->ready, INFINITE);
    return h;
}

/* ---- 1. mutex */
static volatile uint32_t mtx;
static long counter;
static void inc_many(void *a) { (void)a; for (int i = 0; i < 20000; i++) { mlock(&mtx); counter++; munlock(&mtx); } }

/* ---- 2. condition variable: bounded queue */
static volatile uint32_t qm, q_not_empty, q_not_full;
static int q[8], qh, qn;
static long consumed_sum;
static void producer(void *a) {
    (void)a;
    for (int i = 1; i <= 5000; i++) {
        mlock(&qm);
        while (qn == 8) cwait(&q_not_full, &qm, -1);
        q[(qh + qn++) % 8] = i;
        csignal(&q_not_empty, 1);
        munlock(&qm);
    }
}
static void consumer(void *a) {
    (void)a;
    for (int i = 0; i < 5000; i++) {
        mlock(&qm);
        while (qn == 0) cwait(&q_not_empty, &qm, -1);
        consumed_sum += q[qh]; qh = (qh + 1) % 8; qn--;
        csignal(&q_not_full, 1);
        munlock(&qm);
    }
}

/* ---- 3. address arbiter */
static volatile int32_t word;
static volatile LONG arb_done;
static void arb_waiter(void *a) {
    (void)a;
    uint32_t r = (uint32_t)svc(0x34, (uint64_t)(uintptr_t)&word, 2, 5, (uint64_t)-1, NULL, NULL);   /* WaitIfEqual 5 */
    CHECK(r == 0, "arbiter waiter woken with success");
    InterlockedIncrement(&arb_done);
}
static int waiting_on(volatile void *addr, int want) {   /* spin until `want` threads wait (kernel state is internal) */
    (void)addr;
    for (int i = 0; i < 2000; i++) { Sleep(1); if (arb_done < 0) return 0; }
    (void)want;
    return 1;
}

/* ---- 4. events / WaitSynchronization */
static uint32_t ev_w, ev_r;
static void signal_later(void *a) { (void)a; Sleep(20); CHECK(svc(0x11, ev_w, 0, 0, 0, NULL, NULL) == 0, "SignalEvent"); }
static void short_life(void *a) { (void)a; Sleep(10); }
static volatile uint32_t sync_result;
static void wait_forever(void *a) {
    uint32_t h = *(uint32_t *)a;
    uint64_t idx;
    sync_result = (uint32_t)svc(0x18, 0, (uint64_t)(uintptr_t)&h, 1, (uint64_t)-1, &idx, NULL);
}

/* ---- 7. fibers: the DispatchFiberContext handler (fiber.c) driven the way nn::os's SwitchToFiber drives it */
void mpj_fiber_dispatch(Ctx *c);
static uint64_t slot_main, slot_fib, slot_t2;            /* FiberContextForHorizon * variables */
static uint8_t *fib_stack;
static int fib_steps;
static uint64_t fib_arg_seen, fib_tls_seen[3];
static void dispatch(Ctx *c, uint64_t *from, uint64_t *to) {
    c->x[0] = (uint64_t)(uintptr_t)from; c->x[1] = (uint64_t)(uintptr_t)to;
    mpj_fiber_dispatch(c);
}
static void fiber_entry(Ctx *c) {                         /* runs as a "guest function" at a host-function address */
    fib_arg_seen = c->x[0];
    fib_tls_seen[0] = c->tpidrro;
    fib_steps = 1;
    dispatch(c, &slot_fib, &slot_main);                   /* back to the main context */
    fib_steps = 2;
    fib_tls_seen[1] = c->tpidrro;
    dispatch(c, &slot_fib, &slot_main);
    fib_steps = 3;                                        /* resumed by the second thread */
    fib_tls_seen[2] = c->tpidrro;
    dispatch(c, &slot_fib, &slot_t2);
    fib_steps = 99;                                       /* never resumed */
}
static void fiber_second_thread(void *a) {
    (void)a;
    dispatch(&mpj_thread_current()->ctx, &slot_t2, &slot_fib);
}

int main(void) {
    char tmp[MAX_PATH], work[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_kernel_test_%lu", tmp, GetCurrentProcessId());
    CreateDirectoryA(work, NULL);
    mpj_log_open(work);
    mpj_work_dir = work;
    mpj_thread_adopt(44);
    Spawn sp[8];
    HANDLE th[8];

    /* 1. mutex: 4 threads x 20,000 increments */
    for (int i = 0; i < 4; i++) th[i] = spawn(&sp[i], inc_many, NULL, 44 + i);
    WaitForMultipleObjects(4, th, TRUE, INFINITE);
    CHECK(counter == 80000, "mutex: 4 x 20000 increments = 80000");
    CHECK(mtx == 0, "mutex free at the end (no waiter bit left)");
    printf("mutex: counter %ld\n", counter);

    /* 2. condition variable */
    th[0] = spawn(&sp[0], producer, NULL, 44);
    th[1] = spawn(&sp[1], consumer, NULL, 44);
    WaitForMultipleObjects(2, th, TRUE, INFINITE);
    CHECK(consumed_sum == 5000L * 5001 / 2, "condvar: consumer got every item once");
    CHECK(q_not_empty == 0 && q_not_full == 0, "condvar keys cleared when nobody waits");
    {
        volatile uint32_t m = 0, cv = 0;
        mlock(&m);
        double t0 = now_ms();
        uint32_t r = cwait(&cv, &m, 10000000);          /* 10 ms */
        double dt = now_ms() - t0;
        CHECK(r == R_TIMED_OUT, "condvar wait times out");
        CHECK(dt >= 9.0 && dt < 200.0, "condvar timeout about 10 ms");
        CHECK((m & ~W) == me(), "mutex held again after the timeout");
        munlock(&m);
        printf("condvar: timeout after %.2f ms\n", dt);
    }

    /* 3. address arbiter */
    word = 5;
    CHECK(svc(0x34, (uint64_t)(uintptr_t)&word, 2, 4, 0, NULL, NULL) == R_INVALID_STATE, "WaitIfEqual, value differs = InvalidState");
    CHECK(svc(0x34, (uint64_t)(uintptr_t)&word, 2, 5, 0, NULL, NULL) == R_TIMED_OUT, "WaitIfEqual, timeout 0 = TimedOut");
    CHECK(svc(0x34, (uint64_t)(uintptr_t)&word, 0, 5, 0, NULL, NULL) == R_INVALID_STATE, "WaitIfLessThan 5 with 5 = InvalidState");
    CHECK(svc(0x34, (uint64_t)(uintptr_t)&word, 1, 6, 0, NULL, NULL) == R_TIMED_OUT && word == 4, "DecrementAndWaitIfLessThan decrements");
    word = 5;
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 1, 5, 1, NULL, NULL) == 0 && word == 6, "SignalAndIncrementIfEqual 5 -> 6");
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 1, 5, 1, NULL, NULL) == R_INVALID_STATE, "SignalAndIncrementIfEqual, value differs");
    word = 5;
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 2, 5, 1, NULL, NULL) == 0 && word == 6, "ModifyByWaitingCount, no waiter: +1");
    word = 5;
    arb_done = 0;
    for (int i = 0; i < 3; i++) th[i] = spawn(&sp[i], arb_waiter, NULL, 44);
    Sleep(50);                                            /* the three are parked */
    CHECK(arb_done == 0, "arbiter waiters parked");
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 2, 5, 1, NULL, NULL) == 0 && word == 5, "ModifyByWaitingCount, 3 waiters, count 1: unchanged");
    Sleep(30);
    CHECK(arb_done == 1, "one waiter woken");
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 2, 5, 2, NULL, NULL) == 0 && word == 4, "ModifyByWaitingCount, 2 waiters, count 2: -1");
    WaitForMultipleObjects(3, th, TRUE, 2000);
    CHECK(arb_done == 3, "all arbiter waiters woken");
    word = 5; arb_done = 0;
    for (int i = 0; i < 2; i++) th[i] = spawn(&sp[i], arb_waiter, NULL, 44);
    Sleep(50);
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 2, 5, 0, NULL, NULL) == 0 && word == 4, "ModifyByWaitingCount, waiters, count 0 (all): -1");
    WaitForMultipleObjects(2, th, TRUE, 2000);
    CHECK(arb_done == 2, "count 0 wakes every waiter");
    word = 5; arb_done = 0;
    th[0] = spawn(&sp[0], arb_waiter, NULL, 44);
    Sleep(30);
    CHECK(svc(0x35, (uint64_t)(uintptr_t)&word, 0, 0, 1, NULL, NULL) == 0, "Signal");
    WaitForSingleObject(th[0], 2000);
    CHECK(arb_done == 1, "Signal wakes the waiter");
    (void)waiting_on;

    /* 4. events and WaitSynchronization */
    uint64_t w, r, idx;
    CHECK(svc(0x45, 0, 0, 0, 0, &w, &r) == 0, "CreateEvent");
    ev_w = (uint32_t)w; ev_r = (uint32_t)r;
    uint32_t hs[2] = {ev_r, 0};
    double t0 = now_ms();
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 5000000, &idx, NULL) == R_TIMED_OUT, "wait on unsignalled event times out");
    CHECK(now_ms() - t0 >= 4.0, "after about 5 ms");
    CHECK(svc(0x17, ev_r, 0, 0, 0, NULL, NULL) == R_INVALID_STATE, "ResetSignal of an unsignalled event = InvalidState");
    th[0] = spawn(&sp[0], signal_later, NULL, 44);
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, (uint64_t)-1, &idx, NULL) == 0 && idx == 0, "wait wakes on SignalEvent, index 0");
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0, &idx, NULL) == 0, "still signalled (no auto-clear)");
    CHECK(svc(0x17, ev_r, 0, 0, 0, NULL, NULL) == 0, "ResetSignal of a signalled event");
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0, &idx, NULL) == R_TIMED_OUT, "cleared");
    WaitForSingleObject(th[0], INFINITE);
    th[1] = spawn(&sp[1], short_life, NULL, 44);
    hs[0] = ev_r; hs[1] = sp[1].t->handle;
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 2, (uint64_t)-1, &idx, NULL) == 0 && idx == 1, "thread handle signalled at exit, index 1");
    hs[0] = 0x12345;
    CHECK(svc(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0, &idx, NULL) == R_INVALID_HANDLE, "invalid handle");
    uint32_t evh = ev_r;
    th[2] = spawn(&sp[2], wait_forever, &evh, 44);
    Sleep(30);
    CHECK(svc(0x19, sp[2].t->handle, 0, 0, 0, NULL, NULL) == 0, "CancelSynchronization");
    WaitForSingleObject(th[2], 2000);
    CHECK(sync_result == R_CANCELLED, "waiting thread gets Cancelled");
    CHECK(svc(0x19, me(), 0, 0, 0, NULL, NULL) == 0 && svc(0x18, 0, (uint64_t)(uintptr_t)&evh, 1, (uint64_t)-1, &idx, NULL) == R_CANCELLED,
          "cancel before the wait: next wait returns Cancelled at once");
    CHECK(svc(0x16, ev_w, 0, 0, 0, NULL, NULL) == 0 && svc(0x16, ev_w, 0, 0, 0, NULL, NULL) == R_INVALID_HANDLE, "CloseHandle, twice");

    /* 5. MapMemory / UnmapMemory */
    uint8_t *src = VirtualAlloc(NULL, 0x4000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    for (int i = 0; i < 0x4000; i++) src[i] = (uint8_t)i;
    uint64_t dst = MPJ_STACK_BASE + 0x80001000ull;        /* page-aligned, not 64 KiB-aligned */
    uint8_t info[0x28];
    svc(0x06, (uint64_t)(uintptr_t)info, 0, dst, 0, NULL, NULL);
    CHECK(*(uint32_t *)(info + 16) == 0, "QueryMemory: free before the map");
    CHECK(svc(0x04, dst, (uint64_t)(uintptr_t)src, 0x4000, 0, NULL, NULL) == 0, "MapMemory");
    svc(0x06, (uint64_t)(uintptr_t)info, 0, dst + 0x100, 0, NULL, NULL);
    CHECK(*(uint64_t *)info == dst && *(uint64_t *)(info + 8) == 0x4000 && *(uint32_t *)(info + 16) == 0x0B, "QueryMemory: the alias, type Stack");
    CHECK(!memcmp((void *)(uintptr_t)dst, src, 0x4000), "alias holds the source's bytes");
    CHECK(svc(0x04, dst + 0x1000, (uint64_t)(uintptr_t)src, 0x1000, 0, NULL, NULL) != 0, "MapMemory onto a used range refused");
    ((uint8_t *)(uintptr_t)dst)[0x123] = 0xAB;
    CHECK(svc(0x05, dst, (uint64_t)(uintptr_t)src, 0x4000, 0, NULL, NULL) == 0, "UnmapMemory");
    CHECK(src[0x123] == 0xAB, "writes through the alias reach the source at unmap");
    svc(0x06, (uint64_t)(uintptr_t)info, 0, dst, 0, NULL, NULL);
    CHECK(*(uint32_t *)(info + 16) == 0, "QueryMemory: free again");
    CHECK(svc(0x04, MPJ_HEAP_BASE, (uint64_t)(uintptr_t)src, 0x1000, 0, NULL, NULL) != 0, "MapMemory outside the stack region refused");

    /* 6. sleep */
    t0 = now_ms();
    svc(0x0B, 2000000, 0, 0, 0, NULL, NULL);
    double dt = now_ms() - t0;
    CHECK(dt >= 1.9 && dt < 50, "SleepThread 2 ms");
    printf("sleep 2 ms: %.2f ms\n", dt);
    svc(0x0B, 0, 0, 0, 0, NULL, NULL);

    /* 7. fibers */
    {
        Ctx *mc = &mpj_thread_current()->ctx;
        fib_stack = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        uint64_t top = (uint64_t)(uintptr_t)fib_stack + 0x10000, frame = top - 0xf0;    /* as InitializeImpl builds it */
        *(uint64_t *)(uintptr_t)frame = 0x1234;                                          /* x0 */
        *(uint64_t *)(uintptr_t)(frame + 0x60) = mpj_hostfn_address("test fiber entry", fiber_entry);
        slot_fib = frame;
        uint64_t main_tls = mc->tpidrro;
        dispatch(mc, &slot_main, &slot_fib);
        CHECK(fib_steps == 1 && fib_arg_seen == 0x1234, "new fiber started with its argument");
        CHECK(fib_tls_seen[0] == main_tls, "fiber sees the running thread's TLS");
        CHECK((slot_main >> 48) == 0xF1BE, "suspended context slot holds a token");
        dispatch(mc, &slot_main, &slot_fib);
        CHECK(fib_steps == 2, "fiber resumed after its switch");
        th[0] = spawn(&sp[0], fiber_second_thread, NULL, 44);
        WaitForSingleObject(th[0], 5000);
        CHECK(fib_steps == 3, "fiber resumed on a second thread");
        CHECK(fib_tls_seen[2] == sp[0].t->ctx.tpidrro && fib_tls_seen[2] != main_tls, "it takes that thread's TLS");
    }

    printf("kernel_test: %ld checks, %ld failed\n", checks, failures);
    return failures ? 1 : 0;
}
