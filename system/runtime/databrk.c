/* SPDX-License-Identifier: GPL-3.0-or-later
 * Diagnostic hardware data breakpoints (x64 debug registers DR0-DR3): MPJ_DBRK=addr[,addr...] (hex, up to 4, each an
 * 8-byte-aligned guest address; guest memory is mapped 1:1) traps every write to those 8 bytes, on every thread of
 * the process. A helper thread arms the threads it has not seen yet every 50 ms (boot waits for the first pass) (threads start all the time). Each hit
 * is logged to run/dbrk.log: which address, its new value, the guest thread, the lifted function that wrote it and
 * the function it was called from. MPJ_DBRK=vibnode instead watches the list head (+40, +48) of the first
 * nn::hid::VibrationNode the game constructs (set from hle_watch.c). MPJ_DBRK_EXEC=guest address traps the entry
 * of that lifted function (DR3) and logs its x0..x1 range as 8-byte entries keyed by a float: NaN / denormal keys
 * (2026-11-23: the game's sort at f:32ddb9f801f96472 runs off its array). Without MPJ_DBRK / MPJ_DBRK_EXEC nothing happens.
 * 2026-11-23: who overwrites the first nn::hid::VibrationNode at minigame load (rumble crash, NOTES). */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

static uint64_t g_addr[4];
static int g_n;
static volatile LONG g_hits;
static uint64_t g_exec_guest;                 /* MPJ_DBRK_EXEC: a lifted function whose entry traps (DR3, execute) */
static void *volatile g_exec_host;
static void *volatile g_sort_host;            /* MPJ_DBRK_PART: DR2 on the game's sort (f:32ddb9f801f96472) */
static _Thread_local uint64_t t_em, t_x4, t_x5, t_x3;   /* MPJ_DBRK_PART: this thread's emitter / view argument at the key builder */            /* its host address, found once the module is loaded */
static volatile LONG g_gen;                   /* bumped: every thread is armed again */

uint64_t mpj_guest_function_of(uint64_t rip);     /* modules.c */

/* MPJ_DBRK_PART=1 with MPJ_DBRK_EXEC=710073eef0 (the game's particle depth-key builder, x0 = the emitter): the keys are
 * view depths of particle positions. Positions: holder = ([x0+49] & 0x40) ? x0+784 : [x0+104]; array = [holder],
 * 16 bytes per particle (x, y, z); count [x0+144]; emitter matrix floats at x0+256..+320. The first particle found
 * with a NaN coordinate gets a write breakpoint on its position (DR0, DR1), so the code that stores the NaN is logged. */
static DWORD64 dr7_value(void);
static int isnan32(uint32_t w) { return (w & 0x7f800000u) == 0x7f800000u && (w & 0x7fffffu); }
static void particle_scan(CONTEXT *cx, const Ctx *gc) {
    static volatile LONG armed, scans, logged;
    uint64_t em = gc->x[0];
    t_em = em; t_x4 = gc->x[4]; t_x5 = gc->x[5]; t_x3 = gc->x[3];
    {   /* race check: the same emitter keyed by two threads close together (hash table, last entry per slot) */
        static struct { uint64_t em; uint32_t thread; uint32_t half; LARGE_INTEGER at; } last[4096];
        static volatile LONG races; static LARGE_INTEGER freq;
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        MpjThread *t = mpj_thread_current();
        uint32_t me = t ? t->handle : 0, slot = (uint32_t)((em >> 4) * 2654435761u) & 4095;
        if (last[slot].em == em && last[slot].thread != me) {
            double ms = (double)(now.QuadPart - last[slot].at.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (ms < 2.0 && InterlockedIncrement(&races) <= 100)
                mpj_log_to("dbrk.log", "race? emitter %llx: t%x (half %u) then t%x (half %u) %.3f ms apart", (unsigned long long)em,
                           last[slot].thread, last[slot].half, me, (unsigned)gc->x[4], ms);
        }
        last[slot].em = em; last[slot].thread = me; last[slot].half = (uint32_t)gc->x[4]; last[slot].at = now;
    }
    if (!mpj_mem_find(em)) return;
    uint8_t fl = *(const uint8_t *)(uintptr_t)(em + 49);
    uint64_t holder = (fl & 0x40) ? em + 784 : *(const uint64_t *)(uintptr_t)(em + 104);
    if (!holder || !mpj_mem_find(holder)) return;
    uint64_t arr = *(const uint64_t *)(uintptr_t)holder;
    int32_t n = *(const int32_t *)(uintptr_t)(em + 144);
    if (!arr || n <= 0 || n > 100000 || !mpj_mem_find(arr)) return;
    int bad = 0, first = -1, mbad = 0;
    for (int f = 0; f < 16; f++) if (isnan32(*(const uint32_t *)(uintptr_t)(em + 256 + f * 4))) mbad++;
    for (int i = 0; i < n; i++)
        for (int f = 0; f < 3; f++)
            if (isnan32(*(const uint32_t *)(uintptr_t)(arr + (uint64_t)i * 16 + f * 4))) { bad++; if (first < 0) first = i; break; }
    LONG k = InterlockedIncrement(&scans);
    if ((bad || mbad || k <= 5) && InterlockedIncrement(&logged) <= 200) {
        char line[200] = ""; int p = 0;
        if (first >= 0) for (int f = 0; f < 4; f++) p += snprintf(line + p, sizeof line - p, "%08x ", *(const uint32_t *)(uintptr_t)(arr + (uint64_t)first * 16 + f * 4));
        uint64_t lr = gc->x[30]; MpjModule *m = mpj_module_at(lr);
        mpj_log_to("dbrk.log", "emitter %llx (flags %02x): %d particles at %llx, %d with a NaN position (first %d: %s), matrix NaNs %d; from %s+0x%llx",
                   (unsigned long long)em, fl, n, (unsigned long long)arr, bad, first, line, mbad, m ? m->im->name : "?", (unsigned long long)(m ? lr - m->im->base : lr));
    }
    if (first >= 0 && !InterlockedExchange(&armed, 1)) {
        g_n = 2;
        g_addr[0] = (arr + (uint64_t)first * 16) & ~7ull;
        g_addr[1] = (arr + (uint64_t)first * 16 + 8) & ~7ull;
        mpj_log_to("dbrk.log", "watching particle %d position: %llx, %llx", first, (unsigned long long)g_addr[0], (unsigned long long)g_addr[1]);
        cx->Dr0 = g_addr[0]; cx->Dr1 = g_addr[1]; cx->Dr7 = dr7_value();   /* this thread now (the context is restored on return) */
        InterlockedIncrement(&g_gen);                                       /* every other thread on the next arming pass */
    }
}

static const uint32_t *f32p(uint64_t a) { return mpj_mem_find(a) ? (const uint32_t *)(uintptr_t)a : NULL; }
/* DR2: the sort's entry. With NaN keys: every input of those particles, from the emitter this thread is keying. */
static void sort_check(const Ctx *gc) {
    static volatile LONG logged;
    uint64_t b = gc->x[0], e = gc->x[1], cnt = e > b ? (e - b) / 8 : 0;
    if (!cnt || cnt > 100000 || !mpj_mem_find(b)) return;
    int nan = 0, idx[4];
    for (uint64_t i = 0; i < cnt; i++) {
        const uint32_t *w = (const uint32_t *)(uintptr_t)(b + i * 8);
        if (isnan32(w[0])) { if (nan < 4) idx[nan] = (int)w[1]; nan++; }
    }
    if (!nan || InterlockedIncrement(&logged) > 20) return;
    uint64_t em = t_em;
    MpjThread *t = mpj_thread_current();
    mpj_log_to("dbrk.log", "sort t%x: %llu entries, %d NaN keys; emitter %llx view arg %llx", t ? t->handle : 0, (unsigned long long)cnt, nan,
               (unsigned long long)em, (unsigned long long)t_x4);
    if (!em || !mpj_mem_find(em)) return;
    uint8_t fl = *(const uint8_t *)(uintptr_t)(em + 49);
    uint64_t holder = (fl & 0x40) ? em + 784 : *(const uint64_t *)(uintptr_t)(em + 104);
    uint64_t arr = holder && mpj_mem_find(holder) ? *(const uint64_t *)(uintptr_t)holder : 0;
    uint64_t life = *(const uint64_t *)(uintptr_t)(em + 96), sub = *(const uint64_t *)(uintptr_t)(em + 72);
    uint8_t mode = sub && mpj_mem_find(sub) ? *(const uint8_t *)(uintptr_t)(sub + 3267) : 0xee;
    mpj_log_to("dbrk.log", "  emitter flags %02x count %d mode(+72 -> +3267) %u; pos array %llx life array %llx; +848 %llx +856 %llx +864 %llx",
               fl, *(const int32_t *)(uintptr_t)(em + 144), mode, (unsigned long long)arr, (unsigned long long)life,
               (unsigned long long)*(const uint64_t *)(uintptr_t)(em + 848), (unsigned long long)*(const uint64_t *)(uintptr_t)(em + 856),
               (unsigned long long)*(const uint64_t *)(uintptr_t)(em + 864));
    { char l[400]; int p = 0; const uint32_t *m = f32p(em + 256); for (int f = 0; m && f < 16; f++) p += snprintf(l + p, sizeof l - p, "%08x ", m[f]); mpj_log_to("dbrk.log", "  matrix (+256): %s", l); }
    const uint32_t *vr = f32p(t_x5 + 32);
    {   char l[200]; int p = 0; for (int f = 0; vr && f < 4; f++) p += snprintf(l + p, sizeof l - p, "%08x ", vr[f]);
        mpj_log_to("dbrk.log", "  x3 %llx (path %llu); view x5 = %llx, floats +32..+44: %s", (unsigned long long)t_x3, (unsigned long long)((t_x3 & 0xff) - 1),
                   (unsigned long long)t_x5, l); }
    {   /* the whole list, raw */
        char l[2200]; int p = 0;
        for (uint64_t i = 0; i < cnt && i < 128; i++) p += snprintf(l + p, sizeof l - p, "%08x:%x ", ((const uint32_t *)(uintptr_t)(b + i * 8))[0], ((const uint32_t *)(uintptr_t)(b + i * 8))[1]);
        mpj_log_to("dbrk.log", "  list: %s", l); }
    for (int k = 0; k < nan && k < 4; k++) {
        int i = idx[k];
        const uint32_t *ps = arr ? f32p(arr + (uint64_t)i * 16) : NULL, *lf = life ? f32p(life + (uint64_t)i * 32) : NULL;
        char l[300]; int p = 0;
        for (int f = 0; ps && f < 4; f++) p += snprintf(l + p, sizeof l - p, "%08x ", ps[f]);
        p += snprintf(l + p, sizeof l - p, "| life ");
        for (int f = 0; lf && f < 8; f++) p += snprintf(l + p, sizeof l - p, "%08x ", lf[f]);
        const float *M = (const float *)f32p(em + 256), *V = (const float *)vr, *P = (const float *)ps;
        if (M && V && P) {          /* the key as the lifted code should compute it: view . (M0*x + M1*y + M2*z + M3) + view.w */
            float t[3];
            for (int j = 0; j < 3; j++) t[j] = M[j] * P[0] + M[4 + j] * P[1] + M[8 + j] * P[2] + M[12 + j];
            float key = V[3] + (V[1] * t[1] + V[0] * t[0] + V[2] * t[2]);
            uint32_t kb; memcpy(&kb, &key, 4);
            p += snprintf(l + p, sizeof l - p, "| expected key %08x (%g)", kb, key);
        }
        mpj_log_to("dbrk.log", "  particle %d: pos %s", i, l);
    }
}

static LONG WINAPI on_single_step(EXCEPTION_POINTERS *ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *cx = ep->ContextRecord;
    DWORD64 dr6 = cx->Dr6;
    if (!(dr6 & 0xF)) return EXCEPTION_CONTINUE_SEARCH;
    cx->Dr6 = 0;
    if (dr6 & 4) {                            /* DR2: the sort (MPJ_DBRK_PART) */
        sort_check((const Ctx *)(uintptr_t)cx->Rcx);
        cx->EFlags |= 0x10000;
        if (!(dr6 & 0xB)) return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (dr6 & 8) {                            /* DR3: entry of the watched function; Windows x64: rcx = Ctx * */
        static volatile LONG calls, logged;
        LONG k = InterlockedIncrement(&calls);
        const Ctx *gc = (const Ctx *)(uintptr_t)cx->Rcx;
        uint64_t b = gc->x[0], e = gc->x[1];
        uint64_t cnt = e > b && !getenv("MPJ_DBRK_PART") ? (e - b) / 8 : 0;
        int nan = 0, den = 0, first = -1;
        if (cnt && cnt <= 1000000 && mpj_mem_find(b))
            for (uint64_t i = 0; i < cnt; i++) {
                uint32_t w = *(const uint32_t *)(uintptr_t)(b + i * 8);
                if ((w & 0x7f800000u) == 0x7f800000u && (w & 0x7fffffu)) { nan++; if (first < 0) first = (int)i; }
                else if (!(w & 0x7f800000u) && (w & 0x7fffffu)) den++;
            }
        if (!getenv("MPJ_DBRK_PART") && (nan || k <= 20) && InterlockedIncrement(&logged) <= 300) {
            MpjThread *t = mpj_thread_current();
            uint64_t lr = gc->x[30]; MpjModule *m = mpj_module_at(lr);
            mpj_log_to("dbrk.log", "call %ld t%x: [%llx, %llx) %llu entries, depth %llu, NaN keys %d (first at %d), denormal keys %d; from %s+0x%llx",
                       k, t ? t->handle : 0, (unsigned long long)b, (unsigned long long)e, (unsigned long long)cnt,
                       (unsigned long long)gc->x[3], nan, first, den, m ? m->im->name : "?", (unsigned long long)(m ? lr - m->im->base : lr));
            if (first >= 0) {
                char line[600]; int p = 0;
                for (int i = 0; i < (int)cnt && i < 40; i++)
                    p += snprintf(line + p, sizeof line - p, "%08x ", *(const uint32_t *)(uintptr_t)(b + i * 8));
                mpj_log_to("dbrk.log", "    keys: %s", line);
            }
        }
        cx->EFlags |= 0x10000;                /* RF: run the instruction without trapping again */
        if (cnt == 0 && getenv("MPJ_DBRK_PART")) particle_scan(cx, gc);
        if (!(dr6 & 3)) return EXCEPTION_CONTINUE_EXECUTION;
    }
    LONG n = InterlockedIncrement(&g_hits);
    if (n <= 5000) {
        for (int i = 0; i < g_n; i++) {
            if (!(dr6 & (1ull << i))) continue;
            uint64_t v = *(volatile uint64_t *)(uintptr_t)g_addr[i];
            uint64_t g = mpj_guest_function_of((uint64_t)cx->Rip), off = 0, loff = 0;
            const char *gn = g ? mpj_symbolize(g, &off) : NULL;
            MpjThread *t = mpj_thread_current();
            uint64_t lr = t ? t->ctx.x[30] : 0;
            const char *ln = lr ? mpj_symbolize(lr, &loff) : NULL;
            if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "dbrk hit %ld [%llx] = %016llx t%x writer %s", n, (unsigned long long)g_addr[i], (unsigned long long)v, t ? t->handle : 0, gn ? gn : "?");
            mpj_log_to("dbrk.log", "hit %ld: [%llx] = %016llx  t%x  writer 0x%llx (%s+0x%llx)  thread x30 %s+0x%llx  host rip %p",
                       n, (unsigned long long)g_addr[i], (unsigned long long)v, t ? t->handle : 0, (unsigned long long)g,
                       gn ? gn : "?", (unsigned long long)off, ln ? ln : "?", (unsigned long long)loff, (void *)(uintptr_t)cx->Rip);
        }
    }
    {   /* a writer that is not the node's own code: its registers and guest call chain (first 6 such hits) */
        static volatile LONG dumps;
        uint64_t g = mpj_guest_function_of((uint64_t)cx->Rip), off = 0;
        const char *gn = g ? mpj_symbolize(g, &off) : NULL;
        MpjThread *t = mpj_thread_current();
        if (t && !(gn && strstr(gn, "VibrationNode")) && InterlockedIncrement(&dumps) <= 6) {
            const Ctx *k = &t->ctx;
            char line[1024]; int p = 0;
            for (int r = 0; r < 31; r++) p += snprintf(line + p, sizeof line - p, "x%d=%llx ", r, (unsigned long long)k->x[r]);
            mpj_log_to("dbrk.log", "  regs (guest ctx, may lag the host by a few instructions): %s sp=%llx fn=%llx", line,
                       (unsigned long long)k->x[31], (unsigned long long)k->fn);
            uint64_t fp = k->x[29];
            for (int i = 0; i < 16 && fp; i++) {
                if (!mpj_mem_find(fp) || (fp & 7)) break;
                uint64_t next = ((uint64_t *)(uintptr_t)fp)[0], ra = ((uint64_t *)(uintptr_t)fp)[1];
                if (!ra) break;
                MpjModule *m = mpj_module_at(ra);
                mpj_log_to("dbrk.log", "  frame %d: %s+0x%llx", i, m ? m->im->name : "?", (unsigned long long)(m ? ra - m->im->base : ra));
                if (next <= fp) break;
                fp = next;
            }
        }
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD64 dr7_value(void) {
    DWORD64 v = 0;
    for (int i = 0; i < g_n; i++)
        v |= (1ull << (2 * i)) | (1ull << (16 + 4 * i)) | (2ull << (18 + 4 * i));   /* local enable, break on write, 8 bytes */
    if (g_exec_host) v |= 1ull << 6;
    if (g_sort_host) v |= 1ull << 4;          /* DR2 local enable, execute */          /* DR3 local enable, execute (RW 00, LEN 00) */
    return v;
}

#define MAXSEEN 4096
static DWORD seen[MAXSEEN];
static int nseen;
static HANDLE first_pass;
static volatile LONG g_armed_gen;      /* mpj_databrk_set bumps g_gen: every thread is armed again */
static int g_vibnode;                         /* MPJ_DBRK=vibnode: the first VibrationNode's list head (hle_watch.c) */

static int was_seen(DWORD tid) {
    for (int i = 0; i < nseen; i++) if (seen[i] == tid) return 1;
    return 0;
}

static DWORD WINAPI arm_loop(void *arg) {
    (void)arg;
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    for (;;) {
        if (g_exec_guest && !g_exec_host) {
            void (*fn)(Ctx *) = mpj_lookup_fn(g_exec_guest);
            if (fn && getenv("MPJ_DBRK_PART")) g_sort_host = (void *)mpj_lookup_fn(MPJ_KEY("f:32ddb9f801f96472"));
            if (fn) { g_exec_host = (void *)fn; mpj_log_to("dbrk.log", "execute trap on 0x%llx (host %p)", (unsigned long long)g_exec_guest, g_exec_host); InterlockedIncrement(&g_gen); }
        }
        LONG gen = g_gen;
        if (gen != g_armed_gen) { nseen = 0; g_armed_gen = gen; }
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te = {.dwSize = sizeof te};
            DWORD tids[1024]; int nt = 0;
            for (BOOL ok = Thread32First(snap, &te); ok && nt < 1024; ok = Thread32Next(snap, &te))
                if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && !was_seen(te.th32ThreadID)) tids[nt++] = te.th32ThreadID;
            CloseHandle(snap);
            int armed = 0;
            for (int i = 0; i < nt; i++) {
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tids[i]);
                if (!h) continue;
                if (SuspendThread(h) != (DWORD)-1) {
                    CONTEXT cx = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
                    if (GetThreadContext(h, &cx)) {
                        DWORD64 *dr[4] = {&cx.Dr0, &cx.Dr1, &cx.Dr2, &cx.Dr3};
                        for (int k = 0; k < g_n; k++) *dr[k] = g_addr[k];
                        cx.Dr3 = (DWORD64)(uintptr_t)g_exec_host;
                        cx.Dr2 = (DWORD64)(uintptr_t)g_sort_host;
                        cx.Dr7 = dr7_value();
                        if (SetThreadContext(h, &cx)) armed++;
                    }
                    ResumeThread(h);
                }
                CloseHandle(h);
                if (nseen < MAXSEEN) seen[nseen++] = tids[i];
            }
            if (armed) mpj_log_to("dbrk.log", "armed %d more threads (%d seen)", armed, nseen);
        }
        SetEvent(first_pass);
        Sleep(50);
    }
    return 0;
}

/* Watch new addresses from now on (on every thread); returns once all threads but the arming one are armed again. */
void mpj_databrk_set(const uint64_t *addr, int n) {
    if (!first_pass) return;
    g_n = 0;
    for (int i = 0; i < n && i < 4; i++) g_addr[g_n++] = addr[i] & ~7ull;
    for (int i = 0; i < g_n; i++) mpj_log_to("dbrk.log", "watching writes to %llx (8 bytes)", (unsigned long long)g_addr[i]);
    ResetEvent(first_pass);
    InterlockedIncrement(&g_gen);
    WaitForSingleObject(first_pass, 5000);
}

int mpj_databrk_vibnode(void) { return g_vibnode; }

void mpj_databrk_init(void) {
    const char *s = getenv("MPJ_DBRK");
    if (!s) s = "";
    int late = getenv("MPJ_NET_DBRK") != NULL;   /* hle_nettrace.c sets its addresses later (mpj_databrk_set) */
    if (!*s && !getenv("MPJ_DBRK_EXEC") && !late) return;
    if (!strcmp(s, "vibnode")) { g_vibnode = 1; s = ""; }
    while (*s && g_n < 4) {
        char *end;
        uint64_t a = strtoull(s, &end, 16);
        if (end == s) break;
        g_addr[g_n++] = a & ~7ull;
        s = *end == ',' ? end + 1 : end;
    }
    { const char *e = getenv("MPJ_DBRK_EXEC"); if (e && *e) g_exec_guest = strtoull(e, NULL, 16); }
    if (!g_n && !g_vibnode && !g_exec_guest && !late) return;
    AddVectoredExceptionHandler(1, on_single_step);
    for (int i = 0; i < g_n; i++) mpj_log_to("dbrk.log", "watching writes to %llx (8 bytes)", (unsigned long long)g_addr[i]);
    first_pass = CreateEventA(NULL, TRUE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, arm_loop, NULL, 0, NULL));
    WaitForSingleObject(first_pass, 5000);              /* this (the boot) thread is armed before guest code runs */
}
