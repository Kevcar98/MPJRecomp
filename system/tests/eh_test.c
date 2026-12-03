/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of the C++ exception runtime (system/runtime/eh: NOTES > M7d) on a synthetic image: no game data.
 * The image holds MOD0, .eh_frame_hdr, one CIE, FDEs and LSDAs written here; four "lifted" functions in C follow the
 * generated code's conventions (guest stack, x29/x30, callee-saved registers, resume entries u_<fn>(c, landing pad),
 * nro_catch_call for the functions with a catch clause):
 *   O (catch (...))  calls  A (catch (Base &))  calls  C (clean-up only)  calls  B, which throws Derived (: Base).
 * Checked: image registration, function lookup, personality answers, the throw reaching A's handler through C's
 * clean-up pad and _Unwind_Resume, callee-saved registers restored from the CFI, the host stack cut back to the
 * catching function's nro_catch_call, the object destroyed once, rethrow (O catches), exception_ptr (A keeps the
 * current exception, O rethrows it with __cxa_rethrow_primary_exception). Exit code 0 = pass. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"
#include "eh_runtime.h"

void nro_catch_call(Ctx *c, void (*body)(Ctx *, uint64_t));
void eh_set_resume_lookup(EhResumeFn (*lookup)(uint64_t lp));
void eh_set_typeinfo_vtables(uint64_t class_vptr, uint64_t si_vptr, uint64_t vmi_vptr, uint64_t ti_std_exception);

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---------------------------------------------------------------- the synthetic image */
static uint8_t *img;                   /* guest address = host address */
static uint64_t IMG, FA, FB, FC, FO;   /* function starts */
enum { SZ = 0x100, A_CALL = 0x10, A_PAD = 0x40, C_CALL = 0x20, C_PAD = 0x60, C_RESUME = 0x80, B_THROW = 0x20,
       O_CALL = 0x10, O_CALL2 = 0x18, O_PAD = 0x40, A_RETHROW = 0x4c, A_RPAD = 0x70 };   /* offsets < 0x80: one-byte ULEB128 in the LSDAs */
static size_t at;
static void put8(uint8_t v) { img[at++] = v; }
static void put32(uint32_t v) { memcpy(img + at, &v, 4); at += 4; }
static void put64(uint64_t v) { memcpy(img + at, &v, 8); at += 8; }
static void align4(void) { while (at & 3) put8(0); }

/* typeinfo objects: vtables are 3 dummy words each; vptr = vtable + 0x10 as in the Itanium ABI */
static uint64_t vt_class[3], vt_si[3], vt_vmi[3];
static uint64_t ti_base[2], ti_derived[3];

static uint64_t fde_at[4], lsda_a, lsda_c, lsda_o;
static void build_image(void) {
    img = VirtualAlloc(NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    IMG = (uint64_t)(uintptr_t)img;
    FA = IMG + 0x1000; FC = IMG + 0x1100; FB = IMG + 0x1200; FO = IMG + 0x1300;
    ti_base[0] = (uint64_t)(uintptr_t)&vt_class[2]; ti_base[1] = (uint64_t)(uintptr_t)"4Base";
    ti_derived[0] = (uint64_t)(uintptr_t)&vt_si[2]; ti_derived[1] = (uint64_t)(uintptr_t)"7Derived"; ti_derived[2] = (uint64_t)(uintptr_t)ti_base;
    /* MOD0 at +0x80: base + 4 = offset of MOD0; MOD0 + 0x10 = offset of .eh_frame_hdr from MOD0 */
    at = 4; put32(0x80);
    at = 0x80; put32(0x30444f4d);
    at = 0x90; put32(0x100 - 0x80);
    /* LSDA of A at +0x400: catch (Base &) for the call at A+0x10 -> pad A+0x40 */
    lsda_a = IMG + 0x400; at = 0x400;
    put8(0xff);                     /* lpstart = function start */
    put8(0x00);                     /* type table: absptr */
    put8(0);                        /* type table offset, patched below */
    size_t tt_off_at = at - 1, after = at;
    put8(0x01);                     /* call sites: uleb128 */
    put8(8);                        /* call site table length */
    put8(A_CALL); put8(4); put8(A_PAD); put8(1);
    put8(A_RETHROW); put8(4); put8(A_RPAD); put8(0);   /* as clang emits: leaving the catch block by an exception ends the catch */
    put8(1); put8(0);               /* action 1: filter 1, no next */
    put64((uint64_t)(uintptr_t)ti_base);    /* type 1 */
    img[tt_off_at] = (uint8_t)(at - after);
    /* LSDA of C at +0x480: clean-up for the call at C+0x20 -> pad C+0x60 */
    lsda_c = IMG + 0x480; at = 0x480;
    put8(0xff); put8(0xff); put8(0x01); put8(4);
    put8(C_CALL); put8(4); put8(C_PAD); put8(0);
    /* LSDA of O at +0x500: catch (...) for the calls at O+0x10 and O+0x18 -> pad O+0x40 */
    lsda_o = IMG + 0x500; at = 0x500;
    put8(0xff); put8(0x00); put8(0);
    tt_off_at = at - 1; after = at;
    put8(0x01); put8(4);
    put8(O_CALL); put8(0x10); put8(O_PAD); put8(1);
    put8(1); put8(0);
    put64(0);                       /* type 1 = null: catch (...) */
    img[tt_off_at] = (uint8_t)(at - after);
    /* .eh_frame at +0x200: CIE "zLR", code align 4, data align -8, ra x30, L absptr, R absptr, def_cfa sp+0 */
    at = 0x200;
    size_t cie = at;
    put32(0); put32(0); put8(1); put8('z'); put8('L'); put8('R'); put8(0);
    put8(4); put8(0x78); put8(30); put8(2); put8(0x00); put8(0x00);
    put8(0x0c); put8(31); put8(0);
    align4();
    uint32_t clen = (uint32_t)(at - cie - 4); memcpy(img + cie, &clen, 4);
    /* FDEs: after a 4-byte prologue, CFA = sp + 0x20; x29 at CFA-0x20, x30 at CFA-0x18, x19 at CFA-0x10 */
    uint64_t starts[4] = {FA, FC, FB, FO}, lsdas[4] = {lsda_a, lsda_c, 0, lsda_o};
    for (int i = 0; i < 4; i++) {
        size_t f = at;
        fde_at[i] = IMG + f;
        put32(0); put32((uint32_t)(at - cie));     /* CIE pointer: distance from this field back to the CIE */
        put64(starts[i]); put64(SZ);
        put8(8); put64(lsdas[i]);
        put8(0x41);                                /* advance_loc 1 (4 bytes) */
        put8(0x0e); put8(0x20);                    /* def_cfa_offset 0x20 */
        put8(0x80 | 29); put8(4);
        put8(0x80 | 30); put8(3);
        put8(0x80 | 19); put8(2);
        align4();
        uint32_t len = (uint32_t)(at - f - 4); memcpy(img + f, &len, 4);
    }
    put32(0);                                      /* .eh_frame terminator */
    /* .eh_frame_hdr at +0x100: version 1, eh_frame_ptr pcrel sdata4, count udata4, table datarel sdata4 */
    at = 0x100;
    uint64_t hdr = IMG + 0x100;
    put8(1); put8(0x1b); put8(0x03); put8(0x3b);
    put32((uint32_t)((IMG + 0x200) - (hdr + 4)));
    put32(4);
    uint64_t order[4][2] = {{FA, fde_at[0]}, {FC, fde_at[1]}, {FB, fde_at[2]}, {FO, fde_at[3]}};    /* sorted by start */
    for (int i = 0; i < 4; i++) { put32((uint32_t)(int32_t)(order[i][0] - hdr)); put32((uint32_t)(int32_t)(order[i][1] - hdr)); }
}

/* ---------------------------------------------------------------- "lifted" functions */
static HleFn h_alloc, h_throw, h_begin, h_end, h_resume, h_rethrow, h_cur_primary, h_rethrow_primary, h_decref, h_uncaught;
static int mode;                    /* 0: A catches; 1: A rethrows, O catches; 2: A keeps an exception_ptr, O rethrows it */
static int a_rpad, a_caught, c_cleanups, b_returned, a_after, o_caught, o_after, dtor_calls;
static uint64_t a_caught_ptr, thrown_obj, saved_ptr, o_caught_ptr;
static uint32_t a_seen_value, o_seen_value, uncaught_in_handler;

static void prologue(Ctx *c) {      /* stp x29, x30, [sp, #-0x20]!; str x19, [sp, #0x10]; mov x29, sp */
    c->x[31] -= 0x20;
    wr64(c->x[31], c->x[29]); wr64(c->x[31] + 8, c->x[30]); wr64(c->x[31] + 0x10, c->x[19]);
    c->x[29] = c->x[31];
}
static void epilogue(Ctx *c) {
    c->x[19] = rd64(c->x[31] + 0x10); c->x[30] = rd64(c->x[31] + 8); c->x[29] = rd64(c->x[31]);
    c->x[31] += 0x20;
}
static void call_with_lr(Ctx *c, uint64_t lr, HleFn fn) { c->x[30] = lr; fn(c); }
static void obj_dtor(Ctx *c) { dtor_calls++; CHECK(c->x[0] == thrown_obj, "destructor gets the object"); }

static void u_B(Ctx *c, uint64_t rp) {
    (void)rp;
    prologue(c);
    c->x[19] = 0xb19b19;                                  /* clobbered: the CFI restores the caller's value */
    c->x[0] = 8; call_with_lr(c, FB + 0x10 + 4, h_alloc);
    thrown_obj = c->x[0];
    wr32(thrown_obj, 0x2a);
    c->x[0] = thrown_obj; c->x[1] = (uint64_t)(uintptr_t)ti_derived; c->x[2] = mpj_hostfn_address("test dtor", obj_dtor);
    call_with_lr(c, FB + B_THROW + 4, h_throw);
    b_returned = 1;                                       /* never: the throw does not come back */
    epilogue(c);
}
static void f_B(Ctx *c) { u_B(c, 0); }

static void u_C(Ctx *c, uint64_t rp) {
    if (rp == FC + C_PAD) goto L_pad;
    prologue(c);
    c->x[19] = 0xc19c19;
    c->x[30] = FC + C_CALL + 4; f_B(c);
    epilogue(c);
    return;
L_pad:
    CHECK(c->x[19] == 0xc19c19, "C's clean-up pad sees C's x19 (0x%llx)", (unsigned long long)c->x[19]);
    CHECK(c->x[1] == 0, "clean-up selector 0 (%lld)", (long long)c->x[1]);
    c_cleanups++;
    call_with_lr(c, FC + C_RESUME + 4, h_resume);        /* x0 = the unwind header it was entered with */
    CHECK(0, "_Unwind_Resume returned");
}
static void f_C(Ctx *c) { u_C(c, 0); }

static void u_A(Ctx *c, uint64_t rp) {
    if (rp == FA + A_PAD) goto L_pad;
    if (rp == FA + A_RPAD) goto L_rpad;
    prologue(c);
    c->x[19] = 0xa19a19;
    c->x[30] = FA + A_CALL + 4; f_C(c);
    goto out;
L_pad:
    CHECK(c->x[19] == 0xa19a19, "A's handler sees A's x19 (0x%llx)", (unsigned long long)c->x[19]);
    CHECK(c->x[1] == 1, "handler selector 1 (%lld)", (long long)c->x[1]);
    call_with_lr(c, FA + 0x44, h_begin);
    a_caught++;
    a_caught_ptr = c->x[0];
    a_seen_value = rd32(c->x[0]);
    call_with_lr(c, FA + 0x48, h_uncaught);
    uncaught_in_handler = (uint32_t)c->x[0];
    if (mode == 1) { call_with_lr(c, FA + A_RETHROW + 4, h_rethrow); CHECK(0, "rethrow returned"); }
    if (mode == 2) { call_with_lr(c, FA + 0x4c, h_cur_primary); saved_ptr = c->x[0]; }
    call_with_lr(c, FA + 0x50, h_end);
out:
    a_after++;
    epilogue(c);
    return;
L_rpad:                                                   /* clean-up around the rethrow: end the catch, go on unwinding */
    a_rpad++;
    call_with_lr(c, FA + 0x74, h_end);
    call_with_lr(c, FA + 0x78, h_resume);
    CHECK(0, "_Unwind_Resume returned (A)");
}
static void f_A(Ctx *c) { nro_catch_call(c, u_A); }

static void u_O(Ctx *c, uint64_t rp) {
    if (rp == FO + O_PAD) goto L_pad;
    prologue(c);
    c->x[19] = 0x190190;
    c->x[30] = FO + O_CALL + 4; f_A(c);
    if (mode == 2) {
        CHECK(dtor_calls == 0, "mode 2: the exception_ptr keeps the object alive after A's end_catch");
        c->x[0] = saved_ptr; call_with_lr(c, FO + O_CALL2 + 4, h_rethrow_primary);
        CHECK(0, "rethrow_primary returned");
    }
    goto out;
L_pad:
    CHECK(c->x[19] == 0x190190, "O's handler sees O's x19 (0x%llx)", (unsigned long long)c->x[19]);
    call_with_lr(c, FO + 0x44, h_begin);
    o_caught++;
    o_caught_ptr = c->x[0];
    o_seen_value = rd32(c->x[0]);
    call_with_lr(c, FO + 0x48, h_end);
    if (mode == 2) { c->x[0] = saved_ptr; call_with_lr(c, FO + 0x4c, h_decref); }   /* the exception_ptr goes away */
out:
    o_after++;
    epilogue(c);
}
static void f_O(Ctx *c) { nro_catch_call(c, u_O); }

static EhResumeFn lookup(uint64_t lp) {
    if (lp == FA + A_PAD || lp == FA + A_RPAD) return u_A;
    if (lp == FC + C_PAD) return u_C;
    if (lp == FO + O_PAD) return u_O;
    return NULL;
}

static uint8_t stack_mem[0x10000] __attribute__((aligned(16)));

static void run(int m, void (*top)(Ctx *)) {
    static Ctx c;
    memset(&c, 0, sizeof c);
    mode = m;
    a_rpad = a_caught = c_cleanups = b_returned = a_after = o_caught = o_after = dtor_calls = 0;
    a_caught_ptr = saved_ptr = o_caught_ptr = 0; a_seen_value = o_seen_value = 0; uncaught_in_handler = 99;
    uint64_t top_sp = (uint64_t)(uintptr_t)(stack_mem + sizeof stack_mem);
    c.x[31] = top_sp; c.x[19] = 0x1234; c.x[29] = 0x5678; c.x[30] = 0;   /* caller: the host (no unwind tables) */
    top(&c);
    CHECK(c.x[31] == top_sp, "mode %d: sp back at the top", m);
    CHECK(c.x[19] == 0x1234 && c.x[29] == 0x5678, "mode %d: caller's x19 / x29 restored (0x%llx 0x%llx)", m,
          (unsigned long long)c.x[19], (unsigned long long)c.x[29]);
    CHECK(!b_returned, "mode %d: the throw did not return", m);
    CHECK(c_cleanups == 1, "mode %d: C's clean-up ran once (%d)", m, c_cleanups);
    CHECK(a_caught == 1, "mode %d: A caught once (%d)", m, a_caught);
    CHECK(a_caught_ptr == thrown_obj && a_seen_value == 0x2a, "mode %d: catch (Base &) gets the object", m);
    CHECK(uncaught_in_handler == 0, "mode %d: no uncaught exception inside the handler (%u)", m, uncaught_in_handler);
    CHECK(dtor_calls == 1, "mode %d: object destroyed once (%d)", m, dtor_calls);
    CHECK(eh_in_flight(&c) == 0, "mode %d: nothing in flight afterwards", m);
}

int main(void) {
    mpj_log_open(".");
    mpj_eh_init();
    build_image();
    eh_set_resume_lookup(lookup);
    eh_set_typeinfo_vtables((uint64_t)(uintptr_t)&vt_class[2], (uint64_t)(uintptr_t)&vt_si[2], (uint64_t)(uintptr_t)&vt_vmi[2], 0);
    h_alloc = mpj_hle_find("__cxa_allocate_exception"); h_throw = mpj_hle_find("__cxa_throw");
    h_begin = mpj_hle_find("__cxa_begin_catch"); h_end = mpj_hle_find("__cxa_end_catch");
    h_resume = mpj_hle_find("_Unwind_Resume"); h_rethrow = mpj_hle_find("__cxa_rethrow");
    h_cur_primary = mpj_hle_find("__cxa_current_primary_exception"); h_rethrow_primary = mpj_hle_find("__cxa_rethrow_primary_exception");
    h_decref = mpj_hle_find("__cxa_decrement_exception_refcount"); h_uncaught = mpj_hle_find("__cxa_uncaught_exceptions");
    CHECK(h_alloc && h_throw && h_begin && h_end && h_resume && h_rethrow && h_cur_primary && h_rethrow_primary && h_decref && h_uncaught,
          "every handler used here is registered");
    if (fails) return 1;
    static const char *const more[] = {"_Unwind_RaiseException", "_Unwind_Resume_or_Rethrow", "_Unwind_DeleteException", "__gxx_personality_v0",
        "_ZSt9terminatev", "__cxa_get_exception_ptr", "__cxa_current_exception_type", "__cxa_uncaught_exception", "__cxa_increment_exception_refcount",
        "__cxa_free_exception", "__cxa_allocate_dependent_exception", "__cxa_free_dependent_exception"};
    for (unsigned i = 0; i < sizeof more / sizeof *more; i++) CHECK(mpj_hle_find(more[i]) != NULL, "%s registered", more[i]);

    /* tables */
    CHECK(eh_register_image(IMG, 0x10000, 0) == 4, "image registered from MOD0 with 4 FDEs");
    EhFunction fn;
    CHECK(eh_find_function(FC + 0x24, &fn) && fn.start == FC && fn.end == FC + SZ && fn.lsda == lsda_c && fn.fde == fde_at[1], "function of C+0x24");
    CHECK(eh_find_function(FB + 0x10, &fn) && fn.start == FB && fn.lsda == 0, "B has no LSDA");
    CHECK(!eh_find_function(IMG + 0x800, &fn), "no function below the first FDE");
    CHECK(!eh_find_function(FO + SZ + 4, &fn), "no function past the last one");

    /* personality: an object without this runtime's header (unknown origin) only matches catch (...) */
    Ctx pc; memset(&pc, 0, sizeof pc);
    uint64_t foreign = (uint64_t)(uintptr_t)stack_mem + 0x100;
    EhPad pad;
    CHECK(eh_personality(&pc, FA + A_CALL, foreign, &pad) == EH_NONE, "unknown exception: catch (Base &) does not match");
    CHECK(eh_personality(&pc, FO + O_CALL, foreign, &pad) == EH_HANDLER && pad.landing_pad == FO + O_PAD, "unknown exception: catch (...) matches");
    CHECK(eh_personality(&pc, FO + O_CALL2, foreign, &pad) == EH_HANDLER, "O's second call site is covered too");
    CHECK(eh_personality(&pc, FC + C_CALL, foreign, &pad) == EH_CLEANUP && pad.landing_pad == FC + C_PAD, "C's call site: clean-up");
    CHECK(eh_personality(&pc, FC + C_RESUME, foreign, &pad) == EH_NONE, "C's _Unwind_Resume call site: nothing");
    CHECK(eh_personality(&pc, FB + B_THROW, foreign, &pad) == EH_NONE, "B: no LSDA");

    run(0, f_A);
    CHECK(a_after == 1, "mode 0: A continued after its handler (%d)", a_after);
    run(1, f_O);
    CHECK(o_caught == 1 && o_caught_ptr == thrown_obj && o_seen_value == 0x2a, "mode 1: O caught the rethrown object (%d)", o_caught);
    CHECK(a_after == 0 && o_after == 1, "mode 1: A left by the rethrow, O continued (%d %d)", a_after, o_after);
    CHECK(a_rpad == 1, "mode 1: A's clean-up around the rethrow ran (%d)", a_rpad);
    run(2, f_O);
    CHECK(saved_ptr == thrown_obj, "mode 2: current_primary_exception is the object");
    CHECK(a_after == 1 && o_after == 1, "mode 2: A finished after its handler, O after its own (%d %d)", a_after, o_after);
    CHECK(o_caught == 1 && o_caught_ptr == thrown_obj && o_seen_value == 0x2a, "mode 2: O caught the rethrown exception_ptr object");

    /* many throws: catch records and states do not pile up */
    for (int i = 0; i < 20000; i++) { run(0, f_A); if (fails) break; }
    printf("eh_test: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
