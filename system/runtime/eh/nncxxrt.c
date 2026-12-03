/* SPDX-License-Identifier: GPL-3.0-or-later
 * C++ exception RUNTIME (interface and flow: system/include/eh_runtime.h).
 * Ported from Witch Time runtime/nncxxrt.c @ f8b24aa6fdfeaf572c127d3c3af120f79edf9ad5 (GPL-3.0), the exception part
 * only. Changes for this project are marked [mpj]; the main ones (NOTES > M7d design):
 *   - [mpj] Witch Time replaces the whole C++ runtime library with host tables. Here the SDK's libc++ / libc++abi stay
 *     lifted; only the exception family is replaced (system/hle/overrides.txt), as one family, so no exception object
 *     ever passes between the lifted libc++abi and this runtime. Removed: guard variables, the standard exception classes
 *     and their vtables / typeinfo objects, iostream errors, __dynamic_cast, the libc++ __throw_* helpers (all lifted).
 *   - [mpj] RTTI kinds are recognised by the SDK's own __cxxabiv1 vtables (guest symbols), not host tables.
 *   - [mpj] added: exception_ptr support (current / rethrow primary exception, reference counts, dependent exceptions),
 *     __cxa_get_exception_ptr, __cxa_current_exception_type, uncaught counts, _Unwind_RaiseException / _Unwind_DeleteException.
 *   - [mpj] readable checks are plain VirtualQuery (Witch Time's per-thread record of game memory is left out for now).
 *   - [mpj] the first 200 throws are logged to run/cxx.log (type, thrower). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <malloc.h>
#include <windows.h>
#include "mpjrt.h"
#include "hle.h"
#include "eh_runtime.h"
#include "eh_compat.h"

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define P64(p) ((uint64_t)(uintptr_t)(p))

/* ---------------------------------------------------------------- small helpers */
int cxxrt_readable(uint64_t p, size_t n) {            /* [mpj] VirtualQuery every time */
    MEMORY_BASIC_INFORMATION mi;
    if (p < 0x10000) return 0;
    if (!VirtualQuery((void *)(uintptr_t)p, &mi, sizeof mi)) return 0;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    return p + n <= (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize;
}
/* Calls guest code at addr with up to three arguments; returns x0. */
uint64_t cxxrt_call(Ctx *c, uint64_t addr, uint64_t a0, uint64_t a1, uint64_t a2) {
    uint64_t lr = c->x[30];
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2;
    call_guest(c, addr);
    c->x[30] = lr;
    return c->x[0];
}
void cxxrt_print_guest_stack(void) {
    CONTEXT ctx;
    RtlCaptureContext(&ctx);
    trace_printf("guest call stack (innermost first, from the host stack):");
    uint64_t last = 0;
    for (int depth = 0, shown = 0; depth < 600 && shown < 48; depth++) {
        uint64_t g = guest_function_of(ctx.Rip);
        if (g && g != last) {
            uint64_t off = 0;
            const char *n = mpj_symbolize(g, &off);                     /* [mpj] names where the module exports one */
            trace_printf("  0x%llx %s%s", (unsigned long long)g, n ? n : "", n && off ? "+?" : "");
            shown++; last = g;
        }
        DWORD64 base;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
        if (!rf) break;
        void *hd; DWORD64 est;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &est, NULL);
        if (!ctx.Rip) break;
    }
}

/* ---------------------------------------------------------------- RTTI
 * [sdk] typeinfo objects: { vptr = <kind table> + 0x10, const char *name } ; __si_class_type_info adds { base } ;
 * __vmi_class_type_info adds { u32 flags, u32 base_count, { base, long offset_flags }[] } with offset = offset_flags >> 8,
 * bit 0 = virtual (then the offset indexes the vtable), bit 1 = public. The kind is recognised by the vptr.
 * [mpj] the vptrs are those of the SDK's own __cxxabiv1 vtables (looked up once, or set by eh_set_typeinfo_vtables). */
static uint64_t g_vp_class, g_vp_si, g_vp_vmi, g_ti_exception;
static volatile LONG g_rtti_ready;
void eh_set_typeinfo_vtables(uint64_t class_vptr, uint64_t si_vptr, uint64_t vmi_vptr, uint64_t ti_std_exception) {
    g_vp_class = class_vptr; g_vp_si = si_vptr; g_vp_vmi = vmi_vptr; g_ti_exception = ti_std_exception;
    g_rtti_ready = 1;
}
static void rtti_init(void) {
    if (g_rtti_ready) return;
    uint64_t a;
    g_vp_class = mpj_lookup_global("_ZTVN10__cxxabiv117__class_type_infoE", &a) ? a + 0x10 : 0;
    g_vp_si = mpj_lookup_global("_ZTVN10__cxxabiv120__si_class_type_infoE", &a) ? a + 0x10 : 0;
    g_vp_vmi = mpj_lookup_global("_ZTVN10__cxxabiv121__vmi_class_type_infoE", &a) ? a + 0x10 : 0;
    g_ti_exception = mpj_lookup_global("_ZTISt9exception", &a) ? a : 0;
    if (!g_vp_class || !g_vp_si || !g_vp_vmi) mpj_log("nncxxrt: the sdk's __cxxabiv1 vtables were not found (catch by base class will not match)");
    g_rtti_ready = 1;
}
enum { TI_OTHER, TI_CLASS, TI_SI, TI_VMI };
static int ti_kind(uint64_t ti) {
    if (!cxxrt_readable(ti, 16)) return TI_OTHER;
    rtti_init();
    uint64_t v = rd64(ti);
    return v && v == g_vp_class ? TI_CLASS : v && v == g_vp_si ? TI_SI : v && v == g_vp_vmi ? TI_VMI : TI_OTHER;
}
const char *cxxrt_type_name(uint64_t ti) {
    if (!cxxrt_readable(ti, 16)) return "?";
    uint64_t n = rd64(ti + 8) & 0x7fffffffffffffffull;       /* the top bit marks a non-unique name */
    return cxxrt_readable(n, 2) ? (const char *)(uintptr_t)n : "?";
}
static int ti_same(uint64_t a, uint64_t b) { return a == b || (a && b && strcmp(cxxrt_type_name(a), cxxrt_type_name(b)) == 0); }
/* Collects the addresses of every `target` sub-object inside the object of dynamic type `ti` at `addr`. */
static void ti_collect(uint64_t ti, uint64_t addr, uint64_t target, uint64_t *out, int *n, int max, int depth) {
    if (depth > 16) return;
    if (ti_same(ti, target)) {
        for (int i = 0; i < *n; i++) if (out[i] == addr) return;      /* a shared virtual base is one sub-object */
        if (*n < max) out[(*n)++] = addr;
        return;
    }
    int kind = ti_kind(ti);
    if (kind == TI_SI) ti_collect(rd64(ti + 16), addr, target, out, n, max, depth + 1);
    else if (kind == TI_VMI) {
        uint32_t count = rd32(ti + 20);
        for (uint32_t i = 0; i < count && i < 64; i++) {
            uint64_t base = rd64(ti + 24 + 16ull * i);
            int64_t of = (int64_t)rd64(ti + 32 + 16ull * i), off = of >> 8;
            if (of & 1) {                                              /* virtual base: its offset is in the vtable */
                if (!cxxrt_readable(addr, 8) || !cxxrt_readable(rd64(addr) + (uint64_t)off, 8)) continue;
                off = (int64_t)rd64(rd64(addr) + (uint64_t)off);
            }
            ti_collect(base, addr + (uint64_t)off, target, out, n, max, depth + 1);
        }
    }
}
/* Address of the unique `target` base of an object, or 0. */
static uint64_t ti_upcast(uint64_t ti, uint64_t obj, uint64_t target) {
    uint64_t found[8];
    int n = 0;
    ti_collect(ti, obj, target, found, &n, 8, 0);
    return n == 1 ? found[0] : 0;
}

/* ---------------------------------------------------------------- exception objects
 * [sdk] the header in front of a thrown object is libc++abi's __cxa_exception, 0x80 bytes; the fields the SDK code
 * touches are at the same offsets here. The two handler pointers libc++abi keeps there are not used by anything, so
 * their slots hold our magic and the object size. */
typedef struct {
    volatile LONG64 refs;            /* -0x80 */
    uint64_t type, dtor;             /* -0x78 std::type_info *, -0x70 void (*)(void *) */
    uint64_t magic, size;            /* -0x68, -0x60 */
    uint64_t next;                   /* -0x58 next older caught exception of the context (thrown object pointer) */
    int32_t handlers, selector;      /* -0x50 handler count (negative while rethrown), -0x4c */
    uint64_t action, lsda, catch_temp;
    uint64_t adjusted;               /* -0x30 what __cxa_begin_catch returns */
    uint64_t primary;                /* -0x28 dependent exception (std::rethrow_exception): the real object; else 0 */
    uint64_t uw_class, uw_cleanup, uw_private[2];        /* -0x20 _Unwind_Exception */
} ExcHeader;
#define EXC_MAGIC 0x43584345584e4e21ull
#define UW_CLASS 0x434c4e47432b2b00ull                   /* "CLNGC++\0"; +1 for a dependent exception */
_Static_assert(sizeof(ExcHeader) == 0x80, "libc++abi header size");
static ExcHeader *exc_header(uint64_t obj) {
    if (!obj) return NULL;
    ExcHeader *h = (ExcHeader *)(uintptr_t)(obj - sizeof(ExcHeader));
    return cxxrt_readable(P64(h), sizeof *h) && h->magic == EXC_MAGIC ? h : NULL;
}
static uint64_t exc_object(uint64_t obj) { ExcHeader *h = exc_header(obj); return h && h->primary ? h->primary : obj; }   /* the C++ object */
uint64_t cxxrt_allocate_exception(size_t size) {
    ExcHeader *h = _aligned_malloc(sizeof *h + (size ? size : 1), 16);
    if (!h) mpj_fatal(NULL, "C++ runtime: out of memory allocating an exception of %llu bytes", (unsigned long long)size);
    memset(h, 0, sizeof *h + size);
    h->magic = EXC_MAGIC;
    h->size = size;
    h->uw_class = UW_CLASS;
    return P64(h + 1);
}
uint64_t eh_allocate(size_t size) { return cxxrt_allocate_exception(size); }
static void exc_free(uint64_t obj) {
    ExcHeader *h = exc_header(obj);
    if (h) { h->magic = 0; _aligned_free(h); }
}
void cxxrt_exception_release(Ctx *c, uint64_t obj) {
    ExcHeader *h = exc_header(obj);
    if (!h || InterlockedDecrement64(&h->refs) != 0) return;
    if (h->dtor) { uint64_t x0 = c->x[0]; cxxrt_call(c, h->dtor, obj, 0, 0); c->x[0] = x0; }
    exc_free(obj);
}
const char *eh_type_name(uint64_t exception) { ExcHeader *h = exc_header(exception); return h ? cxxrt_type_name(h->type) : "?"; }

/* ---- per-context state: each guest thread and each guest fiber has its own Ctx
 * Witch Time keeps a small list per host thread / fiber in fiber-local storage, keyed by the Ctx (a Windows fiber per
 * guest fiber there as here: system/runtime/fiber.c). */
typedef struct { Ctx *c; uint64_t in_flight, caught; int uncaught; } EhState;
static DWORD g_eh_fls = FLS_OUT_OF_INDEXES;
static INIT_ONCE g_eh_once = INIT_ONCE_STATIC_INIT;
typedef struct { int n, cap, clock; EhState **e; int *used; } EhFiber;
static void WINAPI eh_fls_free(void *p) {            /* a thread or fiber ended: its list and states go with it */
    EhFiber *f = p;
    if (!f) return;
    for (int i = 0; i < f->n; i++) free(f->e[i]);
    free(f->e); free(f->used); free(f);
}
static BOOL CALLBACK eh_fls_init(PINIT_ONCE o, PVOID a, PVOID *x) { (void)o; (void)a; (void)x; g_eh_fls = FlsAlloc(eh_fls_free); return TRUE; }
static EhState *eh_state(Ctx *c) {
    InitOnceExecuteOnce(&g_eh_once, eh_fls_init, NULL, NULL);
    if (g_eh_fls == FLS_OUT_OF_INDEXES) mpj_fatal(c, "C++ runtime: no fiber-local storage index");
    enum { EH_FIBER_KEEP = 64 };
    EhFiber *f = (EhFiber *)FlsGetValue(g_eh_fls);
    if (!f) {
        f = (EhFiber *)calloc(1, sizeof *f);
        if (!f) mpj_fatal(c, "C++ runtime: no memory for the exception state of a thread");
        FlsSetValue(g_eh_fls, f);
    }
    f->clock++;
    for (int i = 0; i < f->n; i++) if (f->e[i]->c == c) { f->used[i] = f->clock; return f->e[i]; }
    if (f->n >= EH_FIBER_KEEP) {          /* an idle state not among the last used is given to the new Ctx */
        int best = -1;
        for (int i = 0; i < f->n; i++) {
            EhState *s = f->e[i];
            if (!s->in_flight && !s->caught && !s->uncaught && f->clock - f->used[i] > 8 && (best < 0 || f->used[i] < f->used[best])) best = i;
        }
        if (best >= 0) { f->e[best]->c = c; f->used[best] = f->clock; return f->e[best]; }
    }
    if (f->n == f->cap) {
        int cap = f->cap ? f->cap * 2 : 16;
        EhState **e = (EhState **)realloc(f->e, (size_t)cap * sizeof *e);
        int *u = e ? (int *)realloc(f->used, (size_t)cap * sizeof *u) : NULL;
        if (e) f->e = e;
        if (u) f->used = u;
        if (!e || !u) mpj_fatal(c, "C++ runtime: no memory for the exception states of a thread");
        f->cap = cap;
    }
    EhState *s = (EhState *)calloc(1, sizeof *s);
    if (!s) mpj_fatal(c, "C++ runtime: no memory for an exception state");
    s->c = c;
    f->e[f->n] = s; f->used[f->n] = f->clock; f->n++;
    return s;
}
uint64_t eh_in_flight(Ctx *c) { return eh_state(c)->in_flight; }
int eh_uncaught_count(Ctx *c) { return eh_state(c)->uncaught; }
void eh_stub_done(Ctx *c, uint64_t exc, int uncaught_before) { (void)exc; eh_state(c)->uncaught = uncaught_before; }

/* ---- loaded images */
typedef struct { uint64_t base, size, hdr, table; uint32_t count; } EhImage;
#define EH_IMAGES 256
static EhImage g_eh_image[EH_IMAGES];
static SRWLOCK g_eh_image_lock = SRWLOCK_INIT;

static uint64_t rd_uleb(uint64_t *p) { uint64_t r = 0; int s = 0; for (;;) { uint8_t b = rd8((*p)++); r |= (uint64_t)(b & 0x7f) << s; s += 7; if (!(b & 0x80)) return r; } }
static int64_t rd_sleb(uint64_t *p) {
    uint64_t r = 0; int s = 0;
    for (;;) { uint8_t b = rd8((*p)++); r |= (uint64_t)(b & 0x7f) << s; s += 7; if (!(b & 0x80)) { if ((b & 0x40) && s < 64) r |= ~0ull << s; return (int64_t)r; } }
}
/* DW_EH_PE encoded value at *p (guest memory, already relocated). A stored zero means "none". */
static uint64_t rd_enc(uint64_t *p, int enc, uint64_t datarel) {
    uint64_t at = *p, v;
    if (enc == 0xff) return 0;
    switch (enc & 0x0f) {
    case 0x00: case 0x04: case 0x0c: v = rd64(at); *p += 8; break;
    case 0x01: v = rd_uleb(p); break;
    case 0x09: v = (uint64_t)rd_sleb(p); break;
    case 0x02: v = rd16(at); *p += 2; break;
    case 0x0a: v = (uint64_t)(int64_t)(int16_t)rd16(at); *p += 2; break;
    case 0x03: v = rd32(at); *p += 4; break;
    case 0x0b: v = (uint64_t)(int64_t)(int32_t)rd32(at); *p += 4; break;
    default: return 0;
    }
    if (!v) return 0;
    if ((enc & 0x70) == 0x10) v += at;
    else if ((enc & 0x70) == 0x30) v += datarel;
    if (enc & 0x80) v = cxxrt_readable(v, 8) ? rd64(v) : 0;
    return v;
}
int eh_register_image(uint64_t base, uint64_t size, uint64_t hdr) {
    if (!hdr) {
        if (!cxxrt_readable(base, 16)) return 0;
        uint64_t mod0 = base + rd32(base + 4);
        if (!cxxrt_readable(mod0, 0x18) || rd32(mod0) != 0x30444f4d) return 0;       /* "MOD0" */
        hdr = mod0 + (uint64_t)(int64_t)(int32_t)rd32(mod0 + 0x10);
    }
    if (!cxxrt_readable(hdr, 12) || rd8(hdr) != 1 || rd8(hdr + 3) != 0x3b) return 0;      /* version 1, table of datarel sdata4 pairs */
    uint64_t p = hdr + 4;
    (void)rd_enc(&p, rd8(hdr + 1), hdr);                                              /* .eh_frame itself: not needed */
    uint64_t count = rd_enc(&p, rd8(hdr + 2), hdr);
    if (!count) return 0;
    AcquireSRWLockExclusive(&g_eh_image_lock);
    int slot = -1;
    for (int i = 0; i < EH_IMAGES; i++) {
        if (g_eh_image[i].base == base && g_eh_image[i].size) { slot = i; break; }
        if (slot < 0 && !g_eh_image[i].size) slot = i;
    }
    if (slot >= 0) { EhImage im = {base, size, hdr, p, (uint32_t)count}; g_eh_image[slot] = im; }
    ReleaseSRWLockExclusive(&g_eh_image_lock);
    return slot >= 0 ? (int)count : 0;                                               /* [mpj] the FDE count, for the log */
}
/* [mpj] every module DLL has a resume table (modules.c looks it up), main included: Witch Time's game_eh_bind is not needed */
EhResumeFn eh_main_resume_entry(uint64_t lp) { return mpj_resume_entry(lp); }
void eh_unregister_image(uint64_t base) {
    AcquireSRWLockExclusive(&g_eh_image_lock);
    for (int i = 0; i < EH_IMAGES; i++) if (g_eh_image[i].base == base) memset(&g_eh_image[i], 0, sizeof g_eh_image[i]);
    ReleaseSRWLockExclusive(&g_eh_image_lock);
}
int eh_find_function(uint64_t pc, EhFunction *out) {
    EhImage im = {0};
    memset(out, 0, sizeof *out);
    AcquireSRWLockShared(&g_eh_image_lock);
    for (int i = 0; i < EH_IMAGES; i++)
        if (g_eh_image[i].size && pc >= g_eh_image[i].base && pc - g_eh_image[i].base < g_eh_image[i].size) { im = g_eh_image[i]; break; }
    ReleaseSRWLockShared(&g_eh_image_lock);
    if (!im.size) return 0;
    /* binary search table: { s32 initial location, s32 FDE address }, both relative to the header, sorted */
    int64_t rel = (int64_t)(pc - im.hdr);
    uint32_t lo = 0, hi = im.count;
    while (hi - lo > 1) { uint32_t mid = lo + (hi - lo) / 2; if ((int32_t)rd32(im.table + 8ull * mid) <= rel) lo = mid; else hi = mid; }
    if ((int32_t)rd32(im.table + 8ull * lo) > rel) return 0;
    uint64_t fde = im.hdr + (uint64_t)(int64_t)(int32_t)rd32(im.table + 8ull * lo + 4);
    uint64_t cie = fde + 4 - rd32(fde + 4);
    /* CIE: length, id, version, augmentation string, code/data alignment, return register, augmentation data */
    int lsda_enc = 0xff, fde_enc = 0, has_z = 0;
    uint64_t p = cie + 8;
    int version = rd8(p++);
    uint64_t aug = p;
    while (rd8(p)) p++;
    p++;
    (void)rd_uleb(&p); (void)rd_sleb(&p);
    if (version == 1) p++; else (void)rd_uleb(&p);
    if (rd8(aug) == 'z') {
        has_z = 1;
        (void)rd_uleb(&p);
        for (uint64_t a = aug + 1; rd8(a); a++) {
            if (rd8(a) == 'L') lsda_enc = rd8(p++);
            else if (rd8(a) == 'R') fde_enc = rd8(p++);
            else if (rd8(a) == 'P') { int e = rd8(p++); (void)rd_enc(&p, e & 0x7f, 0); }
        }
    }
    p = fde + 8;
    uint64_t start = rd_enc(&p, fde_enc, im.hdr), range = rd_enc(&p, fde_enc & 0x0f, 0);
    if (pc < start || pc - start >= range) return 0;
    out->image_base = im.base; out->start = start; out->end = start + range; out->fde = fde;
    if (has_z) { (void)rd_uleb(&p); if (lsda_enc != 0xff) out->lsda = rd_enc(&p, lsda_enc, im.hdr); }
    return 1;
}

/* ---- personality: the LSDA of the function, read as libc++abi's __gxx_personality_v0 reads it */
static int type_catches(uint64_t catch_ti, uint64_t thrown_ti, uint64_t obj, uint64_t *adjusted) {
    *adjusted = obj;
    if (!catch_ti || ti_same(catch_ti, thrown_ti)) return 1;                          /* catch (...) or the same type */
    uint64_t base = ti_upcast(thrown_ti, obj, catch_ti);                              /* a unique base class */
    if (base) { *adjusted = base; return 1; }
    return 0;
}
int eh_personality(Ctx *c, uint64_t call_pc, uint64_t exception, EhPad *out) {
    ExcHeader *h = exc_header(exception);
    (void)c;
    memset(out, 0, sizeof *out);
    out->exception = exception;
    if (!eh_find_function(call_pc, &out->function) || !out->function.lsda) return EH_NONE;
    uint64_t p = out->function.lsda, func = out->function.start;
    int lp_enc = rd8(p++);
    uint64_t lp_start = lp_enc != 0xff ? rd_enc(&p, lp_enc, 0) : func;
    int tt_enc = rd8(p++);
    uint64_t tt_base = 0;
    if (tt_enc != 0xff) { uint64_t off = rd_uleb(&p); tt_base = p + off; }
    int cs_enc = rd8(p++);
    uint64_t cs_len = rd_uleb(&p), cs_end = p + cs_len, lp = 0, action = 0;
    int found = 0;
    while (p < cs_end) {
        uint64_t s = rd_enc(&p, cs_enc & 0x0f, 0), l = rd_enc(&p, cs_enc & 0x0f, 0), pad = rd_enc(&p, cs_enc & 0x0f, 0), act = rd_uleb(&p);
        if (call_pc - func >= s && call_pc - func < s + l) { lp = pad; action = act; found = 1; break; }
        if (call_pc - func < s) break;
    }
    if (!found || !lp) return EH_NONE;
    out->landing_pad = lp_start + lp;
    out->adjusted = exc_object(exception);
    if (!action) { out->kind = EH_CLEANUP; return EH_CLEANUP; }
    uint64_t thrown = h ? h->type : 0, obj = exc_object(exception);
    int tt_size = (tt_enc & 0x0f) == 0x03 || (tt_enc & 0x0f) == 0x0b ? 4 : (tt_enc & 0x0f) == 0x02 || (tt_enc & 0x0f) == 0x0a ? 2 : 8;
    int cleanup = 0;
    for (uint64_t a = cs_end + action - 1;;) {
        uint64_t q = a;
        int64_t filter = rd_sleb(&q);
        uint64_t next_at = q;
        int64_t next = rd_sleb(&q);
        if (filter > 0) {                                                             /* catch clause */
            uint64_t tp = tt_base - (uint64_t)filter * (uint64_t)tt_size;
            uint64_t catch_ti = rd_enc(&tp, tt_enc, 0);
            if (!h && catch_ti) { /* an exception of unknown origin only matches catch (...) */ }
            else if (type_catches(catch_ti, thrown, obj, &out->adjusted)) { out->selector = filter; out->kind = EH_HANDLER; return EH_HANDLER; }
        } else if (filter < 0) {                                                      /* exception specification: a list of allowed types */
            uint64_t list = tt_base + (uint64_t)(-filter - 1), adj;
            int allowed = 0;
            for (;;) {
                uint64_t index = rd_uleb(&list);
                if (!index) break;
                uint64_t tp = tt_base - index * (uint64_t)tt_size;
                if (type_catches(rd_enc(&tp, tt_enc, 0), thrown, obj, &adj)) { allowed = 1; break; }
            }
            if (!allowed) { out->selector = filter; out->adjusted = obj; out->kind = EH_HANDLER; return EH_HANDLER; }
        } else cleanup = 1;
        if (!next) break;
        a = next_at + (uint64_t)next;
    }
    if (cleanup) { out->kind = EH_CLEANUP; return EH_CLEANUP; }
    out->landing_pad = 0;
    return EH_NONE;
}
void eh_enter_pad(Ctx *c, const EhPad *pad) {
    ExcHeader *h = exc_header(pad->exception);
    if (h) { h->adjusted = pad->adjusted; h->selector = (int32_t)pad->selector; h->lsda = pad->function.lsda; }
    eh_state(c)->in_flight = 0;
    c->x[0] = pad->exception - 0x20;
    c->x[1] = (uint64_t)pad->selector;
}

/* ---- terminate and raise */
void eh_terminate(Ctx *c, const char *why) {
    EhState *st = eh_state(c);
    uint64_t exc = st->in_flight ? st->in_flight : st->caught;
    ExcHeader *h = exc_header(exc);
    uint64_t obj = exc_object(exc), type = h ? h->type : 0;
    st->in_flight = 0;
    trace_printf("std::terminate: %s (guest caller 0x%llx)", why, (unsigned long long)c->x[30] - 4);
    const char *what = NULL;
    if (h) {
        trace_printf("  exception type: %s", cxxrt_type_name(type));
        rtti_init();
        uint64_t base = g_ti_exception ? ti_upcast(type, obj, g_ti_exception) : 0;
        if (base && cxxrt_readable(base, 8) && cxxrt_readable(rd64(base), 0x18)) {
            uint64_t w = cxxrt_call(c, rd64(rd64(base) + 0x10), base, 0, 0);          /* virtual const char *what() const */
            if (cxxrt_readable(w, 1)) what = (const char *)(uintptr_t)w;
        }
        if (what) trace_printf("  what(): %s", what);
    }
    cxxrt_print_guest_stack();
    mpj_fatal(c, "std::terminate: %s; exception %s%s%s (run/cxx.log)", why, h ? cxxrt_type_name(type) : "(none)",
              what ? ", what(): " : "", what ? what : "");                    /* [mpj] report_and_exit(3) */
}
static EhRaiseFn g_eh_raise;
void eh_set_unwinder(EhRaiseFn raise) { g_eh_raise = raise; }
static void eh_raise(Ctx *c, uint64_t exc, int reason, const char *how) {
    EhState *st = eh_state(c);
    st->in_flight = exc;
    if (g_eh_raise) g_eh_raise(c, reason);
    if (st->in_flight) {
        char why[160];
        snprintf(why, sizeof why, g_eh_raise ? "%s: no handler was found" : "%s: no unwinder is installed in this build, so no handler can run", how);
        eh_terminate(c, why);
    }
}
static volatile LONG g_throw_log;
void eh_throw(Ctx *c, uint64_t exception, uint64_t type, uint64_t dtor) {
    ExcHeader *h = exc_header(exception);
    if (!h) mpj_fatal(c, "C++ runtime: throw of an object at 0x%llx that __cxa_allocate_exception did not create", (unsigned long long)exception);
    h->type = type; h->dtor = dtor; h->refs = 1; h->handlers = 0; h->primary = 0; h->uw_class = UW_CLASS;
    if (InterlockedIncrement(&g_throw_log) <= 200) {                    /* [mpj] the observer of M7d step 0, kept */
        uint64_t off = 0;
        const char *fn = mpj_symbolize(c->x[30], &off);
        trace_printf("throw %s from 0x%llx (%s+0x%llx) thread 0x%x", cxxrt_type_name(type), (unsigned long long)c->x[30],
                     fn ? fn : "?", (unsigned long long)off, mpj_thread_current() ? mpj_thread_current()->handle : 0);
    }
    eh_state(c)->uncaught++;
    eh_raise(c, exception, EH_RAISE_THROW, "uncaught exception");
}

/* ---------------------------------------------------------------- the ABI entry points (host handlers) */
static void abi_allocate_exception(Ctx *c) { RET(cxxrt_allocate_exception((size_t)A0)); }
static void abi_free_exception(Ctx *c) { exc_free(A0); }
static void abi_throw(Ctx *c) { eh_throw(c, A0, A1, A2); }              /* (void *obj, std::type_info *type, void (*dtor)(void *)) */
static void abi_begin_catch(Ctx *c) {                                   /* (_Unwind_Exception *) -> adjusted object pointer */
    uint64_t exc = A0 + 0x20;
    ExcHeader *h = exc_header(exc);
    EhState *st = eh_state(c);
    st->in_flight = 0;
    if (!h) { RET(exc); return; }                                       /* foreign exception: nothing to track */
    h->handlers = (h->handlers < 0 ? -h->handlers : h->handlers) + 1;   /* [sdk] a rethrown exception being caught again */
    if (st->caught != exc) { h->next = st->caught; st->caught = exc; }
    if (st->uncaught > 0) st->uncaught--;
    RET(h->adjusted ? h->adjusted : exc_object(exc));
}
static void exc_drop(Ctx *c, uint64_t exc) {                            /* the reference a throw holds */
    ExcHeader *h = exc_header(exc);
    if (h && h->primary) { uint64_t primary = h->primary; exc_free(exc); cxxrt_exception_release(c, primary); }
    else cxxrt_exception_release(c, exc);
}
static void abi_end_catch(Ctx *c) {
    EhState *st = eh_state(c);
    uint64_t exc = st->caught, x0 = c->x[0], x1 = c->x[1];             /* called from clean-up code too: keep x0/x1 */
    ExcHeader *h = exc_header(exc);
    if (!h) return;
    if (h->handlers < 0) {                                              /* rethrown: it stays alive for the new handler */
        if (++h->handlers == 0) st->caught = h->next;
    } else if (--h->handlers == 0) {
        st->caught = h->next;
        exc_drop(c, exc);
    }
    c->x[0] = x0; c->x[1] = x1;
}
static void abi_rethrow(Ctx *c) {
    EhState *st = eh_state(c);
    ExcHeader *h = exc_header(st->caught);
    if (!h) eh_terminate(c, "__cxa_rethrow with no exception being handled");
    h->handlers = -h->handlers;
    st->uncaught++;
    eh_raise(c, st->caught, EH_RAISE_THROW, "uncaught rethrown exception");
}
static void abi_unwind_resume(Ctx *c) { eh_raise(c, A0 + 0x20, EH_RAISE_RESUME, "_Unwind_Resume at the outermost frame"); }
static void abi_personality(Ctx *c) { eh_terminate(c, "__gxx_personality_v0 called directly (the port's unwinder uses eh_personality)"); }
static void abi_terminate(Ctx *c) { eh_terminate(c, "std::terminate() called"); }

/* [mpj] the rest of the family the SDK's libc++abi defines, so that no caller reaches its lifted state */
static void abi_get_exception_ptr(Ctx *c) {                             /* (_Unwind_Exception *) -> adjusted pointer, no state change */
    ExcHeader *h = exc_header(A0 + 0x20);
    RET(h && h->adjusted ? h->adjusted : exc_object(A0 + 0x20));
}
static void abi_current_exception_type(Ctx *c) {
    ExcHeader *h = exc_header(eh_state(c)->caught);
    RET(h ? h->type : 0);
}
static void abi_uncaught_exceptions(Ctx *c) { RET((uint32_t)eh_state(c)->uncaught); }
static void abi_uncaught_exception(Ctx *c) { RET(eh_state(c)->uncaught > 0); }
static void abi_increment_refcount(Ctx *c) { ExcHeader *h = exc_header(A0); if (h) InterlockedIncrement64(&h->refs); }
static void abi_decrement_refcount(Ctx *c) { uint64_t x0 = A0; cxxrt_exception_release(c, A0); c->x[0] = x0; }
static void abi_current_primary_exception(Ctx *c) {                     /* -> primary object of the exception being handled, +1 reference */
    uint64_t obj = exc_object(eh_state(c)->caught);
    ExcHeader *h = exc_header(obj);
    if (h) InterlockedIncrement64(&h->refs);
    RET(h ? obj : 0);
}
static void abi_allocate_dependent(Ctx *c) { RET(cxxrt_allocate_exception(0)); }
static void abi_free_dependent(Ctx *c) { exc_free(A0); }
static void abi_rethrow_primary(Ctx *c) {                               /* (void *primary): throw a dependent exception that refers to it */
    ExcHeader *p = exc_header(A0);
    if (!p) return;                                                     /* libc++abi: null -> returns */
    uint64_t dep = cxxrt_allocate_exception(0);
    ExcHeader *d = exc_header(dep);
    InterlockedIncrement64(&p->refs);
    d->type = p->type; d->primary = A0; d->refs = 1; d->uw_class = UW_CLASS + 1;
    eh_state(c)->uncaught++;
    eh_raise(c, dep, EH_RAISE_THROW, "uncaught exception from std::rethrow_exception");
}
static void abi_unwind_raise(Ctx *c) {                                  /* _Unwind_RaiseException(_Unwind_Exception *) */
    if (!exc_header(A0 + 0x20)) eh_terminate(c, "_Unwind_RaiseException of an exception this runtime did not create");
    eh_state(c)->uncaught++;
    eh_raise(c, A0 + 0x20, EH_RAISE_THROW, "_Unwind_RaiseException");
}
static void abi_unwind_delete(Ctx *c) { exc_drop(c, A0 + 0x20); }

const HleEntry hle_eh_table[] = {
    {"__cxa_allocate_exception", abi_allocate_exception}, {"__cxa_free_exception", abi_free_exception},
    {"__cxa_allocate_dependent_exception", abi_allocate_dependent}, {"__cxa_free_dependent_exception", abi_free_dependent},
    {"__cxa_throw", abi_throw}, {"__cxa_rethrow", abi_rethrow},
    {"__cxa_begin_catch", abi_begin_catch}, {"__cxa_end_catch", abi_end_catch},
    {"__cxa_get_exception_ptr", abi_get_exception_ptr}, {"__cxa_current_exception_type", abi_current_exception_type},
    {"__cxa_uncaught_exceptions", abi_uncaught_exceptions}, {"__cxa_uncaught_exception", abi_uncaught_exception},
    {"__cxa_increment_exception_refcount", abi_increment_refcount}, {"__cxa_decrement_exception_refcount", abi_decrement_refcount},
    {"__cxa_current_primary_exception", abi_current_primary_exception}, {"__cxa_rethrow_primary_exception", abi_rethrow_primary},
    {"_Unwind_RaiseException", abi_unwind_raise}, {"_Unwind_Resume_or_Rethrow", abi_unwind_raise},
    {"_Unwind_Resume", abi_unwind_resume}, {"_Unwind_DeleteException", abi_unwind_delete},
    {"__gxx_personality_v0", abi_personality}, {"_ZSt9terminatev", abi_terminate},
    {NULL, NULL}
};

/* [mpj] images: exefs once rtld has relocated (boot.c), NROs when ldr:ro maps them (srv_ro.c) */
void mpj_eh_image(uint64_t base, uint64_t size, const char *name, int loaded) {
    if (!loaded) { eh_unregister_image(base); return; }
    int n = eh_register_image(base, size, 0);
    mpj_log_to("cxx.log", "image %-10s 0x%llx: %d FDEs%s", name, (unsigned long long)base, n, n ? "" : " (no .eh_frame_hdr: no unwinding through it)");
}
