/* SPDX-License-Identifier: GPL-3.0-or-later
 * Kernel layer: the supervisor calls (SVC) the lifted SDK makes. Numbers and register conventions from
 * switchbrew's SVC table. Every call is counted in run/svc.log; anything not implemented stops with a report
 * (NOTES > M4 design: IPC and unknown SVCs are where host handlers get added). */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

#define R_OK 0
#define R_INVALID_HANDLE 0xE401
#define R_TIMEOUT 0xEA01

static uint64_t heap_size;
static int heap_reserved;
static SRWLOCK heap_lock = SRWLOCK_INIT;
static volatile LONG svc_counts[0x80];

static const char *svc_name(uint32_t n) {
    static const char *names[0x80] = {
        [0x01] = "SetHeapSize", [0x02] = "SetMemoryPermission", [0x03] = "SetMemoryAttribute", [0x04] = "MapMemory",
        [0x05] = "UnmapMemory", [0x06] = "QueryMemory", [0x07] = "ExitProcess", [0x08] = "CreateThread",
        [0x09] = "StartThread", [0x0A] = "ExitThread", [0x0B] = "SleepThread", [0x0C] = "GetThreadPriority",
        [0x0D] = "SetThreadPriority", [0x0E] = "GetThreadCoreMask", [0x0F] = "SetThreadCoreMask",
        [0x10] = "GetCurrentProcessorNumber", [0x11] = "SignalEvent", [0x12] = "ClearEvent", [0x13] = "MapSharedMemory",
        [0x14] = "UnmapSharedMemory", [0x15] = "CreateTransferMemory", [0x16] = "CloseHandle", [0x17] = "ResetSignal",
        [0x18] = "WaitSynchronization", [0x19] = "CancelSynchronization", [0x1A] = "ArbitrateLock",
        [0x1B] = "ArbitrateUnlock", [0x1C] = "WaitProcessWideKeyAtomic", [0x1D] = "SignalProcessWideKey",
        [0x1E] = "GetSystemTick", [0x1F] = "ConnectToNamedPort", [0x21] = "SendSyncRequest",
        [0x22] = "SendSyncRequestWithUserBuffer", [0x24] = "GetProcessId", [0x25] = "GetThreadId", [0x26] = "Break",
        [0x27] = "OutputDebugString", [0x29] = "GetInfo", [0x2C] = "MapPhysicalMemory", [0x2D] = "UnmapPhysicalMemory",
        [0x2F] = "GetDebugFutureThreadInfo", [0x32] = "SetThreadActivity", [0x33] = "GetThreadContext3",
        [0x34] = "WaitForAddress", [0x35] = "SignalToAddress", [0x36] = "SynchronizePreemptionState", [0x5F] = "FlushProcessDataCache",
    };
    return n < 0x80 && names[n] ? names[n] : "?";
}

static void heap_set(Ctx *c, uint64_t size) {
    AcquireSRWLockExclusive(&heap_lock);
    if (!heap_reserved) {
        if (!VirtualAlloc((void *)(uintptr_t)MPJ_HEAP_BASE, MPJ_HEAP_MAX, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE))
            mpj_fatal(c, "cannot reserve the guest heap at 0x%llx (error %lu)", (unsigned long long)MPJ_HEAP_BASE, GetLastError());
        heap_reserved = 1;
    }
    if (size > MPJ_HEAP_MAX) mpj_fatal(c, "svcSetHeapSize(0x%llx): more than the reserved 0x%llx", (unsigned long long)size,
                                       (unsigned long long)MPJ_HEAP_MAX);
    if (size > heap_size && !VirtualAlloc((void *)(uintptr_t)(MPJ_HEAP_BASE + heap_size), size - heap_size, MEM_COMMIT, PAGE_READWRITE))
        mpj_fatal(c, "svcSetHeapSize(0x%llx): commit failed (error %lu)", (unsigned long long)size, GetLastError());
    if (size < heap_size) VirtualFree((void *)(uintptr_t)(MPJ_HEAP_BASE + size), heap_size - size, MEM_DECOMMIT);
    heap_size = size;
    ReleaseSRWLockExclusive(&heap_lock);
    mpj_log("svc: SetHeapSize(0x%llx) -> heap at 0x%llx", (unsigned long long)size, (unsigned long long)MPJ_HEAP_BASE);
}

/* svcQueryMemory: MemoryInfo { u64 addr, size; u32 type, attr, perm, ipc_refcount, device_refcount, pad; } */
static void query_memory(uint64_t out, uint64_t addr) {
    uint64_t base, size; uint32_t type, perm;
    const MpjRegion *r = mpj_mem_find(addr);
    if (heap_size && addr >= MPJ_HEAP_BASE && addr < MPJ_HEAP_BASE + heap_size) {
        base = MPJ_HEAP_BASE; size = heap_size; type = 5; perm = 3;            /* Heap, RW */
    } else if (r) {
        base = r->base; size = r->size; type = r->type; perm = r->perm;
    } else {                                                                    /* free gap up to the next region */
        const MpjRegion *n = mpj_mem_next(addr);
        base = addr & ~0xFFFull;
        size = (n ? n->base : 0x8000000000ull) - base;
        type = 0; perm = 0;
    }
    uint8_t *o = (uint8_t *)(uintptr_t)out;
    memset(o, 0, 0x28);
    memcpy(o, &base, 8); memcpy(o + 8, &size, 8); memcpy(o + 16, &type, 4); memcpy(o + 24, &perm, 4);
}

static uint64_t get_info(Ctx *c, uint32_t id0, uint32_t handle, uint64_t id1) {
    (void)handle;
    switch (id0) {
    case 0: return 0x7;                              /* CoreMask: cores 0-2 (npdm) */
    case 1: return 0xFFFFFFFFF0000000ull;            /* PriorityMask: 28-59 */
    case 2: return mpj_alias_base;                   /* AliasRegionAddress */
    case 3: return MPJ_ALIAS_SIZE;                   /* AliasRegionSize */
    case 4: return MPJ_HEAP_BASE;                    /* HeapRegionAddress */
    case 5: return MPJ_HEAP_MAX;                     /* HeapRegionSize */
    case 6: return 0xCD500000ull;                    /* TotalMemorySize (application pool, 3285 MiB) */
    case 7: return heap_size + 0x08000000ull;        /* UsedMemorySize (rough) */
    case 8: return 0;                                /* DebuggerAttached */
    case 9: return 0;                                /* ResourceLimit handle */
    case 10: return 0;                               /* IdleTickCount */
    case 11: return 0x6D706A0000000000ull ^ (id1 * 0x9E3779B97F4A7C15ull) ^ mpj_ticks();   /* RandomEntropy */
    case 12: return 0x0008000000ull;                 /* AslrRegionAddress */
    case 13: return 0x7FF8000000ull;                 /* AslrRegionSize */
    case 14: return MPJ_STACK_BASE;                  /* StackRegionAddress */
    case 15: return MPJ_STACK_SIZE;                  /* StackRegionSize */
    case 16: return 0x01000000ull;                   /* SystemResourceSizeTotal (npdm: 16 MiB) */
    case 17: return 0;                               /* SystemResourceSizeUsed */
    case 18: return 0x0100965017338000ull;           /* ProgramId (npdm) */
    case 20: return 0;                               /* UserExceptionContextAddress */
    case 21: return 0xCD500000ull - 0x01000000ull;   /* TotalNonSystemMemorySize */
    case 22: return heap_size;                       /* UsedNonSystemMemorySize */
    case 23: return 1;                               /* IsApplication */
    }
    mpj_fatal(c, "svcGetInfo(%u, 0x%x, %llu): info type not implemented", id0, handle, (unsigned long long)id1);
}

/* svcMapPhysicalMemory / svcUnmapPhysicalMemory: back [addr, addr+size) in the alias region with memory. */
static int alias_reserved;
uint64_t mpj_alias_base;                           /* where the alias region is (svcGetInfo 2/3) */
/* Boot reserves the guest's big regions before the host reads any file: a host allocation once landed in the alias
 * region (error 487 at the first svcMapPhysicalMemory). Commits happen inside these reservations later. */
/* The heap and alias regions are reserved with MEM_WRITE_WATCH: the graphics layer (Witch Time, nvn_gl.c) asks GetWriteWatch
 * which pages the game wrote, to keep unchanged vertex buffers on the GPU and to skip re-checking unchanged textures; without
 * it every vertex stream went through the copy ring each frame (38 MB per frame in Kaboom Training). */
int mpj_reserve_guest_regions(void) {
    if (!VirtualAlloc((void *)(uintptr_t)MPJ_HEAP_BASE, MPJ_HEAP_MAX, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE)) {
        mpj_log("cannot reserve the heap region at 0x%llx (error %lu)", (unsigned long long)MPJ_HEAP_BASE, GetLastError()); return -1;
    }
    heap_reserved = 1;
    /* the alias region moves when something of the host's already sits at the default (error 487, seen 2 of 4 runs on
     * 2026-11-20: start-up allocations are placed at random); the game asks for its place (svcGetInfo 2) */
    for (uint64_t a = MPJ_ALIAS_BASE; a + MPJ_ALIAS_SIZE <= MPJ_HEAP_BASE; a += MPJ_ALIAS_SIZE)
        if (VirtualAlloc((void *)(uintptr_t)a, MPJ_ALIAS_SIZE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE)) { mpj_alias_base = a; break; }
    if (!mpj_alias_base) { mpj_log("cannot reserve an alias region of 0x%llx bytes below 0x%llx (error %lu)", (unsigned long long)MPJ_ALIAS_SIZE, (unsigned long long)MPJ_HEAP_BASE, GetLastError()); return -1; }
    if (mpj_alias_base != MPJ_ALIAS_BASE) mpj_log("alias region at 0x%llx (0x%llx was taken)", (unsigned long long)mpj_alias_base, (unsigned long long)MPJ_ALIAS_BASE);
    alias_reserved = 1;
    int mpj_stack_region_ready(void);
    if (!mpj_stack_region_ready()) return -1;
    if (mpj_mem_reserve(MPJ_NRO_BASE, MPJ_NRO_SIZE, "NRO slots")) return -1;
    return 0;
}
static SRWLOCK alias_lock = SRWLOCK_INIT;
static uint32_t map_physical(Ctx *c, uint64_t addr, uint64_t size, int map) {
    if ((addr | size) & 0xFFF || addr < mpj_alias_base || addr + size > mpj_alias_base + MPJ_ALIAS_SIZE) {
        mpj_log("svc: %sMapPhysicalMemory(0x%llx, 0x%llx) outside the alias region", map ? "" : "Un",
                (unsigned long long)addr, (unsigned long long)size);
        return 0xD401;                                   /* InvalidMemoryRegion */
    }
    AcquireSRWLockExclusive(&alias_lock);
    if (!alias_reserved) {
        if (!VirtualAlloc((void *)(uintptr_t)mpj_alias_base, MPJ_ALIAS_SIZE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE))
            mpj_fatal(c, "cannot reserve the alias region at 0x%llx (error %lu)", (unsigned long long)mpj_alias_base, GetLastError());
        alias_reserved = 1;
    }
    ReleaseSRWLockExclusive(&alias_lock);
    if (map) {
        if (!VirtualAlloc((void *)(uintptr_t)addr, size, MEM_COMMIT, PAGE_READWRITE))
            mpj_fatal(c, "svcMapPhysicalMemory(0x%llx, 0x%llx): commit failed (error %lu)", (unsigned long long)addr,
                      (unsigned long long)size, GetLastError());
        mpj_mem_record(addr, size, 5, 3, "physical");    /* shows as heap-like, RW, to svcQueryMemory */
    } else {
        VirtualFree((void *)(uintptr_t)addr, size, MEM_DECOMMIT);
        mpj_mem_unrecord(addr);
    }
    mpj_log_to("svc.log", "%sMapPhysicalMemory 0x%llx +0x%llx", map ? "" : "Un", (unsigned long long)addr, (unsigned long long)size);
    return R_OK;
}

/* kernel.c */
uint32_t mpj_k_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag);
uint32_t mpj_k_arbitrate_unlock(uint64_t addr);
uint32_t mpj_k_wait_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns);
uint32_t mpj_k_signal_key(uint64_t key, int32_t count);
uint32_t mpj_k_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns);
uint32_t mpj_k_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count);
uint32_t mpj_k_create_event(uint32_t *writable, uint32_t *readable);
uint32_t mpj_k_signal_event(uint32_t h);
uint32_t mpj_k_clear_event(uint32_t h);
uint32_t mpj_k_reset_signal(uint32_t h);
uint32_t mpj_k_wait_sync(const uint32_t *handles, int32_t n, int64_t timeout_ns, int32_t *index);
uint32_t mpj_k_cancel_sync(uint32_t h);
uint32_t mpj_k_close_handle(uint32_t h);
void mpj_k_sleep(int64_t ns);

/* svcMapMemory(dst x0, src x1, size x2) / svcUnmapMemory: Horizon makes the source inaccessible while the alias exists,
 * so copying it in at map and back at unmap is exact. The destination must be free, page-aligned, in the stack region. */
#define R_INVALID_MEM_REGION 0xD601u
#define R_INVALID_SIZE       0xCA01u
#define R_INVALID_ADDR       0xCC01u
typedef struct { uint64_t dst, src, size; } Alias;
static Alias aliases[4096];
static int naliases;
static SRWLOCK alias_map_lock = SRWLOCK_INIT;

static uint32_t map_memory(uint64_t dst, uint64_t src, uint64_t size, int map) {
    if ((dst | src) & 0xFFF) return R_INVALID_ADDR;
    if (!size || (size & 0xFFF)) return R_INVALID_SIZE;
    if (dst < MPJ_STACK_BASE || dst + size > MPJ_STACK_BASE + MPJ_STACK_SIZE) return R_INVALID_MEM_REGION;
    int mpj_stack_region_ready(void);                 /* threads.c */
    if (!mpj_stack_region_ready()) return 0xD001u;
    uint32_t r = R_OK;
    AcquireSRWLockExclusive(&alias_map_lock);
    if (map) {
        const MpjRegion *d = mpj_mem_find(dst), *n = mpj_mem_next(dst);
        if (d || (n && n->base < dst + size) || naliases >= 4096) r = 0xD401u;       /* InvalidCurrentMemory: not free */
        else if (mpj_mem_map_as(dst, size, 0x0B, 3, "stack alias")) r = 0xD001u;     /* OutOfResource */
        else {
            memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)src, size);
            aliases[naliases++] = (Alias){dst, src, size};
        }
    } else {
        int i;
        for (i = 0; i < naliases; i++)
            if (aliases[i].dst == dst && aliases[i].src == src && aliases[i].size == size) break;
        if (i == naliases) r = 0xD401u;
        else {
            memcpy((void *)(uintptr_t)src, (const void *)(uintptr_t)dst, size);
            mpj_mem_unmap(dst, size);
            aliases[i] = aliases[--naliases];
        }
    }
    ReleaseSRWLockExclusive(&alias_map_lock);
    mpj_log_to("svc.log", "%s 0x%llx <- 0x%llx +0x%llx: 0x%x", map ? "MapMemory" : "UnmapMemory", (unsigned long long)dst,
               (unsigned long long)src, (unsigned long long)size, r);
    return r;
}

void guest_svc(Ctx *c, uint32_t n) {
    mpj_core_safepoint();                             /* core.c: a higher-priority thread of this core may run first */
    if (n < 0x80 && InterlockedIncrement(&svc_counts[n]) == 1)
        mpj_log_to("svc.log", "first svc 0x%02x %s (from function 0x%llx)", n, svc_name(n), (unsigned long long)c->fn);
    switch (n) {
    case 0x01: heap_set(c, c->x[1]); c->x[0] = R_OK; c->x[1] = MPJ_HEAP_BASE; return;
    case 0x06: query_memory(c->x[0], c->x[2]); c->x[0] = R_OK; c->x[1] = 0; return;
    case 0x08: {                                      /* CreateThread(entry x1, arg x2, stack top x3, prio w4, core w5) */
        MpjThread *t = mpj_thread_new(c->x[1], c->x[2], c->x[3], (int)(uint32_t)c->x[4], (int)(int32_t)c->x[5]);
        if (!t) mpj_fatal(c, "svcCreateThread: out of TLS slots");
        mpj_log_to("threads_core.log", "thread 0x%x: core %d, priority %d", t->handle, t->core, t->priority);
        c->x[0] = R_OK; c->x[1] = t->handle;
        return;
    }
    case 0x09: {
        MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[0]);
        if (!t) { c->x[0] = R_INVALID_HANDLE; return; }
        c->x[0] = mpj_thread_start(t) ? 0xCE01 : R_OK;
        return;
    }
    case 0x0A: mpj_thread_exit();
    case 0x0B: mpj_k_sleep((int64_t)c->x[0]); return;
    case 0x0C: { MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[1]); c->x[0] = R_OK; c->x[1] = t ? t->priority : 44; return; }
    case 0x0D: { MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[0]); if (t) t->priority = (int)c->x[1]; c->x[0] = R_OK; return; }
    /* Cores (2026-11-23): each thread reports its own ideal core (CreateThread / SetThreadCoreMask; -2 = the process
     * default, core 0). Before, every thread was on core 0, so all workers shared the game's per-core data at once. */
    case 0x0E: { MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[2]); c->x[0] = R_OK; c->x[1] = (uint32_t)(t && t->core >= 0 ? t->core : 0); c->x[2] = 0x7; return; }
    case 0x0F: {                                      /* SetThreadCoreMask(handle w0, ideal core w1, mask x2) */
        MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[0]);
        int32_t ideal = (int32_t)c->x[1];
        if (t && ideal >= 0 && ideal <= 3) t->core = ideal;
        else if (t && ideal == -3) t->core = 0;       /* the process default */
        c->x[0] = R_OK; return;
    }
    case 0x10: { MpjThread *t = mpj_thread_current(); c->x[0] = (uint32_t)(t && t->core >= 0 && t->core <= 3 ? t->core : 0); return; }
    case 0x04: c->x[0] = map_memory(c->x[0], c->x[1], c->x[2], 1); return;
    case 0x05: c->x[0] = map_memory(c->x[0], c->x[1], c->x[2], 0); return;
    case 0x11: c->x[0] = mpj_k_signal_event((uint32_t)c->x[0]); return;
    case 0x12: c->x[0] = mpj_k_clear_event((uint32_t)c->x[0]); return;
    case 0x16: c->x[0] = mpj_k_close_handle((uint32_t)c->x[0]); return;
    case 0x15: {                                      /* CreateTransferMemory(addr x1, size x2, perm w3) -> handle w1 */
        uint64_t *tm = malloc(2 * sizeof *tm);
        tm[0] = c->x[1]; tm[1] = c->x[2];
        c->x[1] = mpj_handle_new(MPJ_H_TMEM, tm);
        c->x[0] = R_OK;
        return;
    }
    case 0x1F: {                                      /* ConnectToNamedPort(name x1) -> session w1 */
        uint32_t mpj_ipc_connect_port(Ctx *c, const char *name, uint32_t *out);
        uint32_t h = 0;
        c->x[0] = mpj_ipc_connect_port(c, (const char *)(uintptr_t)c->x[1], &h);
        c->x[1] = h;
        return;
    }
    case 0x21: {                                      /* SendSyncRequest(session w0): message in the thread's TLS */
        uint32_t mpj_ipc_request(Ctx *c, uint32_t session, uint8_t *msg, size_t size);
        c->x[0] = mpj_ipc_request(c, (uint32_t)c->x[0], (uint8_t *)(uintptr_t)c->tpidrro, 0x100);
        return;
    }
    case 0x22: {                                      /* SendSyncRequestWithUserBuffer(buffer x0, size x1, session w2) */
        uint32_t mpj_ipc_request(Ctx *c, uint32_t session, uint8_t *msg, size_t size);
        c->x[0] = mpj_ipc_request(c, (uint32_t)c->x[2], (uint8_t *)(uintptr_t)c->x[0], (size_t)c->x[1]);
        return;
    }
    case 0x17: c->x[0] = mpj_k_reset_signal((uint32_t)c->x[0]); return;
    case 0x18: {                                      /* WaitSynchronization(handles x1, count w2, timeout x3) -> index w1 */
        int32_t n = (int32_t)c->x[2], idx = -1;
        uint32_t hs[64];
        if (n > 0 && n <= 64) memcpy(hs, (const void *)(uintptr_t)c->x[1], (size_t)n * 4);
        c->x[0] = mpj_k_wait_sync(hs, n, (int64_t)c->x[3], &idx);
        c->x[1] = (uint32_t)idx;
        return;
    }
    case 0x19: c->x[0] = mpj_k_cancel_sync((uint32_t)c->x[0]); return;
    case 0x1A: c->x[0] = mpj_k_arbitrate_lock((uint32_t)c->x[0], c->x[1], (uint32_t)c->x[2]); return;
    case 0x1B: c->x[0] = mpj_k_arbitrate_unlock(c->x[0]); return;
    case 0x1C: c->x[0] = mpj_k_wait_key(c->x[0], c->x[1], (uint32_t)c->x[2], (int64_t)c->x[3]); return;
    case 0x1D: c->x[0] = mpj_k_signal_key(c->x[0], (int32_t)c->x[1]); return;
    case 0x34: c->x[0] = mpj_k_wait_for_address(c->x[0], (uint32_t)c->x[1], (int32_t)c->x[2], (int64_t)c->x[3]); return;
    case 0x35: c->x[0] = mpj_k_signal_to_address(c->x[0], (uint32_t)c->x[1], (int32_t)c->x[2], (int32_t)c->x[3]); return;
    case 0x45: {                                      /* CreateEvent -> writable w1, readable w2 */
        uint32_t w, r;
        c->x[0] = mpj_k_create_event(&w, &r);
        c->x[1] = w; c->x[2] = r;
        return;
    }
    case 0x1E: c->x[0] = mpj_ticks(); return;
    case 0x25: { MpjThread *t = mpj_thread_by_handle((uint32_t)c->x[1]); c->x[0] = t ? R_OK : R_INVALID_HANDLE; c->x[1] = t ? t->handle : 0; return; }
    case 0x26:
        if (c->x[0] & 0x80000000u) {              /* notification only (bit 31): 3 PreLoadDll, 4 PostLoadDll, ... - returns
                                                     when no debugger is attached (nn::ro announces every module load) */
            mpj_log_to("svc.log", "svcBreak notification: reason %llu, 0x%llx +0x%llx", (unsigned long long)(c->x[0] & 0x7FFFFFFF),
                       (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
            c->x[0] = R_OK;
            return;
        }
        mpj_fatal(c, "svcBreak(reason 0x%llx, 0x%llx, 0x%llx): the game stopped itself", (unsigned long long)c->x[0],
                         (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
    case 0x27: {
        char buf[1024];
        size_t len = c->x[1] < sizeof buf - 1 ? (size_t)c->x[1] : sizeof buf - 1;
        memcpy(buf, (void *)(uintptr_t)c->x[0], len); buf[len] = 0;
        mpj_log_to("guest_debug.log", "%s", buf);
        c->x[0] = R_OK;
        return;
    }
    case 0x29: c->x[1] = get_info(c, (uint32_t)c->x[1], (uint32_t)c->x[2], c->x[3]); c->x[0] = R_OK; return;
    case 0x02:                                        /* SetMemoryPermission(addr x0, size x1, perm w2): guest memory stays RW */
        mpj_log_to("svc.log", "SetMemoryPermission 0x%llx +0x%llx perm %u (recorded only)", (unsigned long long)c->x[0],
                   (unsigned long long)c->x[1], (unsigned)c->x[2]);
        c->x[0] = R_OK; return;
    case 0x03: c->x[0] = R_OK; return;                /* SetMemoryAttribute: caching attributes, nothing to do */
    case 0x2C: c->x[0] = map_physical(c, c->x[0], c->x[1], 1); return;
    case 0x2D: c->x[0] = map_physical(c, c->x[0], c->x[1], 0); return;
    case 0x36: return;
    }
    mpj_fatal(c, "svc 0x%02x (%s) not implemented%s", n, svc_name(n),
              n == 0x1F || n == 0x21 || n == 0x22 ? " - IPC: the import that led here needs a host handler" : "");
}
