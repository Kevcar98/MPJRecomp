/* SPDX-License-Identifier: GPL-3.0-or-later
 * Guest memory: identity-mapped regions at fixed guest addresses (a guest pointer is a host pointer). */
#include <windows.h>
#include <string.h>
#include "mpjrt.h"

#define MAX_REGIONS 8192
static MpjRegion regions[MAX_REGIONS];
static int nregions;
static SRWLOCK lock = SRWLOCK_INIT;

/* Windows starts allocations only on 64 KiB boundaries, but Horizon packs modules page by page (rtld ends at
 * main's base, subsdk0/sdk follow without gaps). mpj_mem_span maps one 64 KiB-aligned span up front; regions
 * inside it are then only recorded. */
static uint64_t span_lo, span_hi;

int mpj_mem_span(uint64_t lo, uint64_t hi, const char *what) {
    lo &= ~0xFFFFull;
    hi = (hi + 0xFFFF) & ~0xFFFFull;
    void *p = VirtualAlloc((void *)(uintptr_t)lo, hi - lo, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p != (void *)(uintptr_t)lo) {
        mpj_log("guest memory: cannot map %s span 0x%llx-0x%llx: Windows error %lu", what, (unsigned long long)lo,
                (unsigned long long)hi, GetLastError());
        return -1;
    }
    span_lo = lo; span_hi = hi;
    mpj_log_to("memory.log", "span %-11s 0x%011llx-0x%011llx", what, (unsigned long long)lo, (unsigned long long)hi);
    return 0;
}

/* reservations made with mpj_mem_reserve: maps inside them only commit pages (4 KiB granularity) */
typedef struct { uint64_t lo, hi; } Reservation;
static Reservation resv[8];
static int nresv;

int mpj_mem_reserve(uint64_t base, uint64_t size, const char *what) {
    void *p = VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE, PAGE_NOACCESS);
    if (p != (void *)(uintptr_t)base || nresv >= 8) {
        mpj_log("guest memory: cannot reserve %s at 0x%llx (+0x%llx): Windows error %lu", what, (unsigned long long)base,
                (unsigned long long)size, GetLastError());
        return -1;
    }
    resv[nresv++] = (Reservation){base, base + size};
    mpj_log_to("memory.log", "reserve %-8s 0x%011llx +0x%llx", what, (unsigned long long)base, (unsigned long long)size);
    return 0;
}
static int in_reservation(uint64_t base, uint64_t size) {
    for (int i = 0; i < nresv; i++)
        if (base >= resv[i].lo && base + size <= resv[i].hi) return 1;
    return 0;
}

int mpj_mem_unmap(uint64_t base, uint64_t size) {
    size = (size + 0xFFF) & ~0xFFFull;
    if (!in_reservation(base, size) || !VirtualFree((void *)(uintptr_t)base, size, MEM_DECOMMIT)) return -1;
    mpj_mem_unrecord(base);
    mpj_log_to("memory.log", "unmap        0x%011llx +0x%llx", (unsigned long long)base, (unsigned long long)size);
    return 0;
}

int mpj_mem_map(uint64_t base, uint64_t size, const char *what) { return mpj_mem_map_as(base, size, 3, 3, what); }

int mpj_mem_map_as(uint64_t base, uint64_t size, uint32_t type, uint32_t perm, const char *what) {
    size = (size + 0xFFF) & ~0xFFFull;
    int inside = base >= span_lo && base + size <= span_hi && span_hi;
    void *p = inside ? (void *)(uintptr_t)base
            : in_reservation(base, size) ? VirtualAlloc((void *)(uintptr_t)base, size, MEM_COMMIT, PAGE_READWRITE)
                                         : VirtualAlloc((void *)(uintptr_t)base, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p != (void *)(uintptr_t)base) {
        mpj_log("guest memory: cannot map %s at 0x%llx (+0x%llx): Windows error %lu", what,
                (unsigned long long)base, (unsigned long long)size, GetLastError());
        return -1;
    }
    AcquireSRWLockExclusive(&lock);
    int i = nregions++;
    while (i > 0 && regions[i - 1].base > base) { regions[i] = regions[i - 1]; i--; }
    regions[i] = (MpjRegion){base, size, type, perm, what};
    ReleaseSRWLockExclusive(&lock);
    mpj_log_to("memory.log", "map %-12s 0x%011llx +0x%llx", what, (unsigned long long)base, (unsigned long long)size);
    return 0;
}

/* Describe a module the way Horizon maps it: text CodeStatic R-X, ro CodeStatic R, data+bss CodeMutable RW.
 * rtld walks these with svcQueryMemory to find the modules. Replaces the single region mpj_mem_map recorded. */
void mpj_mem_describe_module(uint64_t base, uint64_t ro_off, uint64_t data_off, uint64_t map_size, const char *what) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < nregions; i++)
        if (regions[i].base == base) {
            MpjRegion seg[3] = {{base, ro_off, 3, 5, what}, {base + ro_off, data_off - ro_off, 3, 1, what},
                                {base + data_off, map_size - data_off, 4, 3, what}};
            if (nregions + 2 > MAX_REGIONS) break;
            memmove(&regions[i + 3], &regions[i + 1], (nregions - i - 1) * sizeof *regions);
            memcpy(&regions[i], seg, sizeof seg);
            nregions += 2;
            break;
        }
    ReleaseSRWLockExclusive(&lock);
}

const MpjRegion *mpj_mem_find(uint64_t addr) {
    const MpjRegion *r = NULL;
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < nregions; i++)
        if (addr >= regions[i].base && addr < regions[i].base + regions[i].size) { r = &regions[i]; break; }
    ReleaseSRWLockShared(&lock);
    return r;
}

const MpjRegion *mpj_mem_next(uint64_t addr) {
    const MpjRegion *r = NULL;
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < nregions; i++)
        if (regions[i].base > addr) { r = &regions[i]; break; }
    ReleaseSRWLockShared(&lock);
    return r;
}

/* Record a region without allocating it (the caller committed the memory itself). */
void mpj_mem_record(uint64_t base, uint64_t size, uint32_t type, uint32_t perm, const char *what) {
    AcquireSRWLockExclusive(&lock);
    if (nregions < MAX_REGIONS) {
        int i = nregions++;
        while (i > 0 && regions[i - 1].base > base) { regions[i] = regions[i - 1]; i--; }
        regions[i] = (MpjRegion){base, size, type, perm, what};
    }
    ReleaseSRWLockExclusive(&lock);
}

void mpj_mem_unrecord(uint64_t base) {
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < nregions; i++)
        if (regions[i].base == base) {
            memmove(&regions[i], &regions[i + 1], (nregions - i - 1) * sizeof *regions);
            nregions--;
            break;
        }
    ReleaseSRWLockExclusive(&lock);
}

/* Release a mapping made with mpj_mem_map outside any reservation, and forget every region recorded inside it. */
int mpj_mem_free(uint64_t base, uint64_t size) {
    if (in_reservation(base, size) ? !VirtualFree((void *)(uintptr_t)base, (size + 0xFFF) & ~0xFFFull, MEM_DECOMMIT)
                                   : !VirtualFree((void *)(uintptr_t)base, 0, MEM_RELEASE)) return -1;
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < nregions;)
        if (regions[i].base >= base && regions[i].base < base + size) {
            memmove(&regions[i], &regions[i + 1], (nregions - i - 1) * sizeof *regions);
            nregions--;
        } else i++;
    ReleaseSRWLockExclusive(&lock);
    mpj_log_to("memory.log", "free         0x%011llx +0x%llx", (unsigned long long)base, (unsigned long long)size);
    return 0;
}
