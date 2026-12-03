/* SPDX-License-Identifier: GPL-3.0-or-later
 * Kernel synchronisation for guest threads (NOTES > M7a design). The SDK's own nn::os runs lifted on top of these SVCs:
 *   handles        one table: threads, events (writable / readable end of one object)
 *   0x1A / 0x1B    ArbitrateLock / ArbitrateUnlock: Horizon mutex protocol on the guest tag word
 *                  (owner handle, bit 30 = has waiters); ownership handed to the highest-priority waiter
 *   0x1C / 0x1D    WaitProcessWideKeyAtomic / SignalProcessWideKey: condition variables over those mutexes
 *   0x34 / 0x35    WaitForAddress / SignalToAddress: address arbiter
 *   0x45 0x11 0x12 0x17 0x18 0x19   events, WaitSynchronization, CancelSynchronization
 *   0x0B           SleepThread
 * Semantics: SwitchBrew lists only the arguments; the behaviour follows Horizon's as reimplemented in Atmosphere's
 * mesosphere (kern_k_address_arbiter.cpp, kern_k_condition_variable.cpp; GPL-2.0, read for behaviour, no code copied)
 * and libnx's user side (on a condition-variable timeout the caller re-locks the mutex). One kernel lock guards every wait list (like
 * Horizon's scheduler lock); each guest thread parks on its own host event, with a high-resolution timer for timeouts.
 * Guest words are changed with interlocked operations: the lifted LDXR/STXR is a compare-and-swap, so a kernel write
 * between them makes the guest's STXR fail and retry, as on hardware. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

#define R_OK                0u
#define R_INVALID_HANDLE    0xE401u
#define R_INVALID_MEMORY    0xD401u          /* InvalidCurrentMemory */
#define R_TIMED_OUT         0xEA01u
#define R_CANCELLED         0xEC01u
#define R_OUT_OF_RANGE      0xEE01u
#define R_INVALID_ENUM      0xF001u
#define R_INVALID_STATE     0xFA01u
#define R_INVALID_ADDRESS   0xCC01u
#define WAITERS_BIT         0x40000000u
#define PSEUDO_THREAD       0xFFFF8000u

/* ---------------------------------------------------------------- handle table */
typedef struct { int type; void *obj; } HandleEntry;   /* type 0 = free */
#define HANDLE_FIRST 0x8000u
#define HANDLE_MAX   (1u << 18)
static HandleEntry *htab;
static uint32_t hnext = HANDLE_FIRST;
static CRITICAL_SECTION K;                              /* the kernel lock */
static INIT_ONCE kinit = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK kernel_init(PINIT_ONCE o, PVOID p, PVOID *x) {
    (void)o; (void)p; (void)x;
    InitializeCriticalSectionAndSpinCount(&K, 4000);
    htab = calloc(HANDLE_MAX, sizeof *htab);
    return TRUE;
}
static void klock(void) { InitOnceExecuteOnce(&kinit, kernel_init, NULL, NULL); EnterCriticalSection(&K); }
static void kunlock(void) { LeaveCriticalSection(&K); }

uint32_t mpj_handle_new(int type, void *obj) {
    klock();
    uint32_t h = 0;
    if (hnext - HANDLE_FIRST < HANDLE_MAX) { h = hnext++; htab[h - HANDLE_FIRST] = (HandleEntry){type, obj}; }
    kunlock();
    if (!h) mpj_fatal(NULL, "kernel: handle table full (%u handles)", HANDLE_MAX);
    return h;
}

static void *hget(uint32_t h, int type) {             /* kernel lock held */
    if (h == PSEUDO_THREAD && type == MPJ_H_THREAD) return mpj_thread_current();
    if (h - HANDLE_FIRST >= HANDLE_MAX) return NULL;
    HandleEntry *e = &htab[h - HANDLE_FIRST];
    return e->type == type || (type == -1 && e->type) ? e->obj : NULL;
}
void *mpj_handle_get(uint32_t h, int type) { klock(); void *o = hget(h, type); kunlock(); return o; }
static int htype(uint32_t h) {
    if (h == PSEUDO_THREAD) return MPJ_H_THREAD;
    return h - HANDLE_FIRST < HANDLE_MAX ? htab[h - HANDLE_FIRST].type : 0;
}

/* ---------------------------------------------------------------- events */
typedef struct { volatile int signaled; int open_ends; char who[48]; } KEvent;      /* who: the host function that made it ("svc": the game itself) */

/* ---------------------------------------------------------------- waiting */
enum { W_NONE, W_MUTEX, W_CONDVAR, W_ARBITER, W_SYNC, W_SLEEP };
#define MAX_WAITERS 4096
static MpjThread *waiters[MAX_WAITERS];
static int nwaiters;
static uint64_t wait_seq;

static void wl_add(MpjThread *t, int kind) {
    if (nwaiters >= MAX_WAITERS) mpj_fatal(&t->ctx, "kernel: more than %d waiting threads", MAX_WAITERS);
    t->k.state = kind;
    t->k.seq = ++wait_seq;
    t->k.woken = 0;
    waiters[nwaiters++] = t;
}
static void wl_remove(MpjThread *t) {
    for (int i = 0; i < nwaiters; i++)
        if (waiters[i] == t) { waiters[i] = waiters[--nwaiters]; break; }
    t->k.state = W_NONE;
}
static void wake(MpjThread *t, uint32_t result) {   /* kernel lock held */
    wl_remove(t);
    t->k.result = result;
    t->k.woken = 1;
    SetEvent(t->k.park);
}
/* best waiter: lowest priority number, then the one that waited longest */
typedef int (*Match)(MpjThread *t, uint64_t a, uint64_t b);
static MpjThread *best(Match m, uint64_t a, uint64_t b, int *count) {
    MpjThread *r = NULL;
    int n = 0;
    for (int i = 0; i < nwaiters; i++) {
        MpjThread *t = waiters[i];
        if (!m(t, a, b)) continue;
        n++;
        if (!r || t->priority < r->priority || (t->priority == r->priority && t->k.seq < r->k.seq)) r = t;
    }
    if (count) *count = n;
    return r;
}
static int is_mutex_waiter(MpjThread *t, uint64_t addr, uint64_t u) { (void)u; return t->k.state == W_MUTEX && t->k.addr == addr; }
static int is_cv_waiter(MpjThread *t, uint64_t key, uint64_t u) { (void)u; return t->k.state == W_CONDVAR && t->k.key == key; }
static int is_arb_waiter(MpjThread *t, uint64_t addr, uint64_t u) { (void)u; return t->k.state == W_ARBITER && t->k.addr == addr; }

static void thread_kernel_init(MpjThread *t) {
    if (t->k.park) return;
    t->k.park = CreateEventW(NULL, FALSE, FALSE, NULL);
    t->k.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!t->k.timer) t->k.timer = CreateWaitableTimerW(NULL, FALSE, NULL);
}

static double watchdog_s = -1;
static void watchdog_report(MpjThread *t) {
    static const char *kinds[] = {"none", "mutex", "condition variable", "address", "handles", "sleep"};
    mpj_log("kernel watchdog: thread 0x%x waits on %s 0x%llx (key 0x%llx) for more than %.0f s", t->handle,
            kinds[t->k.state], (unsigned long long)t->k.addr, (unsigned long long)t->k.key, watchdog_s);
}

/* Park the current thread (already in the wait list), kernel lock held; returns with it held.
 * timeout_ns < 0: forever. Result in t->k.result. */
static void park(MpjThread *t, int64_t timeout_ns) {
    if (watchdog_s < 0) { const char *e = getenv("MPJ_KERNEL_WATCHDOG"); watchdog_s = e ? atof(e) : 0; }
    int timed = timeout_ns > 0;
    if (timed) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)((timeout_ns + 99) / 100);
        SetWaitableTimer(t->k.timer, &due, 0, NULL, NULL, FALSE);
    }
    int reported = 0;
    mpj_core_release();                                /* core.c: blocked, the core is free meanwhile */
    while (!t->k.woken) {
        kunlock();
        HANDLE hs[2] = {t->k.park, t->k.timer};
        DWORD ms = watchdog_s > 0 && !reported ? (DWORD)(watchdog_s * 1000) : INFINITE;
        DWORD r = WaitForMultipleObjects(timed ? 2 : 1, hs, FALSE, ms);
        klock();
        if (r == WAIT_TIMEOUT && !t->k.woken) { watchdog_report(t); reported = 1; continue; }
        if (r == WAIT_OBJECT_0 + 1 && !t->k.woken) {
            int state = t->k.state;
            wl_remove(t);
            t->k.result = state == W_SLEEP ? R_OK : R_TIMED_OUT;
            t->k.woken = 1;
        }
    }
    if (timed) CancelWaitableTimer(t->k.timer);
    kunlock();                                         /* take the core back without the kernel lock held */
    mpj_core_acquire();
    klock();
}

static MpjThread *self(void) {
    MpjThread *t = mpj_thread_current();
    if (!t) mpj_fatal(NULL, "kernel: SVC from a host thread that is not a guest thread");
    thread_kernel_init(t);
    return t;
}

/* ---------------------------------------------------------------- mutex (0x1A / 0x1B) */
static uint32_t k_rd32(uint64_t a) { return *(volatile uint32_t *)(uintptr_t)a; }
static uint32_t cas32(uint64_t a, uint32_t expect, uint32_t v) {
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)(uintptr_t)a, (LONG)v, (LONG)expect);
}
static void k_wr32(uint64_t a, uint32_t v) { InterlockedExchange((volatile LONG *)(uintptr_t)a, (LONG)v); }

uint32_t mpj_k_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    MpjThread *t = self();
    if (addr & 3) return R_INVALID_ADDRESS;
    klock();
    if (k_rd32(addr) != (owner | WAITERS_BIT)) { kunlock(); return R_OK; }     /* changed meanwhile: user code retries */
    if (!hget(owner, MPJ_H_THREAD)) { kunlock(); return R_INVALID_HANDLE; }
    t->k.addr = addr; t->k.tag = tag;
    wl_add(t, W_MUTEX);
    park(t, -1);
    uint32_t r = t->k.result;
    kunlock();
    return r;
}

static void unlock_locked(uint64_t addr) {          /* kernel lock held */
    int n;
    MpjThread *w = best(is_mutex_waiter, addr, 0, &n);
    if (!w) { k_wr32(addr, 0); return; }
    k_wr32(addr, w->k.tag | (n > 1 ? WAITERS_BIT : 0));
    wake(w, R_OK);
}

uint32_t mpj_k_arbitrate_unlock(uint64_t addr) {
    self();
    if (addr & 3) return R_INVALID_ADDRESS;
    klock();
    unlock_locked(addr);
    kunlock();
    return R_OK;
}

/* ---------------------------------------------------------------- condition variable (0x1C / 0x1D) */
uint32_t mpj_k_wait_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns) {
    MpjThread *t = self();
    if (mutex & 3) return R_INVALID_ADDRESS;
    klock();
    unlock_locked(mutex);
    k_wr32(key, 1);
    t->k.addr = mutex; t->k.key = key; t->k.tag = tag;
    if (timeout_ns == 0) {                            /* no wait: Horizon times out at once (the mutex stays released) */
        int n; best(is_cv_waiter, key, 0, &n);
        if (!n) k_wr32(key, 0);
        kunlock();
        return R_TIMED_OUT;
    }
    wl_add(t, W_CONDVAR);
    park(t, timeout_ns);
    uint32_t r = t->k.result;
    if (r == R_TIMED_OUT) { int n; best(is_cv_waiter, key, 0, &n); if (!n) k_wr32(key, 0); }
    kunlock();
    return r;                                          /* on timeout the caller re-locks the mutex itself */
}

uint32_t mpj_k_signal_key(uint64_t key, int32_t count) {
    self();
    klock();
    for (int i = 0; count <= 0 || i < count; i++) {
        MpjThread *w = best(is_cv_waiter, key, 0, NULL);
        if (!w) break;
        /* the woken thread re-acquires its mutex: free -> it owns it; held -> it waits on it (no timeout any more) */
        uint64_t m = w->k.addr;
        for (;;) {
            uint32_t v = k_rd32(m);
            if (v == 0) {
                if (cas32(m, 0, w->k.tag) == 0) { wake(w, R_OK); break; }
            } else if (cas32(m, v, v | WAITERS_BIT) == v) {
                w->k.state = W_MUTEX;                 /* stays in the wait list, now for the mutex */
                w->k.seq = ++wait_seq;
                break;
            }
        }
    }
    int n;
    best(is_cv_waiter, key, 0, &n);
    if (!n) k_wr32(key, 0);
    kunlock();
    return R_OK;
}

/* ---------------------------------------------------------------- address arbiter (0x34 / 0x35) */
uint32_t mpj_k_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns) {
    MpjThread *t = self();
    if (addr & 3) return R_INVALID_ADDRESS;
    klock();
    int32_t v = (int32_t)k_rd32(addr);
    switch (type) {
    case 0:                                            /* WaitIfLessThan */
        if (!(v < value)) { kunlock(); return R_INVALID_STATE; }
        break;
    case 1:                                            /* DecrementAndWaitIfLessThan */
        for (;;) {
            v = (int32_t)k_rd32(addr);
            if (!(v < value)) { kunlock(); return R_INVALID_STATE; }
            if ((int32_t)cas32(addr, (uint32_t)v, (uint32_t)(v - 1)) == v) break;
        }
        break;
    case 2:                                            /* WaitIfEqual */
        if (v != value) { kunlock(); return R_INVALID_STATE; }
        break;
    default: kunlock(); return R_INVALID_ENUM;
    }
    if (timeout_ns == 0) { kunlock(); return R_TIMED_OUT; }
    t->k.addr = addr;
    wl_add(t, W_ARBITER);
    park(t, timeout_ns);
    uint32_t r = t->k.result;
    kunlock();
    return r;
}

static void wake_arb(uint64_t addr, int32_t count) {
    for (int i = 0; count <= 0 || i < count; i++) {
        MpjThread *w = best(is_arb_waiter, addr, 0, NULL);
        if (!w) break;
        wake(w, R_OK);
    }
}

uint32_t mpj_k_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    self();
    if (addr & 3) return R_INVALID_ADDRESS;
    klock();
    switch (type) {
    case 0:                                            /* Signal */
        break;
    case 1:                                            /* SignalAndIncrementIfEqual */
        if ((int32_t)cas32(addr, (uint32_t)value, (uint32_t)(value + 1)) != value) { kunlock(); return R_INVALID_STATE; }
        break;
    case 2: {                                          /* SignalAndModifyByWaitingCountIfEqual */
        int n;
        best(is_arb_waiter, addr, 0, &n);
        int32_t nv;
        if (count <= 0) nv = n ? value - 1 : value + 1;   /* all waiters woken */
        else if (!n) nv = value + 1;
        else nv = n <= count ? value - 1 : value;    /* all waiters woken -> -1; some stay waiting -> unchanged */
        if ((int32_t)cas32(addr, (uint32_t)value, (uint32_t)nv) != value) { kunlock(); return R_INVALID_STATE; }
        break;
    }
    default: kunlock(); return R_INVALID_ENUM;
    }
    wake_arb(addr, count);
    kunlock();
    return R_OK;
}

/* ---------------------------------------------------------------- events and WaitSynchronization */
uint32_t mpj_k_create_event(uint32_t *writable, uint32_t *readable) {
    KEvent *e = calloc(1, sizeof *e);
    e->open_ends = 2;
    { const char *w = mpj_hostfn_current_name(); snprintf(e->who, sizeof e->who, "%s", w && *w && strcmp(w, "?") ? w : "the game (svc)"); }
    *writable = mpj_handle_new(MPJ_H_EVENT_W, e);
    *readable = mpj_handle_new(MPJ_H_EVENT_R, e);
    return R_OK;
}

/* One handle for the thread report: its kind, whether it is signalled, and who made an event. */
void mpj_k_describe_handle(uint32_t h, char *out, size_t n) {
    klock();
    int ty = htype(h);
    if (ty == MPJ_H_THREAD) { MpjThread *t = hget(h, MPJ_H_THREAD); snprintf(out, n, "0x%x thread%s", h, t && t->exited ? " (exited)" : ""); }
    else if (ty == MPJ_H_EVENT_R || ty == MPJ_H_EVENT_W) { KEvent *e = hget(h, ty); snprintf(out, n, "0x%x event %s, %s, made by %s", h, ty == MPJ_H_EVENT_R ? "readable" : "writable", e && e->signaled ? "SIGNALLED" : "not signalled", e ? e->who : "?"); }
    else snprintf(out, n, "0x%x type %d", h, ty);
    kunlock();
}

static int signaled_locked(uint32_t h, int *valid) {
    int ty = htype(h);
    *valid = 1;
    if (ty == MPJ_H_THREAD) { MpjThread *t = hget(h, MPJ_H_THREAD); return t && t->exited; }
    if (ty == MPJ_H_EVENT_R) return ((KEvent *)hget(h, MPJ_H_EVENT_R))->signaled;
    *valid = 0;
    return 0;
}

/* re-check every thread waiting on handles; kernel lock held */
static void recheck_sync(void) {
    for (int i = 0; i < nwaiters; i++) {
        MpjThread *w = waiters[i];
        if (w->k.state != W_SYNC) continue;
        for (int j = 0; j < w->k.nh; j++) {
            int valid;
            if (signaled_locked(w->k.handles[j], &valid)) {
                w->k.index = j;
                wake(w, R_OK);
                i = -1;                                 /* the list changed: start again */
                break;
            }
        }
    }
}

uint32_t mpj_k_signal_event(uint32_t h) {
    klock();
    KEvent *e = hget(h, MPJ_H_EVENT_W);
    if (!e) { kunlock(); return R_INVALID_HANDLE; }
    e->signaled = 1;
    recheck_sync();
    kunlock();
    return R_OK;
}

uint32_t mpj_k_clear_event(uint32_t h) {
    klock();
    KEvent *e = hget(h, MPJ_H_EVENT_W);
    if (!e) e = hget(h, MPJ_H_EVENT_R);
    if (!e) { kunlock(); return R_INVALID_HANDLE; }
    e->signaled = 0;
    kunlock();
    return R_OK;
}

uint32_t mpj_k_reset_signal(uint32_t h) {
    klock();
    KEvent *e = hget(h, MPJ_H_EVENT_R);
    if (!e) { kunlock(); return R_INVALID_HANDLE; }
    uint32_t r = e->signaled ? R_OK : R_INVALID_STATE;
    e->signaled = 0;
    kunlock();
    return r;
}

uint32_t mpj_k_wait_sync(const uint32_t *handles, int32_t n, int64_t timeout_ns, int32_t *index) {
    MpjThread *t = self();
    *index = -1;
    if (n < 0 || n > 64) return R_OUT_OF_RANGE;
    klock();
    if (t->k.cancel) { t->k.cancel = 0; kunlock(); return R_CANCELLED; }
    for (int j = 0; j < n; j++) {
        int valid, s = signaled_locked(handles[j], &valid);
        if (!valid) { kunlock(); return R_INVALID_HANDLE; }
        if (s) { *index = j; kunlock(); return R_OK; }
    }
    if (timeout_ns == 0) { kunlock(); return R_TIMED_OUT; }
    memcpy(t->k.handles, handles, (size_t)n * sizeof *handles);
    t->k.nh = n;
    wl_add(t, W_SYNC);
    park(t, timeout_ns);
    uint32_t r = t->k.result;
    if (r == R_OK) *index = t->k.index;
    kunlock();
    return r;
}

uint32_t mpj_k_cancel_sync(uint32_t h) {
    klock();
    MpjThread *t = hget(h, MPJ_H_THREAD);
    if (!t) { kunlock(); return R_INVALID_HANDLE; }
    if (t->k.state == W_SYNC) wake(t, R_CANCELLED);
    else t->k.cancel = 1;
    kunlock();
    return R_OK;
}

uint32_t mpj_k_close_handle(uint32_t h) {
    klock();
    uint32_t r = R_OK;
    if (h == PSEUDO_THREAD) r = R_OK;
    else if (h - HANDLE_FIRST >= HANDLE_MAX || !htab[h - HANDLE_FIRST].type) r = R_INVALID_HANDLE;
    else {
        HandleEntry *e = &htab[h - HANDLE_FIRST];
        if (e->type == MPJ_H_EVENT_W || e->type == MPJ_H_EVENT_R) {
            KEvent *ev = e->obj;
            if (--ev->open_ends == 0) free(ev);
        } else if (e->type == MPJ_H_SESSION) {
            void mpj_ipc_session_closed(void *session);     /* ipc.c */
            void *s = e->obj;
            e->type = 0; e->obj = NULL;
            kunlock();
            mpj_ipc_session_closed(s);
            return R_OK;
        } else if (e->type == MPJ_H_TMEM) free(e->obj);
        e->type = 0; e->obj = NULL;                    /* threads stay alive: the thread object outlives its handle */
    }
    kunlock();
    return r;
}

uint32_t mpj_handle_dup(uint32_t h) {
    klock();
    if (h - HANDLE_FIRST >= HANDLE_MAX || !htab[h - HANDLE_FIRST].type) { kunlock(); return 0; }
    HandleEntry e = htab[h - HANDLE_FIRST];
    if (e.type == MPJ_H_EVENT_W || e.type == MPJ_H_EVENT_R) ((KEvent *)e.obj)->open_ends++;
    else if (e.type == MPJ_H_SESSION) { void mpj_ipc_session_ref(void *); mpj_ipc_session_ref(e.obj); }
    else if (e.type != MPJ_H_THREAD) { kunlock(); return 0; }
    kunlock();
    return mpj_handle_new(e.type, e.obj);
}

/* thread exit: its handle becomes signalled */
void mpj_k_thread_exited(MpjThread *t) {
    klock();
    t->exited = 1;
    recheck_sync();
    kunlock();
}

/* ---------------------------------------------------------------- SleepThread (0x0B) */
void mpj_k_sleep(int64_t ns) {
    if (ns <= 0) { mpj_core_yield(); return; }       /* 0 / -1 / -2: the three kinds of yield (core.c) */
    MpjThread *t = self();
    klock();
    wl_add(t, W_SLEEP);
    park(t, ns);
    kunlock();
}
