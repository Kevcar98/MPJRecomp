/* SPDX-License-Identifier: GPL-3.0-or-later
 * mpjrt: system layer of the MPJ recomp (internal header). */
#ifndef MPJRT_H
#define MPJRT_H

#include <stdint.h>
#include <stddef.h>
#include "runtime.h"

/* ---------------------------------------------------------------- logging (log.c) */
void mpj_log_open(const char *work_dir);
void mpj_log(const char *fmt, ...);                         /* run/mpj.log and stderr */
void mpj_log_to(const char *file, const char *fmt, ...);    /* run/<file> only */
int mpj_ldn_in_room(void);
/* [mpj] 2026-12-05: the 8-player mode's shared sync data over the ldn link (hle_ldn.c) */
void mpj_ldn_sync_set(uint32_t player, const char *key, const uint8_t *d, size_t n);
int mpj_ldn_sync_get(uint32_t player, const char *key, uint8_t *out, size_t n);
void mpj_ldn_sync_clear(void);
uint32_t mpj_ldn_shared_seed(uint32_t round, uint32_t n);                                   /* [mpj] in a room with others over the ldn link (hle_ldn.c) */
double mpj_save_last(void);                                 /* [mpj] the game's last save (hle_fs.c commit), seconds since the start; -1 none */
double mpj_uptime(void);                                    /* seconds since the process started */
void mpj_log_backtrace(Ctx *c);                             /* guest call chain (frame pointers) to mpj.log */
void mpj_set_hold_flag(volatile long *f);                   /* core.c: guest threads stop at safe points while *f (the PC menu) */
_Noreturn void mpj_fatal(Ctx *c, const char *fmt, ...);
void mpj_exit_begin(void);                                  /* the window was closed: a stop after this is part of the exit */
void mpj_report_threads(const char *why);                   /* every guest thread's wait and position, to mpj.log */     /* report (with guest context if c) and exit */

/* ---------------------------------------------------------------- guest memory (memory.c) */
int mpj_mem_span(uint64_t lo, uint64_t hi, const char *what);       /* map a 64 KiB-aligned span once */
int mpj_mem_map(uint64_t base, uint64_t size, const char *what);   /* reserve + commit, read-write; 0 on success */
int mpj_mem_map_as(uint64_t base, uint64_t size, uint32_t type, uint32_t perm, const char *what);
int mpj_mem_reserve(uint64_t base, uint64_t size, const char *what);   /* reserve only; maps inside it commit pages */
int mpj_mem_unmap(uint64_t base, uint64_t size);                    /* decommit inside a reservation + unrecord */
int mpj_mem_free(uint64_t base, uint64_t size);                     /* release a whole mapping + unrecord its regions */
typedef struct { uint64_t base, size; uint32_t type, perm; const char *what; } MpjRegion;
const MpjRegion *mpj_mem_find(uint64_t addr);                      /* region containing addr, or NULL */
const MpjRegion *mpj_mem_next(uint64_t addr);                      /* first region starting above addr, or NULL */
void mpj_mem_record(uint64_t base, uint64_t size, uint32_t type, uint32_t perm, const char *what);
void mpj_mem_unrecord(uint64_t base);
void mpj_mem_describe_module(uint64_t base, uint64_t ro_off, uint64_t data_off, uint64_t map_size, const char *what);

#define MPJ_HEAP_BASE   0x7400000000ULL
#define MPJ_HEAP_MAX    0x0100000000ULL      /* 4 GiB reserved; committed by svcSetHeapSize */
#define MPJ_STACK_BASE  0x7600000000ULL      /* stack region (svcGetInfo 14/15): thread stacks, svcMapMemory aliases */
#define MPJ_STACK_SIZE  0x0100000000ULL      /* 4 GiB, reserved once, committed page by page */
#define MPJ_TLS_BASE    0x7700000000ULL      /* per-thread 0x200-byte TLS regions */
#define MPJ_ALIAS_BASE  0x1000000000ULL      /* alias region (svcGetInfo 2/3): svcMapPhysicalMemory maps here; host-free */
#define MPJ_ALIAS_SIZE  0x1000000000ULL      /* 64 GiB, reserved at boot */
extern uint64_t mpj_alias_base;                    /* MPJ_ALIAS_BASE, or the next free 64 GiB below the heap (svc.c) */
#define MPJ_NRO_BASE    0x7800000000ULL      /* NRO slots (layout.txt: 0x7800000000 + i x 16 MiB), reserved at boot */
#define MPJ_NRO_SIZE    0x0100000000ULL
int mpj_reserve_guest_regions(void);
#define MPJ_EXIT_REGIONS 75                 /* mpj_run: a guest region was taken by the host at start: try again in a new process */                                /* svc.c: heap, alias, stack, NRO slots */

/* ---------------------------------------------------------------- images (loader.c) */
typedef struct {
    char name[32];
    char kind[4];
    uint64_t base, map_size;
    char ref_sha[65];                 /* from layout.txt (Python reference model) */
    uint8_t *file;                    /* raw file */
    uint8_t *image;                   /* decompressed image at base 0 (text..data end) */
    uint64_t image_size, bss_size;
    uint64_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint64_t mod0, dynamic, eh_hdr_start, eh_hdr_end;
    uint64_t dt[64];                  /* first value of each DT_ tag < 64 */
    uint64_t relr, relrsz;
    uint64_t symtab, strtab, nsym;
    uint64_t init_array, init_count;
    uint8_t *eager;                   /* our reference relocation of the image (not mapped) */
    uint8_t *jump_slot;               /* 1 per 8-byte word that is a JUMP_SLOT target (lazy on hardware) */
    uint8_t *reloc_mark;              /* [M5] 1 per 8-byte word some relocation writes */
    uint8_t file_sha[32];             /* NRO: SHA-256 of the file (what an NRR lists) */
    uint64_t file_size;
} MpjImage;

int mpj_load_layout(const char *work_dir);                         /* reads layout.txt */
MpjImage *mpj_image(const char *name);
MpjImage *mpj_image_at(int i);                                     /* layout order; NULL past the end */
int mpj_load_nso(MpjImage *im, const char *path);                  /* parse + decompress + segment hash check */
int mpj_map_unrelocated(MpjImage *im);                             /* map at base as Horizon's loader does (rtld relocates) */
int mpj_link(MpjImage **scope, int n);                             /* reference relocation into im->eager; check hashes */
int mpj_link_nros(MpjImage **nros, int n);
int mpj_find_nro(const char *dump_dir, const char *name, char *out, size_t n);   /* romfs\nro\**\<name>.nro; 0 = found */
int mpj_load_nros(const char *dump_dir);                           /* all NROs of layout.txt: parse, link in full scope */
MpjImage *mpj_nro_by_sha(const uint8_t sha[32]);
int mpj_nro_loaded(MpjImage *im);                                  /* ldr:ro mapped it: scope + run-time reference */
void mpj_nro_unloaded(MpjImage *im);
int mpj_sha256(const void *data, size_t n, uint8_t out[32]);
int mpj_verify_rtld_relocation(MpjImage **scope, int n);           /* guest memory vs im->eager after rtld ran */
int mpj_lookup_global(const char *name, uint64_t *addr);           /* first definition in boot scope */
const char *mpj_symbol_name(MpjImage *im, uint64_t index);
const char *mpj_symbolize(uint64_t addr, uint64_t *offset_out);    /* nearest exported function, or NULL */

/* ---------------------------------------------------------------- module DLLs (modules.c) */
typedef struct NroResume NroResume;
typedef struct {
    MpjImage *im;
    void *dll;
    const FnEntry *fn_table; int fn_count;
    const DynSym *dyn_syms; int dyn_count;
    const void *resume_table; int resume_count;
    void (**import_cache)(Ctx *);      /* per dyn_sym: resolved target */
    uint64_t *import_addr;
    uint8_t *import_state;             /* 0 unresolved, 1 host, 2 lifted, 3 missing */
    int unmapped;                      /* NRO unloaded by ldr:ro: its code must not run */
    int resume_checked, resume_sorted; /* resume table order, checked at first use (mpj_resume_entry) */
} MpjModule;
int mpj_load_module(MpjModule *m, MpjImage *im, const char *dll_dir);
MpjModule *mpj_module_at(uint64_t addr);
MpjModule *mpj_module_named(const char *name);
void (*mpj_lookup_fn(uint64_t addr))(Ctx *);
void (*mpj_resume_entry(uint64_t lp))(Ctx *, uint64_t);            /* landing pad -> u_<fn>, or NULL (M7d) */

/* ---------------------------------------------------------------- C++ exceptions (eh/: NOTES > M7d) */
void mpj_eh_init(void);                                             /* nnunwind.c: install the unwinder */
void mpj_eh_image(uint64_t base, uint64_t size, const char *name, int loaded);   /* nncxxrt.c: .eh_frame_hdr of an image */

/* ---------------------------------------------------------------- HLE handlers (hle.c) */
typedef void (*HleFn)(Ctx *c);
HleFn mpj_hle_find(const char *name);
int mpj_hle_bind_addresses(void);                                   /* name -> provider address; checks overrides.txt */
HleFn mpj_hle_at(uint64_t addr);
/* Handlers added at run time by other host modules (graphics: mpjgfx.dll). Name handlers must be registered before
 * mpj_hle_bind_addresses (boot does it when it loads mpjgfx.dll). */
void mpj_hle_register(const char *name, HleFn fn);
/* Host function the game receives as a pointer (e.g. from nvnDeviceGetProcAddress): gets an address in
 * [MPJ_HOSTFN_BASE, +MPJ_HOSTFN_MAX*16) that call_indirect routes to fn. Same (name, fn) -> same address. */
#define MPJ_HOSTFN_BASE 0x7A00000000ULL
#define MPJ_HOSTFN_MAX  65536
uint64_t mpj_hostfn_address(const char *name, HleFn fn);
void mpj_name_key(const char *name, char out[24]);      /* the h: key of a symbol name (as the handler tables list it) */
const char *mpj_hostfn_current_name(void);             /* name of the host function running on this thread */
unsigned long long mpj_hostfn_current_calls(void);     /* how often it was called so far (host-function addresses) */
int mpj_hostfn_count(void);
int mpj_hle_call_at(Ctx *c, uint64_t addr);           /* dispatch.c: 1 if addr is a host function */
void mpj_hle_enter(Ctx *c, const char *name, HleFn fn);
const char *mpj_hostfn_info(int i, unsigned long long *calls);

/* ---------------------------------------------------------------- game frames (threads.c) */
void mpj_frame_tick(void);                                  /* graphics layer: the game queued a frame for the window */
void mpj_modreport_loaded(const char *name);                /* modreport.c (M11): one row per nn::ro module, run/modules.csv */
void mpj_modreport_unloaded(const char *name);
void mpj_modreport_end(const char *how);
void mpj_modreport_open(char *buf, size_t cap);
void mpj_hitchprof_frame(long long frame, double ms, double limit, const char *mods);   /* hitchprof.c (test only) */              /* the open nn::ro modules, space separated */                    /* "process end" / "FATAL" / "freeze": rows of the open modules */
int64_t mpj_frame_count(void);                              /* frames queued so far (input layer: frame-timed scripted input) */

/* ---------------------------------------------------------------- threads (threads.c) and kernel (kernel.c) */
enum { MPJ_H_THREAD = 1, MPJ_H_EVENT_W = 2, MPJ_H_EVENT_R = 3, MPJ_H_SESSION = 4, MPJ_H_TMEM = 5 };   /* handle types */
uint32_t mpj_handle_new(int type, void *obj);                       /* kernel.c */
void *mpj_handle_get(uint32_t h, int type);
uint32_t mpj_handle_dup(uint32_t h);                                /* a second handle to the same object (copy handles) */
uint32_t mpj_k_create_event(uint32_t *writable, uint32_t *readable);
uint32_t mpj_k_signal_event(uint32_t h);
uint32_t mpj_k_clear_event(uint32_t h);
void mpj_k_describe_handle(uint32_t h, char *out, size_t n);       /* kind, signalled, maker (thread report) */
uint32_t mpj_k_close_handle(uint32_t h);
typedef struct {                       /* kernel wait state of a guest thread (kernel.c) */
    void *park, *timer;                /* host auto-reset event; high-resolution waitable timer */
    int state, woken, cancel, nh;
    int32_t index;
    uint32_t result, tag;
    uint64_t addr, key, seq;
    uint32_t handles[64];
} MpjKWait;
typedef struct MpjThread {
    Ctx ctx;
    MpjKWait k;
    uint32_t handle;
    uint64_t entry, arg, stack_top;
    int priority, core;
    void *host_thread;
    uint32_t host_tid;
    int started, exited;
    struct MpjThread *next;
    uint64_t tls_ro, tls_rw;        /* this thread's own tpidrro_el0 / tpidr_el0 (fiber.c: t->ctx may run on another thread) */
    int tls_saved;
} MpjThread;
MpjThread *mpj_thread_adopt(int priority);                          /* make the calling host thread a guest thread */
MpjThread *mpj_thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int priority, int core);
MpjThread *mpj_thread_by_handle(uint32_t handle);
MpjThread *mpj_thread_current(void);
int mpj_thread_start(MpjThread *t);
uint64_t mpj_guest_stack(uint64_t size);                           /* allocate a guest stack, returns its top */
uint64_t mpj_tls_alloc(void);                                       /* a zeroed 0x200-byte TLS region */
_Noreturn void mpj_thread_exit(void);
/* core.c: core exclusivity (at most one guest thread per core runs) */
void mpj_core_init(void);
void mpj_core_acquire(void);
void mpj_core_release(void);
void mpj_core_yield(void);
void mpj_core_safepoint(void);
int mpj_core_held(void);

/* ---------------------------------------------------------------- misc */
uint64_t mpj_ticks(void);                                           /* CNTPCT_EL0 at 19.2 MHz */
int mpj_run(const char *dump_dir, const char *work_dir);
extern const char *mpj_work_dir;
extern const char *mpj_dump_dir;
extern char mpj_bin_dir[260];                                      /* lifted module DLLs (work\gen\bin) */

#endif
