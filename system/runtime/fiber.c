/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::os fibers (NOTES > M7a design). The SDK's fiber bookkeeping stays lifted; only its register switch
 * nn::os::detail::DispatchFiberContext(FiberContextForHorizon **from, FiberContextForHorizon **to) is replaced
 * (system/hle/overrides.txt): that function stores sp in *from and loads sp from *to, which lifted C cannot follow.
 *
 * Here every guest execution context (a thread's own, or a fiber) is a Win32 fiber with its OWN Ctx:
 *   - switching away: the current context is recorded under its slot (from) and *from gets a token
 *   - switching to a slot with our token: that suspended context resumes (SwitchToFiber); its Ctx takes the
 *     tpidr / tpidrro of the thread running it now (a fiber may resume on another thread)
 *   - switching to a slot without our token: a new fiber, from the frame nn::os's InitializeImpl built there
 *     (frame + 0 = x0, frame + 0x60 = entry, sp = frame + 0xf0)
 * A slot re-initialised by nn::os (FinalizeFiber + InitializeFiber at the same address) no longer holds our token, so
 * it starts fresh. Design followed: Witch Time os_threads.c (fibers as Win32 fibers, GPL-3.0). */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

#define TOKEN_TAG 0xF1BE000000000000ull
#define MAX_CTX 4096
#define FIBER_HOST_STACK (256u << 20)

typedef struct {
    uint64_t slot, token;
    void *fiber;                    /* Win32 fiber */
    Ctx *ctx;                       /* its guest registers */
    uint64_t entry;                 /* new fibers: entry function */
    int own_ctx;                    /* ctx allocated here (fibers), not a thread's */
    volatile LONG busy;             /* 1 from the moment a host thread takes it until that thread has switched away */
    int dead;                       /* a fiber whose slot nn::os re-initialised or reused: it can never run again */
} Exec;

static Exec execs[MAX_CTX];
static int nexecs;
static uint64_t next_token = 1;
static SRWLOCK lock = SRWLOCK_INIT;
/* The execution context this host thread runs now. Not a _Thread_local: a fiber can resume on another host thread,
 * and the compiler may keep a thread-local's address across SwitchToFiber (seen in the test: the resumed fiber wrote
 * the first thread's slot). Win32 TLS through calls that are never inlined is looked up afresh every time. */
static DWORD tls_running = TLS_OUT_OF_INDEXES;
static INIT_ONCE tls_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK tls_init(PINIT_ONCE o, PVOID p, PVOID *x) { (void)o; (void)p; (void)x; tls_running = TlsAlloc(); return TRUE; }
static __attribute__((noinline)) Exec *get_running(void) {
    InitOnceExecuteOnce(&tls_once, tls_init, NULL, NULL);
    return TlsGetValue(tls_running);
}
static __attribute__((noinline)) void set_running(Exec *e) {
    InitOnceExecuteOnce(&tls_once, tls_init, NULL, NULL);
    TlsSetValue(tls_running, e);
}

/* 2026-11-23 (rumble / particle crashes at minigame load, NOTES): the context a host thread is leaving stays `busy`
 * until SwitchToFiber has really saved it; the next context to run on that host thread releases it. Before, *from got
 * its token and the lock was dropped BEFORE SwitchToFiber, so another worker could resume the fiber while it still ran
 * here: two host threads on one guest stack. (On the console all registers are saved before *from is written.) */
static DWORD tls_leaving = TLS_OUT_OF_INDEXES;
static INIT_ONCE tls_leaving_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK tls_leaving_init(PINIT_ONCE o, PVOID p, PVOID *x) { (void)o; (void)p; (void)x; tls_leaving = TlsAlloc(); return TRUE; }
static __attribute__((noinline)) void set_leaving(Exec *e) {
    InitOnceExecuteOnce(&tls_leaving_once, tls_leaving_init, NULL, NULL);
    TlsSetValue(tls_leaving, e);
}
static __attribute__((noinline)) void release_left(void) {     /* runs in the new context, on the host thread that left */
    InitOnceExecuteOnce(&tls_leaving_once, tls_leaving_init, NULL, NULL);
    Exec *l = TlsGetValue(tls_leaving);
    if (l) { TlsSetValue(tls_leaving, NULL); InterlockedExchange(&l->busy, 0); }
}

/* 2026-11-26 (online lobby, NOTES): records were never reused, and the bex lobby starts fibers all the time, so a
 * host copy died after ~80 s in a room with "more than 4096 execution contexts". A fiber record whose slot was
 * re-initialised (or taken over by another context) can never be resumed: it is marked dead, and a new context takes a
 * dead record once its host thread has really left it (busy 0): its Win32 fiber and Ctx are freed first. Thread
 * contexts (own_ctx 0) are never marked. Called with the lock held. */
static void mark_dead(Exec *e) { e->slot = 0; if (e->own_ctx) e->dead = 1; }
static Exec *new_exec(Ctx *c) {
    for (int i = 0; i < nexecs; i++) {
        Exec *e = &execs[i];
        if (!e->dead || e->busy || e == get_running()) continue;
        if (e->fiber) DeleteFiber(e->fiber);
        free(e->ctx);
        memset(e, 0, sizeof *e);
        return e;
    }
    if (nexecs >= MAX_CTX) mpj_fatal(c, "fiber: more than %d execution contexts", MAX_CTX);
    Exec *e = &execs[nexecs++];
    memset(e, 0, sizeof *e);
    return e;
}

static Exec *by_slot(uint64_t slot) {
    for (int i = 0; i < nexecs; i++)
        if (execs[i].slot == slot) return &execs[i];
    return NULL;
}

/* crash reports: the registers of the fiber this host thread runs (its own Ctx), NULL when it runs no fiber */
Ctx *mpj_fiber_current_ctx(void) {
    Exec *e = get_running();
    return e && e->own_ctx ? e->ctx : NULL;
}

/* The running host thread's own TLS registers. 2026-11-23: they were read from t->ctx, but a thread's own context can
 * resume on ANOTHER host thread (job fibers migrate), and take_thread_registers then wrote that thread's values into
 * t->ctx: the first thread's later fibers ran with the second thread's TLS (two workers as one nn::os thread). Now
 * each thread's values are saved once, at its first fiber switch, before any context can migrate. */
static void save_thread_registers(MpjThread *t) {
    if (t && !t->tls_saved) { t->tls_ro = t->ctx.tpidrro; t->tls_rw = t->ctx.tpidr; t->tls_saved = 1; }
}
static void take_thread_registers(Ctx *c) {
    MpjThread *t = mpj_thread_current();
    if (!t) return;
    save_thread_registers(t);
    c->tpidr = t->tls_rw; c->tpidrro = t->tls_ro;
}

static void WINAPI fiber_main(void *p) {
    Exec *e = p;
    release_left();
    set_running(e);
    take_thread_registers(e->ctx);
    call_indirect(e->ctx, e->entry);
    mpj_fatal(e->ctx, "fiber: entry function 0x%llx returned (nn::os fibers end by switching away)", (unsigned long long)e->entry);
}

/* the override: x0 = from slot, x1 = to slot (guest addresses of FiberContextForHorizon * variables) */
void mpj_fiber_dispatch(Ctx *c) {
    uint64_t from = c->x[0], to = c->x[1];
    if (!get_running()) {                            /* first switch on this host thread: it becomes a fiber */
        save_thread_registers(mpj_thread_current());
        void *f = ConvertThreadToFiber(NULL);
        if (!f) f = GetCurrentFiber();
        AcquireSRWLockExclusive(&lock);
        Exec *e = new_exec(c);
        e->fiber = f; e->ctx = c;
        e->busy = 1;                                 /* running here */
        ReleaseSRWLockExclusive(&lock);
        set_running(e);
    }
    Exec *cur = get_running();
    if (cur->ctx != c) mpj_fatal(c, "fiber: switch from a context that is not the one running (running %d ctx %p, caller ctx %p)", (int)(cur - execs), (void *)cur->ctx, (void *)c);

    AcquireSRWLockExclusive(&lock);
    Exec *old = by_slot(from);                       /* a stale record under this slot: forget it */
    if (old && old != cur) mark_dead(old);
    cur->slot = from;
    cur->token = TOKEN_TAG | next_token++;
    *(volatile uint64_t *)(uintptr_t)from = cur->token;

    uint64_t v = *(volatile uint64_t *)(uintptr_t)to;
    Exec *dst = by_slot(to);
    if (dst && dst->token != v) { mark_dead(dst); dst = NULL; }   /* re-initialised by nn::os */
    if (!dst) {
        uint64_t frame = v;
        if (!frame || (frame & 15)) mpj_fatal(c, "fiber: switch to 0x%llx, which holds no context (0x%llx)",
                                              (unsigned long long)to, (unsigned long long)frame);
        dst = new_exec(c);
        int idx = (int)(dst - execs);
        dst->ctx = calloc(1, sizeof(Ctx));
        dst->own_ctx = 1;
        *dst->ctx = *c;                              /* FP control, TLS registers; general registers set below */
        memset(dst->ctx->x, 0, sizeof dst->ctx->x);
        dst->ctx->x[0] = *(uint64_t *)(uintptr_t)frame;
        dst->ctx->x[31] = frame + 0xf0;
        dst->entry = *(uint64_t *)(uintptr_t)(frame + 0x60);
        dst->ctx->x[30] = dst->entry;                /* as on the console: DispatchFiberContext loads x30 = entry and returns into it */
        dst->ctx->in_import = NULL;
        dst->fiber = CreateFiberEx(64 << 10, FIBER_HOST_STACK, FIBER_FLAG_FLOAT_SWITCH, fiber_main, dst);
        if (!dst->fiber) mpj_fatal(c, "fiber: CreateFiberEx failed (error %lu)", GetLastError());
        static volatile LONG made;
        if (InterlockedIncrement(&made) <= 200) mpj_log_to("fibers.log", "fiber context %d: entry 0x%llx, guest stack 0x%llx", idx,
                   (unsigned long long)dst->entry, (unsigned long long)(frame + 0xf0));
    }
    dst->slot = 0;                                   /* running now: no longer suspended under a slot */
    ReleaseSRWLockExclusive(&lock);

    /* dst may still be on its way out on another host thread (it was published under its slot just before that
     * thread's SwitchToFiber): wait until that thread has really left it */
    for (unsigned spins = 0; InterlockedCompareExchange(&dst->busy, 1, 0) != 0; spins++) {
        if (spins < 4096) YieldProcessor(); else SwitchToThread();
    }
    set_leaving(cur);
    SwitchToFiber(dst->fiber);
    /* resumed: someone switched back to `cur` (possibly on another host thread) */
    release_left();
    set_running(cur);
    if (!cur->own_ctx) {                             /* a thread's own context: report when it resumes elsewhere */
        static volatile LONG reported;
        MpjThread *t = mpj_thread_current();
        if (t && cur->ctx != &t->ctx && InterlockedIncrement(&reported) <= 20)
            mpj_log_to("fibers.log", "a thread's own context (ctx %p) resumed on thread 0x%x", (void *)cur->ctx, t->handle);
    }
    take_thread_registers(cur->ctx);
}
