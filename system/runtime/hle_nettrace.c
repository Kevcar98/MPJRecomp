/* SPDX-License-Identifier: GPL-3.0-or-later
 * Online research, step 2 (NOTES > "Online between two copies of the recomp"): a trace of the game's session layer.
 * Every function of the engine's network module (main's exports, also in system/hle/overrides.txt) reaches trace_call, which runs the
 * lifted function unchanged and logs it to run/net.log (thread, x0..x5 at entry, any argument that points at a short text,
 * the result, the caller) when the call is new for that caller or its result changed. First 20000 lines. Nothing else changes; without network calls nothing is written. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

static int text_at(uint64_t a, char *out, size_t n) {   /* a printable NUL-terminated text of 1..n-1 bytes at a guest address */
    if (a < 0x1000 || !mpj_mem_find(a)) return 0;
    const unsigned char *p = (const unsigned char *)(uintptr_t)a;
    size_t i = 0;
    for (; i + 1 < n; i++) { if (!p[i]) break; if (p[i] < 0x20 || p[i] > 0x7E) return 0; out[i] = (char)p[i]; }
    out[i] = 0;
    return i > 0 && !p[i];
}

/* MPJ_PIA_INIT=1 (Pia track step 1, with MPJ_NPLN_PROBE): Pia is set up by the engine only after a real NPLN login. At
 * the first faked is-connected the engine's own set-up routine (f:d2a558f26e810758, the one its module vtable slot reaches) is
 * run here on nn::bezel::NetworkModule::g_Module's object, so Pia's instance exists when the room is created. */
static void pia_init(Ctx *c) {
    uint64_t g = 0, self = 0;
    if (!mpj_lookup_global("_ZN2nn5bezel13NetworkModule8g_ModuleE", &g) || !mpj_mem_find(g)) { mpj_log("pia init: g_Module not found"); return; }
    memcpy(&self, (void *)(uintptr_t)g, 8);
    void (*setup)(Ctx *) = mpj_lookup_fn(MPJ_KEY("f:d2a558f26e810758"));
    if (!self || !setup) { mpj_log("pia init: engine module %llx, set-up %p: skipped", (unsigned long long)self, (void *)setup); return; }
    uint64_t save[31]; memcpy(save, c->x, sizeof save);
    uint64_t sp = c->x[31];
    c->x[0] = self; c->x[30] = 0;
    mpj_log("pia init: running the engine's Pia set-up (f:d2a558f26e810758) on module %llx", (unsigned long long)self);
    setup(c);
    uint64_t pia = 0; memcpy(&pia, (void *)(uintptr_t)MPJ_KEY("d:f:9c1ab797f23143b8@1"), 8);
    mpj_log("pia init: done, Pia instance %llx", (unsigned long long)pia);
    memcpy(c->x, save, sizeof save); c->x[31] = sp;
}

/* MPJ_NET_DBRK=1 (Pia track): data breakpoints on the engine network module's mode (+40) and connection state (+44)
 * (nn::bezel::NetworkModule: *g_Module, its impl at +8; read by f:864851ddb18a80a2/5 / f:fc17079e1f329fb6/5): every write is logged to
 * run/dbrk.log with the writer and its caller. Armed at the first traced network call. */
static void net_dbrk(void) {
    static volatile LONG done;
    if (!getenv("MPJ_NET_DBRK") || InterlockedExchange(&done, 1)) return;
    uint64_t g = 0, mod = 0, impl = 0;
    if (!mpj_lookup_global("_ZN2nn5bezel13NetworkModule8g_ModuleE", &g)) return;
    memcpy(&mod, (void *)(uintptr_t)g, 8);
    if (mod && mpj_mem_find(mod)) memcpy(&impl, (void *)(uintptr_t)(mod + 8), 8);
    if (!impl || !mpj_mem_find(impl)) { mpj_log("net dbrk: engine network module not there yet (%llx)", (unsigned long long)mod); InterlockedExchange(&done, 0); return; }
    void mpj_databrk_set(const uint64_t *, int);
    uint64_t w[1] = {impl + 40};
    uint32_t mode, state; memcpy(&mode, (void *)(uintptr_t)(impl + 40), 4); memcpy(&state, (void *)(uintptr_t)(impl + 44), 4);
    mpj_log("net dbrk: engine network impl %llx: mode %u, connection state %u now; watching writes", (unsigned long long)impl, mode, state);
    mpj_databrk_set(w, 1);
}

/* runs the lifted guest function at addr with x0..x2 and x8 (result buffer) set; every register is restored after, the
 * guest's x0 is returned */
static uint64_t guest_call(Ctx *c, uint64_t addr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t x8) {
    void (*fn)(Ctx *) = mpj_lookup_fn(addr);
    if (!fn) { mpj_log("pia local: no lifted function at %llx", (unsigned long long)addr); return ~0ull; }
    uint64_t save[32]; memcpy(save, c->x, sizeof save);
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[8] = x8; c->x[30] = 0;
    fn(c);
    uint64_t r = c->x[0];
    memcpy(c->x, save, sizeof save);
    return r;
}
/* the address of a symbol of main by its h: key (main's own symbol table), 0 if none; for code not in gen/hle_keys.txt */
static uint64_t main_sym_by_key(const char *key) {
    MpjModule *m = mpj_module_named("main");
    if (!m || !m->dyn_syms) return 0;
    char k[24];
    for (int i = 0; i < m->dyn_count; i++) {
        if (!m->dyn_syms[i].defined || !m->dyn_syms[i].name || !m->dyn_syms[i].name[0]) continue;
        mpj_name_key(m->dyn_syms[i].name, k);
        if (!strcmp(k, key)) return m->im->base + m->dyn_syms[i].value;
    }
    return 0;
}
/* 1 if module m imports (needs from another module) the symbol with this h: key; cached per module load */
static int module_imports_key(MpjModule *m, const char *key) {
    static struct { MpjModule *m; uint64_t base; int yes; } cache[16]; static int nc;
    for (int i = 0; i < nc; i++) if (cache[i].m == m && cache[i].base == m->im->base) return cache[i].yes;
    int yes = 0; char k[24];
    for (int i = 0; m->dyn_syms && i < m->dyn_count && !yes; i++) {
        if (m->dyn_syms[i].defined || !m->dyn_syms[i].name || !m->dyn_syms[i].name[0]) continue;
        mpj_name_key(m->dyn_syms[i].name, k);
        if (!strcmp(k, key)) yes = 1;
    }
    int slot = nc < 16 ? nc++ : 0;
    cache[slot].m = m; cache[slot].base = m->im->base; cache[slot].yes = yes;
    return yes;
}
static uint64_t guest_call4(Ctx *c, uint64_t addr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t x8) {
    void (*fn)(Ctx *) = mpj_lookup_fn(addr);
    if (!fn) { mpj_log("pia local: no lifted function at %llx", (unsigned long long)addr); return ~0ull; }
    uint64_t save[32]; memcpy(save, c->x, sizeof save);
    c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[8] = x8; c->x[30] = 0;
    fn(c);
    uint64_t r = c->x[0];
    memcpy(c->x, save, sizeof save);
    return r;
}

/* ---- MPJ_PIA_LOCAL=1: the local route (NOTES > "Local route: Pia creates an ldn network") ----
 * Pia keeps one network facade (global d:f:ff7ccd209acc7776@2). The engine's connect job (f:1411f6ceb368d3ee) normally:
 *   configure f:c5b46c65ffc73e01: NplndService slot 2 (f:93502403727f3326) on impl+304 -> facade = NplndFacade;
 *   session start f:dfbe15d91b9eac63 (mode 0 here -> LocalNetworkFactory, hooked above);
 *   connect: NplndService slot 21 (+168, f:c55735cd00017ce2) and slot 10 (+80, f:20103692a80f4eff); then it polls slot 11
 *   (+88, f:3e2db72fe61350f7, done?) and slot 12 (+96, f:45ff9b33a77624cd, result).
 * Under MPJ_PIA_LOCAL the configure runs LocalService slot 2 (f:f7740597d4fb85bf) on impl+152 instead (facade = LocalFacade),
 * slot 10 asks that facade to create a network (slot 6 = NetFacade::CreateNetworkAsync f:a34b948dd9164739: facade,
 * AsyncContext *, holder whose +8 points at a default LocalCreateNetworkSetting, ctor f:eed560b3af4404c8), and slots 11 / 12
 * report that AsyncContext. Pia then runs NetCreateNetworkJob -> LdnBackgroundProcessJob -> nn::ldn (hle_ldn.c).
 * Guest addresses = host addresses, so the objects live in one host block (Pia results are up to 24 bytes: 64 kept). */
#define PIA_LOCAL_FACADE_VT MPJ_KEY("d:f:77a84f4782c589ee@1+0x10")
static uint8_t *pl_block(void) {           /* 64 KB, zeroed, 16-aligned: AsyncContext, settings, result buffers */
    static uint8_t *b;
    if (!b) b = VirtualAlloc(NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return b;
}
#define PL_CTX     (pl_block() + 0x0000)   /* nn::pia::common::AsyncContext (ctor f:3efd521178979e7c, ~56 bytes) */
#define PL_RES     (pl_block() + 0x0100)   /* result buffer */
#define PL_HOLDER  (pl_block() + 0x0200)
#define PL_NSET    (pl_block() + 0x1000)   /* LocalCreateNetworkSetting (>= 504 bytes) */
#define PL_LSET    (pl_block() + 0x4000)   /* LocalService start-up setting: +8 = a copy of the facade setting */
static int pl_started;                     /* CreateNetworkAsync accepted */
static uint64_t pl_impl;                   /* the engine network impl (configure step x0) */

static uint64_t pl_facade(uint64_t *vt) {
    uint64_t f = 0, v = 0;
    memcpy(&f, (void *)(uintptr_t)MPJ_KEY("d:f:ff7ccd209acc7776@2"), 8);
    if (f && mpj_mem_find(f)) memcpy(&v, (void *)(uintptr_t)f, 8);
    if (vt) *vt = v;
    return f;
}
static void pl_result(const char *what, const uint8_t *r) {
    const uint32_t *w = (const uint32_t *)r;
    mpj_log("pia local: %s -> %08x %08x %08x %08x %08x %08x", what, w[0], w[1], w[2], w[3], w[4], w[5]);
}

/* configure step replaced: returns 1 when it ran instead of the original */
static int pia_local_configure(Ctx *c, const char *n, const uint64_t *x) {
    if (strcmp(n, "f:c5b46c65ffc73e01") || !getenv("MPJ_PIA_LOCAL") || !x[0] || !x[1] || !mpj_mem_find(x[1]) || !pl_block()) return 0;
    pl_impl = x[0];
    uint64_t fs = 0; memcpy(&fs, (void *)(uintptr_t)(x[1] + 40), 8);
    if (!fs || !mpj_mem_find(fs) || !mpj_mem_find(fs + 0x3ff)) { mpj_log("pia local: configure: no facade setting at params+40 (%llx), NPLN back-end kept", (unsigned long long)fs); return 0; }
    memset(PL_LSET, 0, 0x2000);
    memcpy(PL_LSET + 8, (void *)(uintptr_t)fs, 0x400);
    const uint32_t *w = (const uint32_t *)(uintptr_t)fs;
    mpj_log("pia local: configure: facade setting %llx: %08x %08x %08x %08x %08x %08x %08x %08x", (unsigned long long)fs, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    memset(PL_RES, 0, 64);
    guest_call(c, MPJ_KEY("f:f7740597d4fb85bf"), x[0] + 152, (uint64_t)(uintptr_t)PL_LSET, 0, (uint64_t)(uintptr_t)PL_RES);
    pl_result("configure: LocalService start-up (f:f7740597d4fb85bf on impl+152) instead of the NPLN back-end", PL_RES);
    uint64_t vt, f = pl_facade(&vt);
    mpj_log("pia local: facade %llx vtable %llx%s", (unsigned long long)f, (unsigned long long)vt, vt == PIA_LOCAL_FACADE_VT ? " (LocalFacade)" : "");
    /* the engine's mode-0 set-up (f:138597d3cf88def0) then runs LocalService slot 16 (f:041e668871999ebd): nn::ldn::Initialize */
    if (getenv("MPJ_PIA_LOCAL_EARLY")) {       /* otherwise the game's session set-up call runs it (engine mode-0 set-up); twice aborts */
        memset(PL_RES, 0, 64);
        guest_call(c, MPJ_KEY("f:041e668871999ebd"), x[0] + 152, 0, 0, (uint64_t)(uintptr_t)PL_RES);
        pl_result("LocalService slot 16 (f:041e668871999ebd, nn::ldn set-up)", PL_RES);
    }
    return 1;
}

/* asks the LocalFacade (f, vtable vt) to create an ldn network: slot 6 = NetFacade::CreateNetworkAsync f:a34b948dd9164739
 * (facade, AsyncContext *, holder; holder+8 = a LocalCreateNetworkSetting). start_protocol: also run the protocol's
 * Startup first (only needed on the MPJ_PIA_LOCAL_EARLY route; the game's session set-up call does it otherwise).
 * The result is left in PL_RES, the AsyncContext in PL_CTX; pl_started = accepted. */
static void pl_create_network(Ctx *c, uint64_t f, uint64_t vt, int start_protocol) {
        guest_call(c, MPJ_KEY("f:3efd521178979e7c"), (uint64_t)(uintptr_t)PL_CTX, 0, 0, 0);
        memset(PL_NSET, 0, 0x800);
        guest_call(c, MPJ_KEY("f:eed560b3af4404c8"), (uint64_t)(uintptr_t)PL_NSET, 0, 0, 0);
        /* the setting check (f:5e72b689b20f8619): u16 +16 max nodes <= 8 (default 0xffff), u8 +117 passphrase length 16..64
         * (bytes at +53), u16 +502 channel 0 / 1 / 6 / 11 / 36 / 40 / 44 / 48 (default 0 = auto), advertise size < 293 */
        { uint16_t nodes = 8; memcpy(PL_NSET + 16, &nodes, 2); }
        memcpy(PL_NSET + 53, "MPJ-recomp-local", 16); PL_NSET[117] = 16;
        uint64_t *h = (uint64_t *)PL_HOLDER; h[0] = 0; h[1] = (uint64_t)(uintptr_t)PL_NSET;
        const uint32_t *s = (const uint32_t *)PL_NSET;
        mpj_log("pia local: LocalCreateNetworkSetting +0 %08x%08x +8 %08x%08x +16 %08x +24 %08x%08x +32 %08x %08x", s[1], s[0], s[3], s[2], s[4], s[7], s[6], s[8], s[9]);
        {   /* diagnostic: Pia's "connected" test (f:3cbc48c1a29881ce) wants Network+0x1258 (own station address) valid and equal
             * to Network+0x1238 (host address); each = {.., +8 16-byte address, +24 u16 port}. Watch who writes them. */
            uint64_t net = 0; memcpy(&net, (void *)(uintptr_t)(f + 16), 8);
            void mpj_databrk_set(const uint64_t *, int);
            uint64_t w[4] = {net + 0x1240, net + 0x1250, net + 0x1260, net + 0x1270};
            if (net && mpj_mem_find(net)) { mpj_log("pia local: Network %llx: data breakpoints on +0x1240/+0x1250/+0x1260/+0x1270 (run/dbrk.log)", (unsigned long long)net); mpj_databrk_set(w, 4); }
        }
        {   /* the protocol's own Startup (NetProtocol slot 6, f:b65f041354ddee9a: starts its NetEventJob +4600 = the ldn event
             * check, the jobs at +592 / +600, sets +0x11ec) is not run on this route; without it no ldn event is ever read
             * and Pia's WaitConnected times out (NOTES). Run it on the facade's protocol (facade+16) if not started. */
            uint64_t pr = 0, pvt = 0, ps6 = 0; uint8_t started = 1;
            memcpy(&pr, (void *)(uintptr_t)(f + 16), 8);
            if (pr && mpj_mem_find(pr)) { memcpy(&pvt, (void *)(uintptr_t)pr, 8); memcpy(&started, (void *)(uintptr_t)(pr + 0x11ec), 1); }
            if (pvt && mpj_mem_find(pvt)) memcpy(&ps6, (void *)(uintptr_t)(pvt + 48), 8);
            if (start_protocol && pr && ps6 && !started) {
                memset(PL_RES, 0, 64);
                guest_call(c, ps6, pr, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                char w2[120]; snprintf(w2, sizeof w2, "protocol %llx (vtable %llx) Startup, slot 6 main+0x%llx", (unsigned long long)pr, (unsigned long long)pvt, (unsigned long long)(ps6 - 0x7100000000ull));
                pl_result(w2, PL_RES);
            } else mpj_log("pia local: protocol %llx: Startup not run (started flag %u, slot 6 %llx)", (unsigned long long)pr, started, (unsigned long long)ps6);
        }
        uint64_t slot6 = 0; memcpy(&slot6, (void *)(uintptr_t)(vt + 48), 8);
        memset(PL_RES, 0, 64);
        guest_call(c, slot6, f, (uint64_t)(uintptr_t)PL_CTX, (uint64_t)(uintptr_t)PL_HOLDER, (uint64_t)(uintptr_t)PL_RES);
        uint32_t st; memcpy(&st, PL_CTX, 4);
        char what[96]; snprintf(what, sizeof what, "CreateNetworkAsync (LocalFacade slot 6, main+0x%llx), async state %u", (unsigned long long)(slot6 - 0x7100000000ull), st);
        pl_result(what, PL_RES);
        pl_started = *(const uint32_t *)PL_RES == 0;
}

/* NplndService slots 21 / 10 / 11 / 12 answered (x0 = the service, x8 = result where there is one); 1 = answered */
static int pia_local_service(Ctx *c, const char *n) {
    if ((strcmp(n, "f:c55735cd00017ce2") && strcmp(n, "f:20103692a80f4eff") && strcmp(n, "f:3e2db72fe61350f7") && strcmp(n, "f:45ff9b33a77624cd")) ||
        !getenv("MPJ_PIA_LOCAL")) return 0;
    uint64_t vt, f = pl_facade(&vt);
    if (vt != PIA_LOCAL_FACADE_VT || !pl_block()) return 0;
    uint8_t *x8 = (uint8_t *)(uintptr_t)c->x[8];
    if (!strcmp(n, "f:c55735cd00017ce2")) {                /* slot 21: NAT check etc. - nothing to do on a local network */
        mpj_log("pia local: NplndService slot 21 skipped (local)");
        if (c->x[8] && mpj_mem_find(c->x[8])) memset(x8, 0, 24);
        return 1;
    }
    if (!strcmp(n, "f:20103692a80f4eff") && !getenv("MPJ_PIA_LOCAL_EARLY")) {
        /* slot 10: connect. The ldn network cannot be made here: Pia's protocol update needs the transport set up by
         * Pia's session set-up (f:ce44c701612fa0dc <- engine f:138597d3cf88def0 <- the game's session set-up call), which comes after
         * the connection (NOTES). So the connect step succeeds at once; slots 11 / 12 then report done / success. */
        mpj_log("pia local: NplndService slot 10 (connect) answered: success, no network yet (local)");
        if (c->x[8] && mpj_mem_find(c->x[8])) memset(x8, 0, 24);
        pl_started = 0;
        return 1;
    }
    if (!strcmp(n, "f:20103692a80f4eff")) {                /* MPJ_PIA_LOCAL_EARLY: connect -> Pia creates a local (ldn) network */
        pl_create_network(c, f, vt, 1);
        if (c->x[8] && mpj_mem_find(c->x[8])) memcpy(x8, PL_RES, 24);
        return 1;
    }
    if (!strcmp(n, "f:3e2db72fe61350f7")) {                /* slot 11: done? (AsyncContext state 1 = running) */
        uint32_t st = 0; memcpy(&st, PL_CTX, 4);
        static uint32_t last = ~0u;
        if (st != last) { mpj_log("pia local: create network: async state %u", st); last = st; }
        {   /* diagnostic: where every guest thread waits 2 s into the create (Pia gives up after ~4.5 s) */
            static double t0; static int dumped;
            void mpj_report_threads(const char *why);
            if (pl_started && !t0) t0 = mpj_uptime();
            if (pl_started && !dumped && mpj_uptime() - t0 > 2.0) {
                dumped = 1; mpj_report_threads("pia local: 2 s into the network create");
                uint64_t net = 0; memcpy(&net, (void *)(uintptr_t)(f + 16), 8);
                if (net && mpj_mem_find(net)) for (int k = 0; k < 4; k++) {
                    const uint32_t *q = (const uint32_t *)(uintptr_t)(net + 0x1230 + 16 * k);
                    mpj_log("pia local: Network+0x%x: %08x %08x %08x %08x", 0x1230 + 16 * k, q[0], q[1], q[2], q[3]);
                }
            }
        }
        c->x[0] = !pl_started || st != 1;
        return 1;
    }
    if (!strcmp(n, "f:45ff9b33a77624cd")) {                /* slot 12: the result (AsyncContext +4; nothing started = success) */
        if (!pl_started) memset(PL_CTX, 0, 64);
        if (c->x[8] && mpj_mem_find(c->x[8])) memcpy(x8, PL_CTX + 4, 16);
        pl_result("create network: result", PL_CTX + 4);
        return 1;
    }
    return 0;
}

/* MPJ_PIA_LOCAL=1, Create Room: the engine's create-session call normally asks NPLN's matchmaking server for a
 * room. Here the LocalFacade creates an ldn network instead (Pia's transport and protocol are up by then: the game's
 * session set-up call ran the engine's mode-0 set-up). create-result call answers 0. While the game polls, the create's
 * AsyncContext state is logged on change, and 3 s in the protocol's own / host station addresses. 1 = answered. */
static int pl_room;
/* per-room state, reset at every create-session call / search / join: a second room in one run (leave, create again)
 * found the first room's flags set - create-result call said "done" before the new room existed, so the host's
 * menu never accepted join requests (2026-11-27, first two-PC test) */
static uint32_t pl_lastm = ~0u, gu_lastm = ~0u, gu_lastc = ~0u;
static int pl_bexstate_done;
static uint64_t pl_mesh;
static uint64_t pl_open_sess;
static int pl_setup_done;                  /* host: the room's set-up after its mesh create ran (to-fix 5) */
static int pl_room_up;                     /* host: mesh created, engine state 6 */              /* host: the session whose participation was opened (session+104 logged) */
static double pl_room_t0;
static uint64_t pl_bex;                    /* the engine's network module this (create-session call x0) */
static uint32_t pl_room_max = 4;           /* the room size the game asked for (create-session call x2) */

/* A' step 2: the stand-in nn::npln::gamesync::GamesyncClient (NOTES > "A' step 1 result"). The game reads only +0x60
 * (the room's maximum participant count); bex holds it as a shared_ptr at bex impl +3800 (object) / +3808 (control
 * block). Host memory, zeroed; the control block's use count is huge so nothing ever frees it, and its vtable points
 * at a guest no-op (f:2fe42bc03800fb45/3353) in case anything calls it. */
#define GS_SIZE 0x1000
static uint8_t *gs_block(void) {
    static uint8_t *b;
    if (!b) b = VirtualAlloc(NULL, 0x4000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return b;
}
#define GS_OBJ   (gs_block() + 0x1000)
#define GS_CTRL  (gs_block() + 0x0100)
#define GS_CTRLVT (gs_block() + 0x0000)
static int gs_is_standin(uint64_t a) { uint64_t o = (uint64_t)(uintptr_t)GS_OBJ; return gs_block() && a >= o && a < o + GS_SIZE; }
static void gs_install(void) {
    if (!pl_bex || !mpj_mem_find(pl_bex) || !gs_block()) { mpj_log("pia local: gamesync stand-in: no bex module, not installed"); return; }
    uint64_t impl = 0; memcpy(&impl, (void *)(uintptr_t)(pl_bex + 40), 8);
    if (!impl || !mpj_mem_find(impl)) return;
    uint64_t *vt = (uint64_t *)GS_CTRLVT;
    for (int i = 0; i < 8; i++) vt[i] = MPJ_KEY("f:2fe42bc03800fb45/3353");                 /* "return" */
    uint64_t ctrl[3] = {(uint64_t)(uintptr_t)GS_CTRLVT, 1ull << 40, 1ull << 40};
    memcpy(GS_CTRL, ctrl, sizeof ctrl);
    uint64_t maxp = pl_room_max ? pl_room_max : 4;
    memcpy(GS_OBJ + 0x60, &maxp, 8);
    uint64_t o = (uint64_t)(uintptr_t)GS_OBJ, cb = (uint64_t)(uintptr_t)GS_CTRL;
    memcpy((void *)(uintptr_t)(impl + 3800), &o, 8);
    memcpy((void *)(uintptr_t)(impl + 3808), &cb, 8);
    mpj_log("pia local: gamesync stand-in client %llx (control %llx) installed at bex impl+3800, max participants %llu", (unsigned long long)o, (unsigned long long)cb, (unsigned long long)maxp);
}
/* the few real client operations bex can call (NOTES table): on the stand-in they do nothing and succeed (x0 0, an x8
 * result zeroed); on anything else the original runs. Every call is logged once per (function, caller). 1 = answered */
static int gs_op(Ctx *c, const char *n) {
    static const char *const k_ops[] = {"f:abcf1fb81bd854ff", "f:23341106d899d10e", "f:3e3326c91cfda491", "f:009d8d1fbf9d661b", "f:a9c3f4224a45a7a9", "f:0e552606e994833e"};
    int hit = 0;
    for (size_t i = 0; i < sizeof k_ops / sizeof *k_ops; i++) if (!strcmp(n, k_ops[i])) hit = 1;
    if (!hit || !getenv("MPJ_PIA_LOCAL")) return 0;
    int mine = gs_is_standin(c->x[0]) || gs_is_standin(c->x[1]);
    static struct { const char *n; uint64_t lr; } seen[64]; static int ns;
    int fresh = 1;
    for (int i = 0; i < ns; i++) if (seen[i].n == n && seen[i].lr == c->x[30]) fresh = 0;
    if (fresh && ns < 64) { seen[ns].n = n; seen[ns].lr = c->x[30]; ns++; }
    if (fresh) mpj_log("pia local: gamesync op %s (x0 %llx x1 %llx, from %llx)%s", n, (unsigned long long)c->x[0], (unsigned long long)c->x[1],
                       (unsigned long long)c->x[30], mine ? ": stand-in, answered (no-op)" : ": not the stand-in, original runs");
    if (!mine) return 0;
    if (c->x[8] && mpj_mem_find(c->x[8])) memset((void *)(uintptr_t)c->x[8], 0, 24);
    c->x[0] = 0;
    return 1;
}
static int pia_local_room(Ctx *c, const char *n) {
    if (!getenv("MPJ_PIA_LOCAL") || getenv("MPJ_PIA_LOCAL_EARLY") || !pl_block()) return 0;
    uint64_t vt, f = pl_facade(&vt);
    if (vt != PIA_LOCAL_FACADE_VT) return 0;
    if (!strcmp(n, "h:0d1dc77f203327ce")) {
        mpj_log("pia local: create-session call -> local room: the LocalFacade creates an ldn network (no NPLN), room size %llu", (unsigned long long)c->x[2]);
        pl_bex = c->x[0]; pl_room_max = (uint32_t)c->x[2];
        { void mpj_ldn_set_room_size(uint16_t); mpj_ldn_set_room_size((uint16_t)pl_room_max); }
        pl_room_up = 0; pl_mesh = 0; pl_lastm = ~0u; pl_bexstate_done = 0; pl_setup_done = 0;
        pl_create_network(c, f, vt, 0);
        pl_room = 1; pl_room_t0 = mpj_uptime();
        c->x[0] = 1;
        return 1;
    }
    if (!pl_room) return 0;
    {   /* the create's partner, facade slot 7 = f:ac6673b41130db18 (facade, u64 *out): when the network's own create has
         * finished it completes the caller's AsyncContext and puts the network handle (f:2d8d7e4a0dd44be3) in *out */
        uint32_t st0 = 0; memcpy(&st0, PL_CTX, 4);
        if (st0 == 1) {
            uint64_t s7 = 0; memcpy(&s7, (void *)(uintptr_t)(vt + 56), 8);
            uint64_t *out = (uint64_t *)(pl_block() + 0x380);
            if (guest_call(c, s7, f, (uint64_t)(uintptr_t)out, 0, 0) & 1) {
                mpj_log("pia local: room network create finished (facade slot 7 main+0x%llx), network %llx", (unsigned long long)(s7 - 0x7100000000ull), (unsigned long long)*out);
                uint32_t st1 = 0; memcpy(&st1, PL_CTX, 4);
                if (st1 == 2) {
                    /* host: the session on the network, as Pia's NPLN room path does it (AttachMeshJob::CreateMesh step
                     * f:1faf0606a1eba897): session = *global (GOT d:f:5cc2e5514607b3e4@45); f:3449c80414a9a19b(session) prepares it, then
                     * Mesh::CreateMeshAsync f:5bb86f0f78430483(*(session+16)) (the mesh's own context at mesh+296) */
                    uint64_t g = 0, sess = 0, mesh = 0;
                    memcpy(&g, (void *)(uintptr_t)MPJ_KEY("d:f:5cc2e5514607b3e4@45"), 8);
                    if (g && mpj_mem_find(g)) memcpy(&sess, (void *)(uintptr_t)g, 8);
                    if (sess && mpj_mem_find(sess)) memcpy(&mesh, (void *)(uintptr_t)(sess + 16), 8);
                    mpj_log("pia local: session %llx, mesh %llx", (unsigned long long)sess, (unsigned long long)mesh);
                    if (sess && mesh && mpj_mem_find(mesh)) {
                        memset(PL_RES, 0, 64);
                        guest_call(c, MPJ_KEY("f:3449c80414a9a19b"), sess, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                        pl_result("session prepare (f:3449c80414a9a19b)", PL_RES);
                        memset(PL_RES, 0, 64);
                        guest_call(c, MPJ_KEY("f:5bb86f0f78430483"), mesh, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                        pl_result("Mesh::CreateMeshAsync (f:5bb86f0f78430483)", PL_RES);
                        pl_room = 2; pl_mesh = mesh;
                    }
                }
            }
        }
    }
    if (pl_room == 2 && pl_mesh && mpj_mem_find(pl_mesh)) {
        uint32_t ms = 0; memcpy(&ms, (void *)(uintptr_t)(pl_mesh + 296), 4);
        uint32_t lastm = pl_lastm;
        if (ms != lastm) {
            mpj_log("pia local: mesh create: async state %u at %.2f s", ms, mpj_uptime());
            if (ms >= 2) pl_result("mesh create: result", (const uint8_t *)(uintptr_t)(pl_mesh + 300));
            /* [mpj] to-fix 5: the set-up below runs once per room, when the mesh we created is done. The game's own error
             * path (after the game's network error request) runs the mesh's async slot again (state 1 -> 2 at the error); taking that
             * for a new mesh ran the station-id copy f:d6a829c2e78e4dea on the session being left: FATAL null +0x30
             * (crash logs 2026-12-05 00:25 and the balloon crash). Later changes are only logged now. */
            int first = ms == 2 && !pl_setup_done;
            if (ms == 2 && pl_setup_done) mpj_log("pia local: mesh async state 2 again after the room's set-up (the game's own leave / error path): left to the game");
            if (first) pl_setup_done = 1;
            if (first) gs_install();                 /* the lobby reads the game-sync client (A' step 2) */
            if (first && !getenv("MPJ_PIA_LOCAL_NOHOSTID")) {
                /* as the NPLN path does when its mesh is attached (f:98470f06100f8e3e): f:d6a829c2e78e4dea(session) copies the
                 * host station id (session+400/+408) and the own one (+464/+472) to +184 / +200, which the engine's
                 * IsHost (f:8175cd20ab855b45) compares, and updates the session's station entries */
                uint64_t g = 0, sess = 0;
                memcpy(&g, (void *)(uintptr_t)MPJ_KEY("d:f:5cc2e5514607b3e4@45"), 8);
                if (g && mpj_mem_find(g)) memcpy(&sess, (void *)(uintptr_t)g, 8);
                if (sess && mpj_mem_find(sess)) { guest_call(c, MPJ_KEY("f:d6a829c2e78e4dea"), sess, 0, 0, 0); mpj_log("pia local: session station ids set (f:d6a829c2e78e4dea)"); }
                if (sess && mpj_mem_find(sess) && !getenv("MPJ_PIA_LOCAL_NOOPEN")) {
                    /* open participation, as the engine's session-entry step f:c0a2bc3726d8b69c does: Pia
                     * Session::OpenParticipationAsync f:80fdbe78437b4328 (OpenCloseParticipationJob; session+104 becomes 1 =
                     * open). A guest's bex session-entry check is that value (engine f:9a8fe6f6dca281b8 -> f:83974f7daff691ff); with 0
                     * the guest's menu leaves the room right after joining (the join fiber's silent leave). */
                    memset(PL_RES, 0, 64);
                    guest_call(c, MPJ_KEY("f:80fdbe78437b4328"), sess, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                    pl_result("Session::OpenParticipationAsync (f:80fdbe78437b4328)", PL_RES);
                    pl_open_sess = sess;
                }
            }
            if (first && pl_impl && mpj_mem_find(pl_impl)) {
                /* bex session-connected check (f:0a4442fd9a5456ae) wants the engine connection state (impl+44, copied to bex
                 * impl+668) == 6 for modes other than 2; the engine's session job sets it through f:2b8fbf2ae2370003 (states
                 * 0..6, posts the state events). Experiment: the host's session exists now, so set 6 the same way. */
                uint32_t old = 0; memcpy(&old, (void *)(uintptr_t)(pl_impl + 44), 4);
                guest_call(c, MPJ_KEY("f:2b8fbf2ae2370003"), pl_impl, 6, 0, 0);
                mpj_log("pia local: engine connection state %u -> 6 (session connected) via f:2b8fbf2ae2370003", old);
                pl_room_up = 1;
            }
            pl_lastm = ms;
        }
        {   /* diagnostic, 3 s after the mesh: what the engine reports to the game's room (IsHost f:8175cd20ab855b45 via the
             * Pia object at global d:f:ebd136352c9a72df@11 +184 host / +200 own station; station count f:ebfe3b462ba1cbb3) */
            static double tm; static int shown;
            if (ms == 2 && !tm) tm = mpj_uptime();
            if (tm && !shown && mpj_uptime() - tm > 3.0 && pl_impl) {
                shown = 1;
                uint64_t host = guest_call(c, MPJ_KEY("f:8175cd20ab855b45"), pl_impl, 0, 0, 0) & 1, cnt = guest_call(c, MPJ_KEY("f:ebfe3b462ba1cbb3"), pl_impl, 0, 0, 0) & 0xffff;
                uint64_t so = 0; memcpy(&so, (void *)(uintptr_t)MPJ_KEY("d:f:ebd136352c9a72df@11"), 8);
                mpj_log("pia local: engine says IsHost %llu, station count %llu; Pia object (global d:f:ebd136352c9a72df@11) %llx", (unsigned long long)host, (unsigned long long)cnt, (unsigned long long)so);
                if (so && mpj_mem_find(so)) for (int k = 0; k < 4; k++) {
                    const uint32_t *q = (const uint32_t *)(uintptr_t)(so + 176 + 16 * k);
                    mpj_log("pia local:   +%d: %08x %08x %08x %08x", 176 + 16 * k, q[0], q[1], q[2], q[3]);
                }
                if (so && mpj_mem_find(so)) for (int k = 0; k < 6; k++) {
                    const uint32_t *q = (const uint32_t *)(uintptr_t)(so + 384 + 16 * k);
                    mpj_log("pia local:   +%d: %08x %08x %08x %08x", 384 + 16 * k, q[0], q[1], q[2], q[3]);
                }
            }
        }
    }
    {   uint32_t st = 0; memcpy(&st, PL_CTX, 4);
        static uint32_t last = ~0u; static int shown;
        if (st != last) { mpj_log("pia local: room network create: async state %u at %.2f s", st, mpj_uptime()); if (st != 1) pl_result("room network create: result", PL_CTX + 4); last = st; }
        if (!shown && mpj_uptime() - pl_room_t0 > 3.0) {
            shown = 1;
            uint64_t net = 0; memcpy(&net, (void *)(uintptr_t)(f + 16), 8);
            if (net && mpj_mem_find(net)) for (int k = 0; k < 4; k++) {
                const uint32_t *q = (const uint32_t *)(uintptr_t)(net + 0x1230 + 16 * k);
                mpj_log("pia local: protocol+0x%x: %08x %08x %08x %08x", 0x1230 + 16 * k, q[0], q[1], q[2], q[3]);
            }
            if (net && mpj_mem_find(net)) {   /* WaitConnected's tests on the protocol */
                uint64_t a = guest_call(c, MPJ_KEY("f:3cbc48c1a29881ce"), net, 0, 0, 0) & 1, b = guest_call(c, MPJ_KEY("f:a30e7bd57beb18f9"), net, 0, 0, 0) & 1,
                         k2 = guest_call(c, MPJ_KEY("f:0172d259e5f294a7"), net, 0, 0, 0) & 0xffff;
                uint8_t f746 = 0; memcpy(&f746, (void *)(uintptr_t)(net + 746), 1);
                mpj_log("pia local: protocol tests: connected (f:3cbc48c1a29881ce) %llu, f:a30e7bd57beb18f9 %llu, f:0172d259e5f294a7 %llu, +746 %u", (unsigned long long)a, (unsigned long long)b, (unsigned long long)k2, f746);
            }
        }
    }
    if (!strcmp(n, "h:c3ca2bdc1cb7c550")) {
        /* the menu's create-session fiber (in the menu module) waits while this is 1, then sets its network manager +184 = 2 (the host
         * accepts join requests in the menu's receive handler only then) if session-connected check. So: 1 until the mesh is
         * up and the engine state is 6, then 0. */
        uint32_t r = pl_room_up ? 0 : 1;
        static uint32_t last = ~0u;
        if (r != last) { mpj_log("pia local: create-result call answers %u", r); last = r; }
        c->x[0] = r;
        return 1;
    }
    return 0;
}

/* MPJ_PIA_LOCAL=1, Join a Room (A' step 3 part 2), the guest. NOTES > "A' step 3 part 2".
 *  - search call: Pia's own ldn search, LdnProtocol slot 20 (f:cf404cdc1a182382: protocol, LocalSearchNetworkSetting
 *    (ctor f:bb8c9c4684949239), SessionPropertyList, max; x8 result), synchronous (nn::ldn::Scan over the ldn link). The list
 *    is ours: +8 u16 count, +10 u16 capacity, +16 -> array of pre-built LocalSessionProperty objects (built as the
 *    search builds its own: f:7445eca96ef1d150, vtable d:f:cf404cdc1a182382@2+0x10, +184 0x480 zeroed, +168 = +804).
 *  - the room list shows objects of bex's own room class (vtable d:f:b7fdd1014f6b0d1e@4+0x78, plain getters: +48 u16 max, +56 u16
 *    count, +106 flag, +224 / +8 / +144 libc++ strings, +248 / +256 member vector empty); search-result call answers
 *    our container {+8 begin, +16 end}; searching check 0 when done.
 *  - join call: LocalFacade slot 8 (ConnectNetworkAsync, the chosen LocalSessionProperty), polled by slot
 *    9; then session prepare f:3449c80414a9a19b and Mesh::JoinMeshAsync f:473aeb0ddc39cb32 (as AttachMeshJob::JoinMesh), then
 *    as on the host: the stand-in gamesync client, station ids (f:d6a829c2e78e4dea), engine connection state 6. */
#define GU_ROOMS 8
static uint8_t *gu_block(void) {
    static uint8_t *b;
    if (!b) b = VirtualAlloc(NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return b;
}
#define GU_LIST   (gu_block() + 0x0000)
#define GU_ARR    (gu_block() + 0x0080)
#define GU_RESC   (gu_block() + 0x0100)              /* the container search-result call answers */
#define GU_SET    (gu_block() + 0x0200)              /* LocalSearchNetworkSetting */
#define GU_RES    (gu_block() + 0x0800)
#define GU_OUT    (gu_block() + 0x0880)
#define GU_PROP(i) (gu_block() + 0x1000 + 0x800 * (i)) /* LocalSessionProperty, ~0x540 bytes each */
#define GU_ROOM(i) (gu_block() + 0x9000 + 0x500 * (i)) /* bex room objects, members at +0x120 (up to 8 x 88 bytes) */
#define GU_ROOMP  (gu_block() + 0x6000)              /* pointers to them (the container's elements) */
static int gu_nrooms, gu_searched, gu_join;          /* gu_join: 1 connecting, 2 joining the mesh, 3 joined */
static uint16_t gu_room_max[GU_ROOMS];               /* [mpj] 2026-12-05: each listed room's size, from the host's offer */
static uint64_t gu_mesh;
static void gu_str(uint8_t *at, const char *s) {     /* a libc++ short string (<= 22 bytes) */
    size_t n = strlen(s); if (n > 22) n = 22;
    memset(at, 0, 24); at[0] = (uint8_t)(n << 1); memcpy(at + 1, s, n);
}
static void gu_search(Ctx *c, uint64_t f) {
    gu_nrooms = 0; gu_searched = 1;
    uint64_t proto = 0, pvt = 0, s20 = 0;
    memcpy(&proto, (void *)(uintptr_t)(f + 16), 8);
    if (proto && mpj_mem_find(proto)) memcpy(&pvt, (void *)(uintptr_t)proto, 8);
    if (pvt && mpj_mem_find(pvt)) memcpy(&s20, (void *)(uintptr_t)(pvt + 160), 8);
    if (!s20) { mpj_log("pia local guest: no LdnProtocol search (protocol %llx)", (unsigned long long)proto); return; }
    memset(gu_block(), 0, 0x7000);
    guest_call(c, MPJ_KEY("f:bb8c9c4684949239"), (uint64_t)(uintptr_t)GU_SET, 0, 0, 0);
    uint64_t *arr = (uint64_t *)GU_ARR;
    for (int i = 0; i < GU_ROOMS; i++) {
        uint8_t *p = GU_PROP(i);
        guest_call(c, MPJ_KEY("f:7445eca96ef1d150"), (uint64_t)(uintptr_t)p, 0, 0, 0);
        uint64_t v = MPJ_KEY("d:f:cf404cdc1a182382@2+0x10"), in = (uint64_t)(uintptr_t)(p + 804);
        memcpy(p, &v, 8); memset(p + 184, 0, 0x480); memcpy(p + 168, &in, 8);
        arr[i] = (uint64_t)(uintptr_t)p;
    }
    uint16_t cap = GU_ROOMS; memcpy(GU_LIST + 10, &cap, 2);
    uint64_t ap = (uint64_t)(uintptr_t)GU_ARR; memcpy(GU_LIST + 16, &ap, 8);
    memset(GU_RES, 0, 64);
    guest_call4(c, s20, proto, (uint64_t)(uintptr_t)GU_SET, (uint64_t)(uintptr_t)GU_LIST, GU_ROOMS, (uint64_t)(uintptr_t)GU_RES);
    uint16_t n = 0; memcpy(&n, GU_LIST + 8, 2);
    pl_result("guest: LdnProtocol search (slot 20)", GU_RES);
    mpj_log("pia local guest: search found %u network(s)", n);
    if (n > GU_ROOMS) n = GU_ROOMS;
    uint64_t *rp = (uint64_t *)GU_ROOMP;
    for (int i = 0; i < n; i++) {
        const uint8_t *net = GU_PROP(i) + 184;           /* the nn::ldn::NetworkInfo the property was built from */
        uint8_t *r = GU_ROOM(i);
        memset(r, 0, 0x500);
        uint64_t v = MPJ_KEY("d:f:b7fdd1014f6b0d1e@4+0x78"); memcpy(r, &v, 8);
        char host[40] = {0}; memcpy(host, net + 0x74, 32);
        char id[24]; snprintf(id, sizeof id, "MPJLOCAL%d", i);
        gu_str(r + 8, id); gu_str(r + 144, host); gu_str(r + 224, host[0] ? host : "Room");
        /* [mpj] 2026-12-05: the host's room size (its offer); was this copy's own last room size (pl_room_max), so a
         * 4-player room showed as 8 here after making an 8-player one, and the join set up an 8-player party sync */
        uint16_t mpj_ldn_offer_room(const uint8_t *);
        uint16_t maxp = mpj_ldn_offer_room(net), cnt = net[0x50 + 0x17];
        gu_room_max[i] = maxp == 4 || maxp == 8 ? maxp : 0;           /* 0: an older host, its size unknown */
        if (!gu_room_max[i]) { mpj_log("pia local guest: room %d: the host sends no room size (an older copy): listed as 4, the menu's size on join", i); maxp = 4; }
        int mpj_ldn_offer_charas(const uint8_t *, uint16_t *);
        uint16_t charas[8]; mpj_ldn_offer_charas(net, charas);
        uint16_t hostch = charas[0];
        memcpy(r + 48, &maxp, 2); memcpy(r + 56, &cnt, 2);
        r[64] = 1;                                       /* slot 7 (+56, f:7ff344cf35f5c593/1): the menu lists only rooms with it set */
        {   /* members: vector +248 / +256 of 88-byte entries (+0 u64 id, +8 u16, +48 libc++ name, +72 u16 character =
             * the menu's icon, +74 u8), read by slot 15 (f:c079946ca9567eba); the menu's list (in the menu module) skips rooms
             * with none. One per node of the network (names from its node table, characters from the host's offer). */
            uint8_t *m0 = r + 0x120; int nm = 0;
            for (int nd = 0; nd < 8; nd++) {
                const uint8_t *node = net + 0x50 + 0x18 + 0x40 * nd;
                if (!node[0xB] && nd) continue;                      /* +0xB: connected */
                if (nd && !node[0]) continue;
                uint8_t *m = m0 + 88 * nm;
                uint64_t mid = 0x4d504a0000000001ull + ((uint64_t)i << 8) + (uint64_t)nd; memcpy(m, &mid, 8);
                char nmn[40] = {0}; memcpy(nmn, node + 0xC, 32);
                gu_str(m + 48, nmn[0] ? nmn : (nd ? "Player" : "Host"));
                if (charas[nd] != 0xffff) memcpy(m + 72, &charas[nd], 2);
                nm++;
            }
            uint64_t mb = (uint64_t)(uintptr_t)m0, me = mb + 88ull * nm;
            memcpy(r + 248, &mb, 8); memcpy(r + 256, &me, 8); memcpy(r + 264, &me, 8);
        }
        rp[i] = (uint64_t)(uintptr_t)r;
        uint64_t lid = 0; memcpy(&lid, net, 8);
        mpj_log("pia local guest: room %d: host \"%s\" (character 0x%x), %u of %u node(s), characters %x %x %x %x, local communication id %016llx", i, host, hostch, cnt, maxp,
                charas[0], charas[1], charas[2], charas[3], (unsigned long long)lid);
    }
    gu_nrooms = n;
    uint64_t b = (uint64_t)(uintptr_t)GU_ROOMP, e = b + 8ull * n;
    memcpy(GU_RESC + 8, &b, 8); memcpy(GU_RESC + 16, &e, 8); memcpy(GU_RESC + 24, &e, 8);
    {   /* the container is an object: after a join the menu calls its slot 2 (x1 0, a clear); all slots: guest no-op */
        uint64_t *cvt = (uint64_t *)(GU_RESC + 0x80), cv = (uint64_t)(uintptr_t)cvt;
        for (int i = 0; i < 16; i++) cvt[i] = MPJ_KEY("f:2fe42bc03800fb45/3353");
        memcpy(GU_RESC, &cv, 8);
    }
}
static int pia_local_guest(Ctx *c, const char *n) {
    if (!getenv("MPJ_PIA_LOCAL") || getenv("MPJ_PIA_LOCAL_EARLY") || !pl_block() || !gu_block()) return 0;
    uint64_t vt, f = pl_facade(&vt);
    if (vt != PIA_LOCAL_FACADE_VT) return 0;
    {   /* participation state of the Pia session (global d:f:ebd136352c9a72df@11 +104: 1 open, 2 closed), logged on change */
        uint64_t so = 0; static uint32_t lastp = ~0u;
        memcpy(&so, (void *)(uintptr_t)MPJ_KEY("d:f:ebd136352c9a72df@11"), 8);
        if (so && mpj_mem_find(so)) {
            uint32_t pv = 0; memcpy(&pv, (void *)(uintptr_t)(so + 104), 4);
            if (pv != lastp) { mpj_log("pia local: session %llx participation (+104) %u at %.2f s", (unsigned long long)so, pv, mpj_uptime()); lastp = pv; }
        }
    }
    {   /* diagnostic: the engine's transfer objects (vector at global d:f:bd178c8f20bf58b4@1 -> {begin, end}); the per-frame drain
         * f:94dab6d6b2fb3548 reads +134 / +133 / +132 to pick receive-only (f:9f4fe9a6260d56d3) or a send path. Logged on change. */
        uint64_t vp = 0; memcpy(&vp, (void *)(uintptr_t)MPJ_KEY("d:f:bd178c8f20bf58b4@1"), 8);
        static char lastd[1024];
        if (vp && mpj_mem_find(vp)) {
            uint64_t b2 = 0, e2 = 0; memcpy(&b2, (void *)(uintptr_t)vp, 8); memcpy(&e2, (void *)(uintptr_t)(vp + 8), 8);
            char d[1024]; int k = 0; d[0] = 0;
            for (uint64_t q = b2; q && q < e2 && q < b2 + 8 * 32 && k < 960; q += 8) {
                uint64_t t = 0; memcpy(&t, (void *)(uintptr_t)q, 8);
                if (!t || !mpj_mem_find(t)) continue;
                uint8_t *tp = (uint8_t *)(uintptr_t)t;
                uint32_t port; memcpy(&port, tp + 12, 4);
                k += snprintf(d + k, sizeof d - k, " [%u: %02x %02x %02x %02x]", port, tp[128], tp[132], tp[133], tp[134]);
            }
            if (strcmp(d, lastd)) { mpj_log("pia local: bex transfers (port: +128 +132 +133 +134):%s", d); strcpy(lastd, d); }
        }
    }
    if ((pl_room_up || gu_join == 3) && pl_bex && mpj_mem_find(pl_bex) && !getenv("MPJ_PIA_LOCAL_NOBEXSTATE")) {
        /* bex's own session state (bex impl+8; per-frame update f:22abf1afc614f9b0, handlers per state from the byte table
         * at d:f:22abf1afc614f9b0@5): 2 / 3 idle, 5 = create running, 6 = join running, 7 = in a session (5 / 6 -> 7 once no
         * create / join job is pending and the engine state copy +668 is 6), 9 = syncing. The real create-session call /
         * join call set 5 / 6; ours answer those calls, so bex stayed 3 and its start-sync call (f:39c0c0d295a643a6,
         * needs 6..9) never started the game-play sync (white screen after a party starts). Set 5 / 6 once, bex
         * moves on by itself. */
        uint64_t bi = 0; memcpy(&bi, (void *)(uintptr_t)(pl_bex + 40), 8);
        if (!pl_bexstate_done && bi && mpj_mem_find(bi)) {
            uint32_t st = 0; memcpy(&st, (void *)(uintptr_t)(bi + 8), 4);
            if (st == 2 || st == 3) {
                uint32_t nst = gu_join == 3 ? 6 : 5;
                memcpy((void *)(uintptr_t)(bi + 8), &nst, 4);
                mpj_log("pia local: bex state %u -> %u (%s), bex moves to 7 (in a session) itself", st, nst, nst == 6 ? "join" : "create");
            }
            pl_bexstate_done = 1;
        }
    }
    if ((pl_room_up || gu_join == 3) && pl_bex && mpj_mem_find(pl_bex)) {
        /* diagnostic, every 5 s in a room: the game-play sync start (the game's start-sync call -> bex process 15) */
        static double tlast; double now = mpj_uptime();
        if (now - tlast > 5.0) {
            tlast = now;
            uint64_t bi = 0; memcpy(&bi, (void *)(uintptr_t)(pl_bex + 40), 8);
            uint64_t st = guest_call(c, MPJ_KEY("f:9e383a0f8fec4dea"), pl_bex, 0, 0, 0) & 1, sy = guest_call(c, MPJ_KEY("f:b36cd4e2a89ff82e"), pl_bex, 0, 0, 0) & 1,
                     sp = guest_call(c, MPJ_KEY("f:f025553ea234ac12"), pl_bex, 0, 0, 0) & 1;
            uint32_t r15 = 0, r14 = 0, r16 = 0, m = 0, s668 = 0;
            if (bi && mpj_mem_find(bi)) { memcpy(&r14, (void *)(uintptr_t)(bi + 4768 + 56), 4); memcpy(&r15, (void *)(uintptr_t)(bi + 4768 + 60), 4); memcpy(&r16, (void *)(uintptr_t)(bi + 4768 + 64), 4); memcpy(&m, (void *)(uintptr_t)(bi + 664), 4); memcpy(&s668, (void *)(uintptr_t)(bi + 668), 4); }
            static char lastd[200]; char d[200];
            uint32_t b8 = 0; if (bi && mpj_mem_find(bi)) memcpy(&b8, (void *)(uintptr_t)(bi + 8), 4);
            snprintf(d, sizeof d, "IsSyncStarting %llu syncing %llu sync-stopping %llu; process results 14 %u 15 %u 16 %u; mode %u state %u; bex state %u",
                     (unsigned long long)st, (unsigned long long)sy, (unsigned long long)sp, r14, r15, r16, m, s668, b8);
            if (strcmp(d, lastd)) { mpj_log("pia local: sync: %s (%.1f s)", d, now); strcpy(lastd, d); }
        }
    }
    if (gu_join == 1) {                                  /* connect: facade slot 9 (facade, u64 *out) */
        uint32_t st = 0; memcpy(&st, PL_CTX, 4);
        if (st == 1) {
            uint64_t s9 = 0; memcpy(&s9, (void *)(uintptr_t)(vt + 72), 8);
            if (guest_call(c, s9, f, (uint64_t)(uintptr_t)GU_OUT, 0, 0) & 1) memcpy(&st, PL_CTX, 4);
        }
        if (st != gu_lastc) { mpj_log("pia local guest: connect network: async state %u at %.2f s", st, mpj_uptime()); if (st >= 2) pl_result("guest: connect network: result", PL_CTX + 4); gu_lastc = st; }
        if (st == 2) {
            uint64_t g = 0, sess = 0, mesh = 0;
            memcpy(&g, (void *)(uintptr_t)MPJ_KEY("d:f:5cc2e5514607b3e4@45"), 8);
            if (g && mpj_mem_find(g)) memcpy(&sess, (void *)(uintptr_t)g, 8);
            if (sess && mpj_mem_find(sess)) memcpy(&mesh, (void *)(uintptr_t)(sess + 16), 8);
            mpj_log("pia local guest: session %llx, mesh %llx", (unsigned long long)sess, (unsigned long long)mesh);
            if (sess && mesh && mpj_mem_find(mesh)) {
                memset(PL_RES, 0, 64);
                guest_call(c, MPJ_KEY("f:3449c80414a9a19b"), sess, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                pl_result("guest: session prepare (f:3449c80414a9a19b)", PL_RES);
                memset(PL_RES, 0, 64);
                guest_call(c, MPJ_KEY("f:473aeb0ddc39cb32"), mesh, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                pl_result("guest: Mesh::JoinMeshAsync (f:473aeb0ddc39cb32)", PL_RES);
                gu_mesh = mesh; gu_join = 2;
            } else gu_join = 9;
        } else if (st == 3) gu_join = 9;
    }
    if (gu_join == 2 && gu_mesh && mpj_mem_find(gu_mesh)) {
        uint32_t ms = 0; memcpy(&ms, (void *)(uintptr_t)(gu_mesh + 296), 4);
        if (ms != gu_lastm) {
            mpj_log("pia local guest: mesh join: async state %u at %.2f s", ms, mpj_uptime());
            if (ms >= 2) pl_result("guest: mesh join: result", (const uint8_t *)(uintptr_t)(gu_mesh + 300));
            gu_lastm = ms;
            if (ms == 2) {
                gs_install();
                uint64_t g = 0, sess = 0;
                memcpy(&g, (void *)(uintptr_t)MPJ_KEY("d:f:5cc2e5514607b3e4@45"), 8);
                if (g && mpj_mem_find(g)) memcpy(&sess, (void *)(uintptr_t)g, 8);
                if (sess && mpj_mem_find(sess)) { guest_call(c, MPJ_KEY("f:d6a829c2e78e4dea"), sess, 0, 0, 0); mpj_log("pia local guest: session station ids set (f:d6a829c2e78e4dea)"); }
                if (sess && mpj_mem_find(sess)) {
                    /* participation (session+104) is set by the joining side itself (Pia's JoinRandomSessionJob does it
                     * after its join; the open / close job; host migration). bex's session-entry check on a guest is that value
                     * (1 = open), else the menu leaves the room. Run the open as on the host; if Pia refuses, its own
                     * setter f:92e553c0fc807d23(session, 1). */
                    memset(PL_RES, 0, 64);
                    guest_call(c, MPJ_KEY("f:80fdbe78437b4328"), sess, 0, 0, (uint64_t)(uintptr_t)PL_RES);
                    pl_result("guest: Session::OpenParticipationAsync (f:80fdbe78437b4328)", PL_RES);
                    uint32_t pv = 0; memcpy(&pv, (void *)(uintptr_t)(sess + 104), 4);
                    if (*(const uint32_t *)PL_RES != 0 && pv != 1) { guest_call(c, MPJ_KEY("f:92e553c0fc807d23"), sess, 1, 0, 0); mpj_log("pia local guest: participation set to 1 with f:92e553c0fc807d23"); }
                }
                if (pl_impl && mpj_mem_find(pl_impl)) {
                    uint32_t old = 0; memcpy(&old, (void *)(uintptr_t)(pl_impl + 44), 4);
                    guest_call(c, MPJ_KEY("f:2b8fbf2ae2370003"), pl_impl, 6, 0, 0);
                    mpj_log("pia local guest: engine connection state %u -> 6 via f:2b8fbf2ae2370003", old);
                }
                gu_join = 3;
            } else if (ms == 3) gu_join = 9;
        }
    }
    if (!strcmp(n, "h:157dc1c6a87fa0ed") ||
        !strcmp(n, "h:d328b9d6657c6e2b")) {
        char k[64] = "";
        text_at(c->x[1], k, sizeof k);
        mpj_log("pia local guest: %s (key \"%s\") -> Pia's ldn search", n, k);
        pl_bex = c->x[0];
        if (gu_join) { mpj_log("pia local guest: new search: the last join (state %d) is over", gu_join); gu_join = 0; gu_mesh = 0; }
        gu_search(c, f);
        c->x[0] = 1;
        return 1;
    }
    if (!strcmp(n, "h:95c7f49e8baf4e32") && gu_join == 3 && pl_bex && mpj_mem_find(pl_bex)) {
        /* diagnostic: bex session-entry check (f:ebeb8ee159c9ef00) on a guest = bex impl+676 == 1, which bex's per-frame sync
         * (f:22abf1afc614f9b0) copies from the engine (f:9a8fe6f6dca281b8: engine impl+44 == 6, then Pia f:83974f7daff691ff = session
         * +104 when the host id differs from the own one). Log the inputs. */
        uint64_t bi = 0; memcpy(&bi, (void *)(uintptr_t)(pl_bex + 40), 8);
        if (bi && mpj_mem_find(bi)) {
            uint32_t st8, m664, s668, e676; uint8_t h680;
            memcpy(&st8, (void *)(uintptr_t)(bi + 8), 4); memcpy(&m664, (void *)(uintptr_t)(bi + 664), 4);
            memcpy(&s668, (void *)(uintptr_t)(bi + 668), 4); memcpy(&e676, (void *)(uintptr_t)(bi + 676), 4); memcpy(&h680, (void *)(uintptr_t)(bi + 680), 1);
            uint64_t eng = pl_impl ? guest_call(c, MPJ_KEY("f:9a8fe6f6dca281b8"), pl_impl, 0, 0, 0) & 0xffffffff : ~0ull;
            uint32_t e44 = 0; if (pl_impl) memcpy(&e44, (void *)(uintptr_t)(pl_impl + 44), 4);
            static int said; if (said++ < 3)
                mpj_log("pia local guest: session-entry check inputs: bex impl+8 %u, +664 mode %u, +668 state %u, +676 entry %u, +680 host %u; engine +44 %u, f:9a8fe6f6dca281b8 -> %llu",
                        st8, m664, s668, e676, h680, e44, (unsigned long long)eng);
            uint64_t so = 0; memcpy(&so, (void *)(uintptr_t)MPJ_KEY("d:f:ebd136352c9a72df@11"), 8);
            if (said <= 1 && so && mpj_mem_find(so)) {
                static const int offs[] = {96, 176, 192, 208, 384, 400, 416, 448, 464};
                for (size_t k = 0; k < sizeof offs / sizeof *offs; k++) {
                    const uint32_t *q = (const uint32_t *)(uintptr_t)(so + offs[k]);
                    mpj_log("pia local guest:   session +%d: %08x %08x %08x %08x", offs[k], q[0], q[1], q[2], q[3]);
                }
            }
        }
    }
    if (!strcmp(n, "h:050a89883acd9555")) {
        /* the local player's character (a u16 in the player record: found by dumping
         * with MPJ_DUMP_PLAYERINFO), given to the ldn link: the host sends it with its room offer, so the guest's room
         * list shows the host's real character (owner, 2026-11-27) */
        void mpj_ldn_set_local_chara(uint16_t);
        uint64_t v = c->x[2], b0 = 0, e0 = 0;
        if (v && mpj_mem_find(v)) { memcpy(&b0, (void *)(uintptr_t)v, 8); memcpy(&e0, (void *)(uintptr_t)(v + 8), 8); }
        if (b0 && e0 > b0 && mpj_mem_find(b0 + 0x4a)) {
            uint16_t ch; memcpy(&ch, (void *)(uintptr_t)(b0 + 0x48), 2);
            mpj_ldn_set_local_chara(ch);
            static uint16_t last = 0xffff; if (ch != last) { mpj_log("pia local: local player character 0x%x (sent with the room offer)", ch); last = ch; }
        }
    }
    if (!strcmp(n, "h:050a89883acd9555") && getenv("MPJ_DUMP_PLAYERINFO")) {
        /* diagnostic: the local players handed to bex (x2 = the engine's vector of player infos: begin / end at +0 / +8?) */
        uint64_t v = c->x[2], b0 = 0, e0 = 0;
        if (v && mpj_mem_find(v)) { memcpy(&b0, (void *)(uintptr_t)v, 8); memcpy(&e0, (void *)(uintptr_t)(v + 8), 8); }
        mpj_log("playerinfo: vector %llx begin %llx end %llx (%lld bytes)", (unsigned long long)v, (unsigned long long)b0, (unsigned long long)e0, (long long)(e0 - b0));
        for (int r = 0; v && r < 4; r++) { const uint32_t *q = (const uint32_t *)(uintptr_t)(v + 16 * r); if (!mpj_mem_find(v + 16 * r)) break; mpj_log("playerinfo:   vec+%02x: %08x %08x %08x %08x", 16 * r, q[0], q[1], q[2], q[3]); }
        for (int r = 0; b0 && mpj_mem_find(b0) && r < 8; r++) { const uint32_t *q = (const uint32_t *)(uintptr_t)(b0 + 16 * r); mpj_log("playerinfo:   [0]+%02x: %08x %08x %08x %08x", 16 * r, q[0], q[1], q[2], q[3]); }
    }
    if (!strcmp(n, "h:9ef158b45e1f73a4") && (pl_room_up || gu_join == 3) && !getenv("MPJ_PIA_LOCAL_NOPROPS")) {
        /* The game's update-room-properties call: the host updates its room's properties on the
         * NPLN matchmaking server when a party starts (the game's play-session function f:99a16873c657113e+0x6fc aborts if it fails).
         * No server on this route: nothing to update, answer success. */
        char t[64] = ""; text_at(c->x[1], t, sizeof t);
        static int said; if (said++ < 5) mpj_log("pia local: update-room-properties call(%lld, \"%s\", %lld) answered true (no NPLN server)", (long long)c->x[0], t, (long long)c->x[2]);
        c->x[0] = 1;
        return 1;
    }
    if (!strcmp(n, "h:05cbb18be9dc84f7") && c->x[30] >= MPJ_KEY("f:99a16873c657113e") && c->x[30] < MPJ_KEY("f:99a16873c657113e+0x810") &&
        (pl_room_up || gu_join == 3) && !getenv("MPJ_PIA_LOCAL_NOMODE2")) {
        /* the game's play-session function (f:99a16873c657113e) aborts unless the network mode matches the game type: mode 0 (local
         * wireless) only takes game type 4, the online party types 1..3 need mode 2 (NPLN). This route runs Pia in mode 0
         * under the online menus, so play-session function alone is told 2. Everything else keeps mode 0. */
        static int said; if (!said++) mpj_log("pia local: network-mode call answered 2 for play-session function (game type %llu)", (unsigned long long)c->x[1]);
        c->x[0] = 2;
        return 1;
    }
    if (!strcmp(n, "h:05cbb18be9dc84f7") && (pl_room_up || gu_join == 3) && !getenv("MPJ_PIA_LOCAL_NOKSMODE")) {
        /* [mpj] to-fix 14: the race mode's arena games keep a list of online players in their net helper (the code from that
         * helper's constructor, h:cd651a76f6ece310, up to the next class, h:a3aa1e229bce334c). Its fill takes the session's
         * player count only in network mode 2 (NPLN), else 1: on this route (mode 0) only player 0 was online, each copy took
         * the other's player as its own, and nobody wrote the games' shared state. So that code alone is told 2 as well. */
        static uint64_t lo, hi; static int looked;
        if (!looked) { looked = 1; lo = main_sym_by_key("h:cd651a76f6ece310"); hi = main_sym_by_key("h:a3aa1e229bce334c");
                       if (!lo || !hi || hi <= lo) { mpj_log("pia local: arena games' net helper not found (%llx..%llx); mode left as is", (unsigned long long)lo, (unsigned long long)hi); lo = hi = 0; } }
        if (lo && c->x[30] >= lo && c->x[30] < hi) {
            static volatile LONG nsaid; if (InterlockedIncrement(&nsaid) <= 8) mpj_log("pia local: network-mode call answered 2 for the arena games' net helper (from +%llx)", (unsigned long long)(c->x[30] - lo));
            c->x[0] = 2;
            return 1;
        }
        /* the arena game modules check the mode themselves before each sync data write / read: a caller in a module that
         * imports that helper's constructor (only those games do) is told 2 as well */
        MpjModule *cm = mpj_module_at(c->x[30]);
        if (cm && cm != mpj_module_named("main") && module_imports_key(cm, "h:cd651a76f6ece310")) {
            static volatile LONG msaid; if (InterlockedIncrement(&msaid) <= 8) mpj_log("pia local: network-mode call answered 2 for an arena game module (%s)", cm->im->name);
            c->x[0] = 2;
            return 1;
        }
    }
    if (!strcmp(n, "h:95c7f49e8baf4e32") && gu_join == 3 && !getenv("MPJ_PIA_LOCAL_NOENTRY")) {
        /* a joined guest: bex's sync (f:22abf1afc614f9b0) takes +676 from the engine (f:9a8fe6f6dca281b8 -> Pia f:83974f7daff691ff) in
         * mode 0, which reports participation only when the session's two station ids at +184 / +200 are equal, i.e.
         * on the host; the NPLN route (mode 2) takes it from the gamesync client instead. So on this route a guest's
         * session-entry check is never true and its join fiber leaves the room. Answer with the guest session's own
         * participation (+104 == 1: open). */
        uint64_t so = 0; uint32_t pv = 0;
        memcpy(&so, (void *)(uintptr_t)MPJ_KEY("d:f:ebd136352c9a72df@11"), 8);
        if (so && mpj_mem_find(so)) memcpy(&pv, (void *)(uintptr_t)(so + 104), 4);
        c->x[0] = pv == 1;
        static int said; if (!said++) mpj_log("pia local guest: session-entry check answered %u (session participation %u)", pv == 1, pv);
        return 1;
    }
    if (!gu_searched) return 0;
    if (!strcmp(n, "h:0df2c0fad7bf6b36")) { c->x[0] = 0; return 1; }
    if (!strcmp(n, "h:a7c0ed56bf83c7e4")) { c->x[0] = 0; return 1; }
    if (!strcmp(n, "h:76bab52a9131683a")) { c->x[0] = (uint64_t)(uintptr_t)GU_RESC; return 1; }
    if (!strcmp(n, "h:765b2e5ef13908a1")) {
        char a[64] = "", b[64] = "";
        text_at(c->x[1], a, sizeof a); text_at(c->x[3], b, sizeof b);
        int at = 0;
        for (int i = 0; i < gu_nrooms; i++) { char id[24]; snprintf(id, sizeof id, "MPJLOCAL%d", i); if (!strcmp(a, id)) at = i; }
        mpj_log("pia local guest: join call(\"%s\", %llu, \"%s\") -> room %d of %d: LocalFacade connect (slot 8)", a, (unsigned long long)c->x[2], b, at, gu_nrooms);
        pl_bex = c->x[0];
        if (!gu_nrooms) { c->x[0] = 0; return 1; }
        /* [mpj] 2026-12-05: the party sync stand-in (gs_install) takes the host's room size, not this copy's last own one */
        if (gu_room_max[at] && (c->x[2] == 4 || c->x[2] == 8) && c->x[2] != gu_room_max[at]) {
            /* a 4-player room from the 8-player list (or the other way): the two copies would be in different modes and
             * the party never starts. Refused: the menu says the join failed. */
            mpj_log("pia local guest: the menu's room size %llu, the host's %u: join refused", (unsigned long long)c->x[2], gu_room_max[at]);
            c->x[0] = 0; return 1;
        }
        pl_room_max = gu_room_max[at] ? gu_room_max[at] : c->x[2] == 4 || c->x[2] == 8 ? (uint32_t)c->x[2] : 4;
        /* slot 8's x2 is asked (its vtable slot 7) for a LocalConnectNetworkSetting (ctor f:fe416fa04698c608: +8 -> the
         * property embedded at +32, passphrase 64 bytes at +1368, its length at +1432). Ours: the found property copied
         * in (its slot 11 = copy), our passphrase; x2 = a small object whose slot 7 is f:5030cacd2cce266e/116 (returns *(x0+8)) */
        uint8_t *cs = gu_block() + 0x7000, *obj = gu_block() + 0x7800, *ovt = gu_block() + 0x7880;
        memset(cs, 0, 0x800);
        guest_call(c, MPJ_KEY("f:fe416fa04698c608"), (uint64_t)(uintptr_t)cs, 0, 0, 0);
        {   uint64_t evt = 0, cp = 0; memcpy(&evt, cs + 32, 8);
            if (evt && mpj_mem_find(evt)) memcpy(&cp, (void *)(uintptr_t)(evt + 88), 8);
            if (cp) guest_call(c, cp, (uint64_t)(uintptr_t)(cs + 32), (uint64_t)(uintptr_t)GU_PROP(at), 0, 0);
            else mpj_log("pia local guest: connect setting: no property copy");
        }
        memcpy(cs + 1368, "MPJ-recomp-local", 16); cs[1432] = 16;
        uint64_t *ov = (uint64_t *)ovt;
        for (int i = 0; i < 16; i++) ov[i] = MPJ_KEY("f:2fe42bc03800fb45/3353");
        ov[7] = MPJ_KEY("f:5030cacd2cce266e/116");
        uint64_t ovp = (uint64_t)(uintptr_t)ovt, csp = (uint64_t)(uintptr_t)cs;
        memcpy(obj, &ovp, 8); memcpy(obj + 8, &csp, 8);
        uint64_t s8 = 0; memcpy(&s8, (void *)(uintptr_t)(vt + 64), 8);
        guest_call(c, MPJ_KEY("f:3efd521178979e7c"), (uint64_t)(uintptr_t)PL_CTX, 0, 0, 0);
        memset(PL_RES, 0, 64);
        guest_call(c, s8, f, (uint64_t)(uintptr_t)PL_CTX, (uint64_t)(uintptr_t)obj, (uint64_t)(uintptr_t)PL_RES);
        uint32_t st; memcpy(&st, PL_CTX, 4);
        char w[96]; snprintf(w, sizeof w, "guest: ConnectNetworkAsync (slot 8 main+0x%llx), async state %u", (unsigned long long)(s8 - 0x7100000000ull), st);
        pl_result(w, PL_RES);
        gu_join = 1; gu_mesh = 0; gu_lastm = ~0u; gu_lastc = ~0u; pl_bexstate_done = 0;
        c->x[0] = 1;
        return 1;
    }
    if (!strcmp(n, "h:53866018e73cbc35")) {
        /* bex keeps process results at impl+4768 + 4 x process; the menu's join fiber waits while it is 1 (running);
         * then the menu's join fiber (in the menu module) takes 4 as joined; anything else goes to its join-missed notice.
         * A failed connect / mesh join answers 2 for now (any value but 1 / 4 is "missed"). */
        uint32_t r = (gu_join == 1 || gu_join == 2) ? 1 : gu_join == 3 ? 4 : 2;
        static uint32_t last = ~0u;
        if (r != last) { mpj_log("pia local guest: join-result call answers %u (join state %d)", r, gu_join); last = r; }
        c->x[0] = r;
        return 1;
    }
    return 0;
}

/* [mpj] 2026-12-05, 8-player online step 1 (NOTES "PLAN ... 8-player online"): trace of the engine's gamesync document
 * functions as the 8-player mode uses them (under MPJ_PIA_LOCAL). Every call goes to run/doc.log (first 4000) with x0..x3
 * and any libc++ string / text an argument points at. Only the entry declare / remove calls are answered (no-op, 0):
 * the declare runs into the NPLN client's data, which the local stand-in does not have (the crash of 2026-12-05);
 * everything else runs as it is, so the log shows where it stops next. MPJ_CA_ALT=1 (experiment): the mode's network
 * set-up is given 1 instead of the game's value, which makes it build its other back-end instead of the documents. */
static int doc_str(uint64_t a, char *out, size_t n) {    /* a libc++ std::string at a (short or long form), or a text */
    if (a < 0x1000 || !mpj_mem_find(a)) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    if (!(p[0] & 1)) {                                  /* short: size << 1 in byte 0, the bytes from +1 */
        size_t len = p[0] >> 1;
        if (len && len < 23 && len < n) {
            for (size_t i = 0; i < len; i++) if (p[1 + i] < 0x20 || p[1 + i] > 0x7E) return text_at(a, out, n);
            memcpy(out, p + 1, len); out[len] = 0; return 1;
        }
    } else {                                            /* long: capacity | 1 at +0, size at +8, the data pointer at +16 */
        uint64_t len = 0, d = 0; memcpy(&len, p + 8, 8); memcpy(&d, p + 16, 8);
        if (len && len < 256 && text_at(d, out, n)) return 1;
    }
    return text_at(a, out, n);
}
static const struct { const char *key, *role; int answer; } k_doc_fns[] = {
    {"f:af0467c326f646fe", "doc create", 0},
    {"f:69cd0c3169827a11", "entry declare", 1},
    {"f:2d9f515626ddf498", "entry remove", 1},
    {"f:6138d1234e5b8f9b", "doc call a", 0},
    {"f:70c5ee1cbc0623c6", "entry get", 0},
    {"f:45f26d9347395fd3", "entry write", 0},
    {"f:4d33de40ba6b1420", "doc call b", 0},
    {"f:78b7a1f66eb7e8a3", "doc call c", 0},
    {"f:a258f7ebf13ee5c3", "doc call d", 0},
    {"f:dedf3247fa9909b2", "mode network init", 0},
    {"f:4589d356a87f8efb", "mode network end", 0},
    {"f:28c09110ddd1ce5d", "mode sync data write", 0},
    {"f:c3e2cd7f57919c63", "mode sync data read", 0},
    {"f:78a972a216f42c3e", "mode network call", 0},
    {"f:a95d1c97963d8b88", "sync seed get", 0},
    {"f:ba7656eebedc1e7a", "shared random seed set", 0},
};
/* [mpj] 2026-12-05: the engine's shared random takes its seed from a getter (f:a95d1c97963d8b88)
 * which pops it from a list the real network fills; the local route never fills it, so the call fails and every copy
 * keeps its own seed (8-player mode: CPU results and places differ between the copies, owner 2026-12-05). Under
 * MPJ_PIA_LOCAL a failed call is answered with mpj_ldn_shared_seed(round, n): round = the 8-player mode's network
 * set-ups so far, n = the calls since the last one; the same on every copy that runs the same game. */
static volatile LONG g_seed_round, g_seed_n;
#define SYNC_KEY_MAX 32
/* [mpj] to-fix 14 step 1: MPJ_SYNCLOG=1 -> run/sync.log: the mode's sync data writes / reads per (op, player, key):
 * the first 8 of each with their bytes, then a summary every 2 s (counts, read hits / misses, last size). */
typedef struct { char key[SYNC_KEY_MAX]; uint32_t player; int op; uint32_t n, hit, size, h; } SyncStat;
static void synclog(int op, uint32_t player, const char *key, const uint8_t *data, size_t size, int ok, uint64_t lr) {
    static SyncStat st[256]; static int ns; static double last;
    static CRITICAL_SECTION cs; static volatile LONG init;
    if (InterlockedCompareExchange(&init, 1, 0) == 0) { InitializeCriticalSection(&cs); InterlockedExchange(&init, 2); }
    while (init != 2) Sleep(0);
    EnterCriticalSection(&cs);
    SyncStat *s = NULL;
    for (int i = 0; i < ns; i++) if (st[i].op == op && st[i].player == player && !strcmp(st[i].key, key)) s = &st[i];
    if (!s && ns < 256) { s = &st[ns++]; memset(s, 0, sizeof *s); s->op = op; s->player = player; snprintf(s->key, sizeof s->key, "%s", key); }
    if (s) {
        s->n++; s->hit += ok ? 1 : 0; s->size = (uint32_t)size;
        /* step 5: also every change of the bytes (all of them, up to 256) and the caller, to follow the host's state
         * writes and what the guest reads of them */
        uint32_t h = 2166136261u ^ (uint32_t)ok;
        for (size_t i = 0; i < size && ok && data; i++) h = (h ^ data[i]) * 16777619u;
        if (s->n <= 8 || h != s->h) {
            s->h = h;
            char hex[3 * 256 + 1] = ""; size_t m = size < 256 ? size : 256;
            for (size_t i = 0; i < m && ok && data; i++) snprintf(hex + 3 * i, 4, "%02x ", data[i]);
            MpjModule *cm = mpj_module_at(lr);
            mpj_log_to("sync.log", "%.2f s %s player %u \"%s\" size %u %s from %s+%llx %s", mpj_uptime(), op ? "get" : "set", player, key, (unsigned)size,
                       ok ? "ok" : "MISS", cm ? cm->im->name : "?", (unsigned long long)(cm ? lr - cm->im->base : lr), hex);
        }
    }
    double now = mpj_uptime();
    if (now - last >= 2.0) {
        last = now;
        mpj_log_to("sync.log", "---- %.1f s summary", now);
        for (int i = 0; i < ns; i++)
            if (st[i].n) mpj_log_to("sync.log", "  %s player %u \"%s\": %u calls, %u ok, size %u", st[i].op ? "get" : "set", st[i].player, st[i].key, st[i].n, st[i].hit, st[i].size);
        for (int i = 0; i < ns; i++) st[i].n = st[i].hit = 0;
    }
    LeaveCriticalSection(&cs);
}
static int doc_trace(Ctx *c, const char *n, void (*fn)(Ctx *)) {   /* 1 = handled (ran or answered) */
    int k = -1;
    for (int i = 0; i < (int)(sizeof k_doc_fns / sizeof *k_doc_fns); i++) if (!strcmp(n, k_doc_fns[i].key)) k = i;
    if (k < 0) return 0;
    static volatile LONG lines;
    uint64_t x[4] = {c->x[0], c->x[1], c->x[2], c->x[3]}, lr = c->x[30];
    if (k == 9 && getenv("MPJ_CA_ALT")) { mpj_log_to("doc.log", "MPJ_CA_ALT: mode network init given 1 (was %llu)", (unsigned long long)(c->x[0] & 1)); c->x[0] = 1; }
    int answered = getenv("MPJ_PIA_LOCAL") && k_doc_fns[k].answer;
    if (k == 9) { InterlockedIncrement(&g_seed_round); InterlockedExchange(&g_seed_n, 0); }
    if (k == 15) { static volatile LONG nl; if (InterlockedIncrement(&nl) <= 200) mpj_log_to("mpj.log", "sync seed: shared random seed %08llx from %llx", (unsigned long long)(x[1] & 0xffffffffu), (unsigned long long)lr); }
    if (k == 14) {
        fn(c);
        if (getenv("MPJ_PIA_LOCAL") && !(c->x[0] & 1) && mpj_mem_find(x[1])) {
            uint32_t r = (uint32_t)g_seed_round, nn = (uint32_t)InterlockedIncrement(&g_seed_n) - 1, seed = mpj_ldn_shared_seed(r, nn);
            memcpy((void *)(uintptr_t)x[1], &seed, 4); c->x[0] = 1;
            static volatile LONG sl; if (InterlockedIncrement(&sl) <= 200) mpj_log_to("mpj.log", "sync seed: the network gave none; shared seed %08x (round %u, call %u)", seed, r, nn);
        }
        answered = 1;
    }
    /* [mpj] step 2+3: under MPJ_PIA_LOCAL the mode's sync data write / read (PlayerID *x0, key text x1, data x2,
     * size x3 -> bool) are answered from the shared table (hle_ldn.c), not the NPLN documents the stand-in lacks */
    char skey[SYNC_KEY_MAX];
    int sync = getenv("MPJ_PIA_LOCAL") && (k == 11 || k == 12) && mpj_mem_find(x[0]) && text_at(x[1], skey, sizeof skey)
               && x[3] <= 256 && (!x[3] || mpj_mem_find(x[2]));
    if (sync) {
        uint32_t player; memcpy(&player, (const void *)(uintptr_t)x[0], 4);
        if (k == 11) { mpj_ldn_sync_set(player, skey, (const uint8_t *)(uintptr_t)x[2], (size_t)x[3]); c->x[0] = 1; }
        else c->x[0] = (uint64_t)mpj_ldn_sync_get(player, skey, (uint8_t *)(uintptr_t)x[2], (size_t)x[3]);
        if (getenv("MPJ_SYNCLOG")) synclog(k == 12, player, skey, (const uint8_t *)(uintptr_t)x[2], (size_t)x[3], k == 11 || (c->x[0] & 1), lr);
        answered = 1;
    } else if (k == 14) ; else if (answered) c->x[0] = 0; else fn(c);
    if (k == 10 && getenv("MPJ_PIA_LOCAL")) mpj_ldn_sync_clear();     /* mode network end: the next round starts empty */
    LONG l = InterlockedIncrement(&lines);
    if (l <= 4000) {
        MpjThread *t = mpj_thread_current();
        mpj_log_to("doc.log", "t%x %.2f s  %s %s (x0 %llx x1 %llx x2 %llx x3 %llx) from %llx -> %llx%s", t ? t->handle : 0, mpj_uptime(),
                   k_doc_fns[k].role, n, (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[3],
                   (unsigned long long)lr, (unsigned long long)c->x[0], sync ? " (shared table)" : answered ? " (answered: no-op)" : "");
        char sbuf[96];
        for (int i = 0; i < 4; i++) if (doc_str(x[i], sbuf, sizeof sbuf)) mpj_log_to("doc.log", "    x%d \"%s\"", i, sbuf);
    } else if (l == 4001) mpj_log_to("doc.log", "(no more lines)");
    return 1;
}

static void trace_call(Ctx *c) {
    static volatile LONG lines;
    net_dbrk();
    /* nm: the running function's name in the player's copy; n: its key (h: of a symbol name, or the f: key the runtime
     * already reports), which every check below compares with (the source names keys only, publishing step 1) */
    const char *nm = mpj_hostfn_current_name(), *n = nm;
    char nk[24];
    if (!(nm[0] && nm[1] == ':')) { mpj_name_key(nm, nk); n = nk; }
    uint64_t a;
    void (*fn)(Ctx *) = (mpj_hle_addr_of_label(nm, &a) || mpj_lookup_global(nm, &a)) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "net trace: the lifted %s is missing", nm);
    uint64_t x[6], lr = c->x[30], x8 = c->x[8];
    for (int i = 0; i < 6; i++) x[i] = c->x[i];
    /* a call is logged when its (function, caller) pair is new or its result differs from last time: the game polls
     * syncing / session-connected check every frame, those show once and then on change */
    static struct { const char *n; uint64_t lr, last; int used; } seen[512];
    static SRWLOCK sl = SRWLOCK_INIT;
    int slot = -1, fresh = 0;
    AcquireSRWLockExclusive(&sl);
    for (int i = 0; i < 512; i++) {
        if (seen[i].used && seen[i].n == nm && seen[i].lr == lr) { slot = i; break; }
        if (!seen[i].used) { seen[i].used = 1; seen[i].n = nm; seen[i].lr = lr; seen[i].last = ~0ull; slot = i; fresh = 1; break; }
    }
    ReleaseSRWLockExclusive(&sl);
    if (strcmp(n, "f:10df4893bbfc58fc") == 0 && getenv("MPJ_NPLN_PROBE") && x[1] && mpj_mem_find(x[1])) {
        /* the connect fiber's error handler (x1 = its result struct; the fiber took the error path because the 32-bit tag
         * at +0 was not 8): the struct as it was, 64 bytes */
        const uint32_t *w = (const uint32_t *)(uintptr_t)x[1];
        mpj_log("npln probe: connect result at %llx: %08x %08x %08x %08x  %08x %08x %08x %08x  %08x %08x %08x %08x  %08x %08x %08x %08x",
                (unsigned long long)x[1], w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]);
    }
    /* probe 4 (MPJ_NPLN_PROBE=1, diagnostic): create-room calls answered without running the game's code (which goes on
     * into NPLN / Pia and needs a server's session data): setup = nothing, create = started, its result = success, the
     * session = connected. What the room screen asks next is the next thing a stand-in has to answer. */
    static const struct { const char *name; uint64_t ret; } k_probe4[] = {
        {"h:050a89883acd9555", 1},
        {"h:0d1dc77f203327ce", 1},
        {"h:c3ca2bdc1cb7c550", 0},
        {"h:9c733f59591e687a", 1},
        {"h:b48528f5d32d15a5", 1},   /* the create fiber waits for it (impl, never ready here) */
        {"h:b7970073b3b8afa7", 1},                       /* after Create: this PC hosts its room */
    };
    /* MPJ_PIA_LOCAL=1 (online, local route): just before the engine's session start (f:dfbe15d91b9eac63, x0 = engine network
     * impl) its network mode (impl+40) is set to 0, so it takes the LocalNetworkFactory (impl+0x90): Pia over nn::ldn
     * (hle_ldn.c) instead of the NPLN back-end the online menu selected (mode 2). */
    if (strcmp(n, "f:dfbe15d91b9eac63") == 0 && getenv("MPJ_PIA_LOCAL") && x[0] && mpj_mem_find(x[0])) {
        uint32_t old = 0, zero = 0;
        memcpy(&old, (void *)(uintptr_t)(x[0] + 40), 4);
        memcpy((void *)(uintptr_t)(x[0] + 40), &zero, 4);
        mpj_log("pia local: engine network mode %u -> 0 (local / ldn) before the session start (MPJ_PIA_LOCAL)", old);
        {   /* the session's max participants (u16 at settings+8 = impl+368): the online menu asks 24 (NPLN rooms); Pia's
             * session check (f:ab265a0dac0ff7c4) wants it <= the factory's maximum, which for ldn is 8 */
            uint16_t maxp; memcpy(&maxp, (void *)(uintptr_t)(x[0] + 368), 2);
            if (maxp > 8) { uint16_t eight = 8; memcpy((void *)(uintptr_t)(x[0] + 368), &eight, 2); mpj_log("pia local: max participants %u -> 8 (ldn)", maxp); }
        }
        for (int k = 0; k < 2; k++) {           /* the engine's back-end objects: impl+288 (mode 1), impl+304 (mode 2) */
            uint64_t obj = 0, vt = 0;
            memcpy(&obj, (void *)(uintptr_t)(x[0] + 288 + 16 * k), 8);
            if (obj && mpj_mem_find(obj)) memcpy(&vt, (void *)(uintptr_t)obj, 8);
            mpj_log("  back-end impl+%d: object %llx vtable %llx (main+0x%llx)", 288 + 16 * k, (unsigned long long)obj, (unsigned long long)vt,
                    (unsigned long long)(vt >= 0x7100000000ull ? vt - 0x7100000000ull : 0));
        }
        for (int r = 0; r < 6; r++) {           /* the session settings block the start hands to Pia: impl+360.. */
            const uint32_t *w = (const uint32_t *)(uintptr_t)(x[0] + 360 + 16 * r);
            mpj_log("  impl+%3d: %08x %08x %08x %08x", 360 + 16 * r, w[0], w[1], w[2], w[3]);
        }
    }
    int probe4 = -1;
    static volatile LONG created;                 /* session-connected check answers 1 only once Create was called */
    if (getenv("MPJ_NPLN_PROBE")) for (int i = 0; i < (int)(sizeof k_probe4 / sizeof *k_probe4); i++) if (!strcmp(n, k_probe4[i].name)) probe4 = i;
    if (probe4 == 0 && getenv("MPJ_PIA_INIT")) probe4 = -1;      /* with Pia set up, the real session set-up call runs */
    if (probe4 == 1) created = 1;
    if ((probe4 == 3 || probe4 == 5) && !created) probe4 = -1;
    if (probe4 >= 0) {
        c->x[0] = k_probe4[probe4].ret;
        static volatile LONG said[8];
        if (!InterlockedExchange(&said[probe4], 1)) mpj_log("npln probe 4: %s answered %llu without the game's code", n, (unsigned long long)k_probe4[probe4].ret);
    } else if (!doc_trace(c, n, fn) && !pia_local_configure(c, n, x) && !pia_local_service(c, n) && !pia_local_guest(c, n) && !pia_local_room(c, n) && !gs_op(c, n))
    fn(c);
    if (strcmp(n, "f:dfbe15d91b9eac63") == 0 && getenv("MPJ_PIA_LOCAL") && x[0] && mpj_mem_find(x[0])) {
        uint32_t r[4] = {0};
        if (x8 && mpj_mem_find(x8)) memcpy(r, (void *)(uintptr_t)x8, 16);
        mpj_log("pia local: session start returned x0 %llx, result (x8 %llx) %08x %08x %08x %08x", (unsigned long long)c->x[0],
                (unsigned long long)x8, r[0], r[1], r[2], r[3]);
    }
    /* Pia track: where Pia keeps its session jobs. The CreateSessionJob (ctor f:a6fb0da06fd0c509) and JoinSessionJob (ctor
     * f:555ad94ae1e70f5e) objects are remembered; after the engine's session start (f:dfbe15d91b9eac63) every 8-byte slot of the engine
     * impl (x0, 0x4000 bytes) and of Pia's instance (global d:f:9c1ab797f23143b8@1, 0x2000 bytes) and one pointer level below that
     * holds one of them is logged (who owns the job, at which offset). */
    {
        static uint64_t jobs[8]; static int njobs;
        if ((!strcmp(n, "f:a6fb0da06fd0c509") || !strcmp(n, "f:555ad94ae1e70f5e")) && njobs < 8) jobs[njobs++] = x[0];
        if (!strcmp(n, "f:dfbe15d91b9eac63") && njobs && getenv("MPJ_PIA_LOCAL")) {
            uint64_t pia = 0; memcpy(&pia, (void *)(uintptr_t)MPJ_KEY("d:f:9c1ab797f23143b8@1"), 8);
            uint64_t roots[2] = {x[0], pia}; size_t sizes[2] = {0x4000, 0x2000};
            for (int r = 0; r < 2; r++) {
                if (!roots[r] || !mpj_mem_find(roots[r])) continue;
                for (size_t o1 = 0; o1 < sizes[r]; o1 += 8) {
                    uint64_t v; memcpy(&v, (void *)(uintptr_t)(roots[r] + o1), 8);
                    for (int j = 0; j < njobs; j++) if (v == jobs[j]) mpj_log("pia jobs: %s+0x%zx holds job %d (%llx)", r ? "pia" : "impl", o1, j, (unsigned long long)v);
                    if (v > 0x1000000000ull && mpj_mem_find(v) && mpj_mem_find(v + 0x400)) {
                        for (size_t o2 = 0; o2 < 0x400; o2 += 8) {
                            uint64_t w; memcpy(&w, (void *)(uintptr_t)(v + o2), 8);
                            for (int j = 0; j < njobs; j++) if (w == jobs[j]) mpj_log("pia jobs: *(%s+0x%zx)+0x%zx holds job %d (%llx)", r ? "pia" : "impl", o1, o2, j, (unsigned long long)w);
                        }
                    }
                }
            }
            for (int j = 0; j < njobs; j++) { uint64_t vt = 0; memcpy(&vt, (void *)(uintptr_t)jobs[j], 8); mpj_log("pia jobs: job %d at %llx, vtable main+0x%llx", j, (unsigned long long)jobs[j], (unsigned long long)(vt - 0x7100000000ull)); }
        }
    }
    /* MPJ_NIFM_FAKE=1: the game's mirror check answers false. The online menu's connect fiber
     * (the menu's NPLN connect fiber) first runs the UGC-store mirror, an NPLN download that fails without a server (error
     * 2321-4992) and makes the fiber give up before the engine's connect call. Without it the fiber goes on to
     * connect call, which starts the engine's connect job (Pia set-up, session in the engine's network mode). */
    if (strcmp(n, "h:11cc0894a72996b7") == 0 && mpj_net_fake() && (c->x[0] & 1)) {
        static volatile LONG said;
        if (!InterlockedExchange(&said, 1)) mpj_log("online: UGC-store mirror skipped (mirror check -> 0, MPJ_NIFM_FAKE)");
        c->x[0] = 0;
    }
    /* MPJ_NPLN_PROBE=1 (online approach (a) step 3, diagnostic): f:5d1f74225fa6faad turns an NPLN status (gRPC-style; 14 =
     * UNAVAILABLE after the failed server lookup) into the nn::Result the game shows (0x270141 = 2321-4992). Answer
     * success instead, to see what the game does after a connect that "worked". */
    /* probe 3: the engine's is-connected call is (impl = this+40) impl->state(+8) in 2..10 and impl->connected(+668) != 0;
     * the NPLN module never gets there without a server, so with the probe it answers connected */
    if (strcmp(n, "h:738213d3ed2684c2") == 0 && getenv("MPJ_NPLN_PROBE") && !c->x[0]) {
        static volatile LONG said;
        if (!InterlockedExchange(&said, 1)) {
            mpj_log("npln probe: the engine's is-connected call answers 1 (MPJ_NPLN_PROBE)");
            if (getenv("MPJ_PIA_INIT")) pia_init(c);
        }
        c->x[0] = 1;
    }
    if (strcmp(n, "f:5d1f74225fa6faad") == 0 && c->x[0] && getenv("MPJ_NPLN_PROBE")) {
        mpj_log("npln probe: status %llu -> result 0x%llx replaced by 0 (MPJ_NPLN_PROBE)", (unsigned long long)x[0], (unsigned long long)c->x[0]);
        c->x[0] = 0;
    }
    if ((!strcmp(n, "f:b32635a32276da0a") || !strcmp(n, "f:ad3220780ec4b9ed")) && x8 && mpj_mem_find(x8)) {
        /* the engine's transfer's receive (Pia f:490c7753e1c74e8a: protocol, out constant id {u64, u16}, buffer, out size, max);
         * 0x2c09 = nothing waiting. Every received message is logged (first 200). */
        uint32_t r0; memcpy(&r0, (void *)(uintptr_t)x8, 4);
        static volatile LONG got;
        if (r0 == 0 && InterlockedIncrement(&got) <= 200) {
            uint64_t from = 0; uint16_t fp = 0; uint32_t sz = 0;
            if (x[1] && mpj_mem_find(x[1])) { memcpy(&from, (void *)(uintptr_t)x[1], 8); memcpy(&fp, (void *)(uintptr_t)(x[1] + 8), 2); }
            if (x[3] && mpj_mem_find(x[3])) memcpy(&sz, (void *)(uintptr_t)x[3], 4);
            mpj_log_to("net.log", "t? %.2f s  bex receive (%s, protocol %llx): %u bytes from station %016llx/%04x", mpj_uptime(), n, (unsigned long long)x[0], sz, (unsigned long long)from, fp);
            if (getenv("MPJ_NET_DUMP") && x[2] && mpj_mem_find(x[2]) && sz && sz <= 0x4018) {   /* the message, in hex */
                const uint8_t *m = (const uint8_t *)(uintptr_t)x[2];
                for (uint32_t o = 0; o < sz; o += 32) {
                    char h[100]; int k = 0;
                    for (uint32_t j = o; j < sz && j < o + 32; j++) k += snprintf(h + k, sizeof h - k, "%02x", m[j]);
                    mpj_log_to("net.log", "      %04x: %s", o, h);
                }
            }
        }
    }
    if ((!strcmp(n, "f:1e3eed3d04c1b6e8") || !strcmp(n, "f:4d7ed1f97f5a1d02")) && x8 && mpj_mem_find(x8)) {
        /* the engine's transfer's sends (EventProtocol): every one logged with its Pia result (first 200) */
        uint32_t r[2]; memcpy(r, (void *)(uintptr_t)x8, 8);
        static volatile LONG sent;
        if (InterlockedIncrement(&sent) <= 200) {
            uint64_t to = 0; uint16_t tp = 0;
            if (!strcmp(n, "f:1e3eed3d04c1b6e8") && x[1] && mpj_mem_find(x[1])) { memcpy(&to, (void *)(uintptr_t)x[1], 8); memcpy(&tp, (void *)(uintptr_t)(x[1] + 8), 2); }
            mpj_log_to("net.log", "t? %.2f s  bex send %s (x1 %llx x2 %llx): to %016llx/%04x -> result %08x %08x", mpj_uptime(), !strcmp(n, "f:1e3eed3d04c1b6e8") ? "to one" : "to all",
                       (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)to, tp, r[0], r[1]);
        }
    }
    int changed = slot < 0 || fresh || seen[slot].last != c->x[0];
    /* per-frame functions whose x0 differs every call: only the first call per caller, or the 20000-line log is gone
     * before anything interesting happens */
    if (!strcmp(n, "f:64ae2a13295ef556") || !strcmp(n, "f:306accbe89eced0c") || !strcmp(n, "f:1ae05ae4b4b1e6d3") || !strcmp(n, "f:a2528176ae4cf0d4") ||
        !strcmp(n, "f:94dab6d6b2fb3548") || !strcmp(n, "f:b32635a32276da0a") || !strcmp(n, "f:3ecc69bcb1e78692") || !strcmp(n, "f:2e7c529d4c4c1449"))
        changed = fresh;
    if (slot >= 0) seen[slot].last = c->x[0];
    if (!changed) return;
    LONG k = InterlockedIncrement(&lines);
    MpjThread *t = mpj_thread_current();
    if (k <= 20000) {
        uint64_t off = 0;
        const char *caller = mpj_symbolize(lr, &off);
        mpj_log_to("net.log", "t%x %.2f s  %s (%llx, %llx, %llx, %llx, %llx, %llx)   from %s+0x%llx", t ? t->handle : 0, mpj_uptime(), n,
                   (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[3],
                   (unsigned long long)x[4], (unsigned long long)x[5], caller ? caller : "?", (unsigned long long)off);
        char s[96];
        for (int i = 1; i < 6; i++) if (text_at(x[i], s, sizeof s)) mpj_log_to("net.log", "    x%d text \"%s\"", i, s);
        mpj_log_to("net.log", "    -> %llx", (unsigned long long)c->x[0]);
        if (!strncmp(n, "f:", 2) && x8 && mpj_mem_find(x8)) {   /* the unnamed functions here (Pia's) return nn::pia::Result through x8 */
            uint32_t r[4]; memcpy(r, (void *)(uintptr_t)x8, 16);
            mpj_log_to("net.log", "    pia result (x8 %llx): %08x %08x %08x %08x", (unsigned long long)x8, r[0], r[1], r[2], r[3]);
        }
    }
}

/* [mpj] to-fix 14 step 3: MPJ_RANDLOG=1 -> run/rand.log: every call of the engine's shared random (range, integer and float)
 * that reaches the host through an import (the game modules' calls): call number, caller (module + offset), arguments, result.
 * Two copies that run the same game should log the same lines; the first line that differs is where they part. */
static void rand_trace(Ctx *c) {
    const char *nm = mpj_hostfn_current_name(), *n = nm;
    char nk[24];
    if (!(nm[0] && nm[1] == ':')) { mpj_name_key(nm, nk); n = nk; }
    uint64_t a;
    void (*fn)(Ctx *) = (mpj_hle_addr_of_label(nm, &a) || mpj_lookup_global(nm, &a)) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "rand trace: the lifted %s is missing", nm);
    static int told[2];
    if (getenv("MPJ_RANDLOG") && !told[n[2] == '5']) { told[n[2] == '5'] = 1; MpjModule *fm = mpj_module_at(a); mpj_log_to("rand.log", "%s at %s+%llx", n, fm ? fm->im->name : "?", (unsigned long long)(fm ? a - fm->im->base : a)); }
    int isf = !strcmp(n, "h:5e5514583b06126b");
    uint64_t lr = c->x[30], x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];   /* which of x0..x2 hold the range is not pinned yet: log all three */
    float f0 = c->v[0].f[0], f1 = c->v[1].f[0];
    /* MPJ_RANDLOG=2 (local diagnostic): where the value comes from: this+8 -> +8 is the generator, its vtable slot 7
     * the range call; the generator's first words before the call, for the first calls */
    static volatile LONG dseq;
    uint64_t g = 0, gw[8] = {0};
    const char *rl = getenv("MPJ_RANDLOG");
    if (rl && rl[0] == '2' && InterlockedIncrement(&dseq) <= 400) {
        uint64_t i1 = 0;
        if (mpj_mem_find(x0)) memcpy(&i1, (void *)(uintptr_t)(x0 + 8), 8);
        if (i1 && mpj_mem_find(i1)) memcpy(&g, (void *)(uintptr_t)(i1 + 8), 8);
        if (g && mpj_mem_find(g)) memcpy(gw, (void *)(uintptr_t)g, sizeof gw);
    }
    fn(c);
    if (g && gw[0] && mpj_mem_find(gw[0])) {
        uint64_t s7 = 0, w2[8];
        memcpy(&s7, (void *)(uintptr_t)(gw[0] + 56), 8);
        memcpy(w2, (void *)(uintptr_t)g, sizeof w2);
        MpjModule *vm = mpj_module_at(s7);
        mpj_log_to("rand.log", "gen %llx slot7 %s+%llx before %llx %llx %llx %llx %llx %llx %llx after %llx %llx %llx %llx %llx %llx %llx",
                   (unsigned long long)g, vm ? vm->im->name : "?", (unsigned long long)(vm ? s7 - vm->im->base : s7),
                   (unsigned long long)gw[1], (unsigned long long)gw[2], (unsigned long long)gw[3], (unsigned long long)gw[4], (unsigned long long)gw[5], (unsigned long long)gw[6], (unsigned long long)gw[7],
                   (unsigned long long)w2[1], (unsigned long long)w2[2], (unsigned long long)w2[3], (unsigned long long)w2[4], (unsigned long long)w2[5], (unsigned long long)w2[6], (unsigned long long)w2[7]);
    }
    if (!getenv("MPJ_RANDLOG")) return;
    static volatile LONG seq;
    LONG s = InterlockedIncrement(&seq);
    if (s > 200000) return;
    MpjModule *m = mpj_module_at(lr);
    uint64_t off = m ? lr - m->im->base : lr;
    if (isf) mpj_log_to("rand.log", "%ld %.2f s %s+%llx F(%g, %g) -> %g", s, mpj_uptime(), m ? m->im->name : "?", (unsigned long long)off, f0, f1, c->v[0].f[0]);
    else mpj_log_to("rand.log", "%ld %.2f s %s+%llx I(%u, %u, %u) -> %u", s, mpj_uptime(), m ? m->im->name : "?", (unsigned long long)off,
                    (unsigned)x0, (unsigned)x1, (unsigned)x2, (unsigned)c->x[0]);
}

/* [mpj] to-fix 14 step 4: MPJ_DTLOG=1 -> run/dt.log: the engine's frame time as the game modules read it (calls through
 * imports). Logs a line when the value changes (with how many calls returned the previous one) and the caller module, so two
 * copies can be compared: a game that adds it up for its timers parts from the other copy when the frame times differ. */
static void dt_trace(Ctx *c) {
    const char *nm = mpj_hostfn_current_name();
    uint64_t a;
    void (*fn)(Ctx *) = (mpj_hle_addr_of_label(nm, &a) || mpj_lookup_global(nm, &a)) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "dt trace: the lifted %s is missing", nm);
    static int told;
    if (!told && getenv("MPJ_DTLOG")) { told = 1; MpjModule *fm = mpj_module_at(a); mpj_log_to("dt.log", "frame time function at %s+%llx", fm ? fm->im->name : "?", (unsigned long long)(fm ? a - fm->im->base : a)); }
    uint64_t lr = c->x[30];
    fn(c);
    /* [mpj] to-fix 14: online (in a room, host or guest) the frame time the game modules read is handed out in whole
     * 1/60 s frames. The console runs locked to the display, so there it is a whole number of frames; here it is measured
     * and jitters (0.007-0.033 s seen), and the race mode's games, which run on each console's own clock and add it up
     * for their timers, part between the PCs. Whole frames (at least one, at most four), the rest carried to the next
     * frame so the total stays real time. The value is read many times a frame: a new frame is a new raw value.
     * MPJ_DT_FIXED=1 turns it on offline too, MPJ_DT_REAL=1 turns it off. A zero (no frame object yet) stays zero. */
    if (((pl_room_up || gu_join == 3) || getenv("MPJ_DT_FIXED")) && !getenv("MPJ_DT_REAL") && c->v[0].f[0] > 0.0f) {
        static SRWLOCK dl = SRWLOCK_INIT;
        static float raw_last = -1.0f;
        static double carry;
        static int frames = 1;
        float raw = c->v[0].f[0];
        AcquireSRWLockExclusive(&dl);
        if (raw != raw_last) {
            raw_last = raw;
            double want = carry + raw * 60.0;
            int n = (int)(want + 0.5);
            if (n < 1) n = 1;
            if (n > 4) n = 4;
            carry = want - n;
            if (carry > 2.0 || carry < -2.0) carry = 0;   /* a long stall (loading): do not catch up */
            frames = n;
        }
        int fr = frames;
        ReleaseSRWLockExclusive(&dl);
        vzero(&c->v[0]);
        c->v[0].f[0] = (float)fr / 60.0f;
    }
    if (!getenv("MPJ_DTLOG")) return;
    static float last = -1.0f;
    static long same, lines;
    float v = c->v[0].f[0];
    if (v == last) { same++; return; }
    if (++lines > 100000) return;
    MpjModule *m = mpj_module_at(lr);
    mpj_log_to("dt.log", "%.2f s %s dt %.9g (previous %.9g x%ld)", mpj_uptime(), m ? m->im->name : "?", v, last, same);
    last = v;
    same = 0;
}

const HleEntry hle_nettrace_table[] = {
    {"h:2afe5a64d4f22e4d", dt_trace},
    {"h:1fc7297d85e372ac", rand_trace},
    {"h:5e5514583b06126b", rand_trace},
    {"h:4481593944460ea4", trace_call},
    {"h:9a7cbf65a0e3d034", trace_call},
    {"h:4ca2049ddf16319d", trace_call},
    {"h:cbc7a0296523e35f", trace_call},
    {"h:738213d3ed2684c2", trace_call},
    {"h:33872a753d3eddc4", trace_call},
    {"h:8a7979c0d92991c0", trace_call},
    {"h:bf8bc4387b2e2fbe", trace_call},
    {"h:bae3e17a9a991d35", trace_call},
    {"h:0ce8ef9a3eee97c5", trace_call},
    {"h:f5fe70dcb5aa0200", trace_call},
    {"h:3cb2e2c459f5bbc9", trace_call},
    {"h:2b44a0c4500e7597", trace_call},
    {"h:7ab08caf0ddfb0f1", trace_call},
    {"h:05cbb18be9dc84f7", trace_call},
    {"h:95c7f49e8baf4e32", trace_call},
    {"h:be9fdea23aad7ed1", trace_call},
    {"h:fc9c2f806a8f1f3d", trace_call},
    {"h:9c9438bfb3de6857", trace_call},
    {"h:4f0a5343f82f52dc", trace_call},
    {"h:65028a464c8a056d", trace_call},
    {"h:ca86d5c73011821b", trace_call},
    {"h:2713974f2abdb49e", trace_call},
    {"h:bb84215687ff446b", trace_call},
    {"h:2f4fd65004363d07", trace_call},
    {"h:220bb8b7b0206e61", trace_call},
    {"h:050a89883acd9555", trace_call},
    {"h:0d1dc77f203327ce", trace_call},
    {"h:8513da8f228e4435", trace_call},
    {"h:ab2ca072efb7d1ed", trace_call},
    {"h:c744c5e40a466877", trace_call},
    {"h:d328b9d6657c6e2b", trace_call},
    {"h:157dc1c6a87fa0ed", trace_call},
    {"h:2aeb3811036b169f", trace_call},
    {"h:a5e5934fe38a27f3", trace_call},
    {"h:b955f3011d21f9ef", trace_call},
    {"h:6526ec3de3f00cf2", trace_call},
    {"h:0df2c0fad7bf6b36", trace_call},
    {"h:b6b209a939c01f90", trace_call},
    {"h:60e3deab03c8373c", trace_call},
    {"h:e3353d8ba7d2100f", trace_call},
    {"h:b1e5eea22d7e33c1", trace_call},
    {"h:cdc8072615f3c58d", trace_call},
    {"h:bc90b5260c3ba69b", trace_call},
    {"h:7ee75ecefd3d322c", trace_call},
    {"h:731fceb0e1a1e7ad", trace_call},
    {"h:a7c0ed56bf83c7e4", trace_call},
    {"h:c3ca2bdc1cb7c550", trace_call},
    {"h:76bab52a9131683a", trace_call},
    {"h:d8159c949af6dbe5", trace_call},
    {"h:a4d5677d48693bb4", trace_call},
    {"h:8d11266594d27f66", trace_call},
    {"h:765b2e5ef13908a1", trace_call},
    {"h:fcef0accd9fbdcf9", trace_call},
    {"h:b48528f5d32d15a5", trace_call},
    {"h:00bb916c531eb6f5", trace_call},
    {"h:7ad724e1628a60e4", trace_call},
    {"h:53866018e73cbc35", trace_call},
    {"h:187e5023f34107e7", trace_call},
    {"h:6437dfacdcf8bcda", trace_call},
    {"h:b7970073b3b8afa7", trace_call},
    {"h:1d4a1c3ccf6adb60", trace_call},
    {"h:1bdc67369edb7509", trace_call},
    {"h:18f871b0ffb6c1e9", trace_call},
    {"h:7886024460e46de8", trace_call},
    {"h:9c733f59591e687a", trace_call},
    {"h:471773390ccacda9", trace_call},
    {"h:615362899c74d024", trace_call},
    {"h:97bc19b66a28ae00", trace_call},
    {"h:7817364f7c1ffbc5", trace_call},
    {"h:3c1f01e41d662f7c", trace_call},
    {"h:d627040d8ffc1a51", trace_call},
    {"h:24eb924df4859c8b", trace_call},
    /* the engine's network modules and the game's the game's network layer (online research step 3) */
    {"h:71a99d8c8871d15e", trace_call},
    {"h:4fe5c07121a87fbb", trace_call},
    {"h:2d819ea458afe59d", trace_call},
    {"h:52ebd1e007b7e53d", trace_call},
    {"h:c20fdf31d9225610", trace_call},
    {"h:faed8b197bf00a80", trace_call},
    {"h:233b6c900939ff21", trace_call},
    {"h:1f82c7e5468bee24", trace_call},
    {"h:ce43d20a41aace09", trace_call},
    {"h:8feeb13378e27f32", trace_call},
    {"h:a5912f20ee8e8f4e", trace_call},
    {"h:1c9c1edbfa7ba7e8", trace_call},
    {"h:78424f1288fa8854", trace_call},
    {"h:9ef158b45e1f73a4", trace_call},
    {"h:e52268e47811ccc7", trace_call},
    {"h:897d0c0831803ffa", trace_call},
    {"_ZN2nn5bezel13NetworkModule26SetErrorAutoDisplayEnabledEb", trace_call},
    {"_ZN2nn5bezel13NetworkModule39EnsureNetworkServiceAccountIdTokenAsyncERKNS_7account10UserHandleERKNS0_10WeakHandleINS0_16IMessageListenerEEE", trace_call},
    {"_ZNK2nn5bezel13NetworkModule15IsErrorHandlingEv", trace_call},
    {"f:10df4893bbfc58fc", trace_call},                /* the boot connect fiber's error handler (probe) */
    /* online approach (a) step 2: the unnamed NPLN client functions the game's network code calls (by address, v2.2.0) */
    {"f:05303f6172b9c935", trace_call},
    {"f:4b4312b8f17a5836", trace_call},
    {"f:2b2d4eb8ca284df2", trace_call},
    {"f:a16ddd0a3a4d0d50", trace_call},
    {"f:5b1d4a229a72cd63", trace_call},
    {"f:6f78866a36044121", trace_call},
    {"f:5d1f74225fa6faad", trace_call},
    {"f:bd7a3029096f8c31", trace_call},
    {"f:1997c1be8b722507", trace_call},
    {"f:86c73b9eb1834c0e", trace_call},
    {"f:bcd038b3feccda0a", trace_call},
    {"f:8e8c78b4a0d610fc", trace_call},
    {"f:c89bfc6abb20e577", trace_call},
    {"f:eb594bc75b976f2f", trace_call},
    {"f:532163cab3ec8002", trace_call},
    {"f:c880a26b1c662bcc/4", trace_call},
    {"f:60e2e330c1fb292b", trace_call},
    {"f:fbe61dd13734d4ca", trace_call},
    {"f:e793626eb46b4571", trace_call},
    {"f:dd8752b0bb97b7fd", trace_call},
    {"f:bcb674a17ed1e3c3", trace_call},
    {"f:ba4baae339ea2b96", trace_call},
    {"f:8fe89d4b3b90d5b0", trace_call},
    {"f:e54759be3209d2d3", trace_call},
    {"f:912300ead7b36dfa", trace_call},
    {"f:9fd77aba037a5985", trace_call},
    {"f:ae141327779b3248/2", trace_call},
    {"f:76ebdc0451f2114e", trace_call},
    {"f:85873739108dc7c2", trace_call},
    {"f:6a6dbcd4be5be818", trace_call},
    {"f:9943dd150e05e667", trace_call},
    {"f:30c8c552b1c9ad33", trace_call},
    /* Pia track step 1: who creates Pia's instance (global d:f:9c1ab797f23143b8@1): the engine (nn::bezel::NetworkModule) */
    {"f:9c1ab797f23143b8", trace_call},
    {"f:256bbc1785ff51e4", trace_call},
    {"f:df40caefa1c7305d", trace_call},
    {"f:d2a558f26e810758", trace_call},
    {"f:3ecc69bcb1e78692", trace_call},
    {"f:af0467c326f646fe", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:69cd0c3169827a11", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:2d9f515626ddf498", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:6138d1234e5b8f9b", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:70c5ee1cbc0623c6", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:45f26d9347395fd3", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:4d33de40ba6b1420", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:78b7a1f66eb7e8a3", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:a258f7ebf13ee5c3", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:dedf3247fa9909b2", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:4589d356a87f8efb", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:28c09110ddd1ce5d", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:c3e2cd7f57919c63", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:78a972a216f42c3e", trace_call},   /* [mpj] 8-player documents, step 1 */
    {"f:a95d1c97963d8b88", trace_call},   /* [mpj] the shared random seed */
    {"f:ba7656eebedc1e7a", trace_call},
    {"f:b03fd473df3842e4", trace_call},
    /* Pia track step 1: the engine module vtable (main data d:f:9f89c02c07b69a9e@2+0x38..) whose slot f:1411f6ceb368d3ee leads to the Pia set-up */
    {"f:8210a3c3c44c9646", trace_call},
    {"f:1411f6ceb368d3ee", trace_call},
    {"f:811475e07f4dc340", trace_call},
    {"f:9dc2504ce88ff9a3", trace_call},
    {"f:8b42a1538c5153a4", trace_call},
    /* Pia track: which Pia network factory the engine builds: local (ldn) f:9f4c35f33e9d3079 -> LocalNetworkFactory ctor f:851a46e005fccb4e,
     * online f:965bd26600e83401 / f:e5e27d9cb4390c8a -> NplndNetworkFactory ctor f:c480908ebbf8961f */
    {"f:9f4c35f33e9d3079", trace_call},
    {"f:219dfc7bfcb98701", trace_call},
    {"f:965bd26600e83401", trace_call},
    {"f:851a46e005fccb4e", trace_call},
    {"f:c480908ebbf8961f", trace_call},
    {"f:e5e27d9cb4390c8a", trace_call},
    /* Pia track: the engine's network connect job: f:0bc8a75af0eddf52 -> job ctor f:f22a67ece1919ae1 (params at job+40); its step
     * f:1411f6ceb368d3ee runs Pia set-up, f:c5b46c65ffc73e01 (configure), f:dfbe15d91b9eac63 (session start: factory chosen by engine impl+40 mode, 0 = local ldn) */
    {"f:0bc8a75af0eddf52", trace_call},
    {"f:f22a67ece1919ae1", trace_call},
    {"f:dfbe15d91b9eac63", trace_call},
    {"f:c5b46c65ffc73e01", trace_call},
    {"h:11cc0894a72996b7", trace_call},   /* skipped under MPJ_NIFM_FAKE */
    /* Pia session set-up called by the engine's session start (results through x8) */
    {"f:92c0dc9ec4bac7fe", trace_call},
    {"f:0643ce6481e22b55", trace_call},
    {"f:ecdb799d5e847dc2", trace_call},
    {"f:7702022b81fbb577", trace_call},
    {"f:2e2ec78c9c46e5c4", trace_call},
    {"f:ddfcb9680f5a79bd", trace_call},
    {"f:52b4f9d4db0e84cc", trace_call},
    {"f:db53c655861d51c7", trace_call},
    /* Pia session jobs (local route): CreateSessionJob ctor f:a6fb0da06fd0c509, JoinSessionJob ctor f:555ad94ae1e70f5e and their callers;
     * LocalSearchNetworkSetting via f:a0b1f074614a4b28 / f:78fc4e376b77f5f1 */
    {"f:a6fb0da06fd0c509", trace_call},
    {"f:555ad94ae1e70f5e", trace_call},
    {"f:705e4f7838cd237c", trace_call},
    {"f:650b1881ac815b13", trace_call},
    {"f:669f90e395d7a097", trace_call},
    {"f:fc1d01774320bb99", trace_call},
    {"f:a0b1f074614a4b28", trace_call},
    {"f:78fc4e376b77f5f1", trace_call},
    /* NplndService slots 21 / 10 / 11 / 12: the connect job's connect step (local answers under MPJ_PIA_LOCAL) */
    {"f:c55735cd00017ce2", trace_call},
    {"f:20103692a80f4eff", trace_call},
    {"f:3e2db72fe61350f7", trace_call},
    {"f:45ff9b33a77624cd", trace_call},
    /* Pia LdnProtocol (UDP step): socket open f:bdfb6e0a0ba036aa; slots 17 / 19 / 73 close the socket */
    {"f:bdfb6e0a0ba036aa", trace_call},
    {"f:b187a4c009fdaad3", trace_call},
    {"f:3d86541a56e182e3", trace_call},
    {"f:d47edd53a76770cf", trace_call},
    /* LdnProtocol slots 18 / 22 / 39 / 108: the GetNetworkInfo users (which runs after CreateNetwork) */
    {"f:c134b0681d79b7c1", trace_call},
    {"f:c28324986f1c8124", trace_call},
    {"f:9650895327f7058c", trace_call},
    {"f:af8429dda06806bc", trace_call},
    /* NetEventJob start f:81fcbda9b3a10355, NetEventCheckBackgroundJob step f:63c87c1b6cb19d3d (calls protocol slot 39), protocol slot 98 f:ce138331cb80a5d1 */
    {"f:81fcbda9b3a10355", trace_call},
    {"f:63c87c1b6cb19d3d", trace_call},
    {"f:ce138331cb80a5d1", trace_call},
    {"f:825a4c476934ee0b", trace_call},          /* NetBackgroundProcessJob::WaitConnected step */
    /* A' step 2: the NPLN gamesync client's real operations (no-op on the stand-in client) */
    {"f:abcf1fb81bd854ff", trace_call},
    /* A' step 3 part 2, guest join: the engine's transfer's send queue drain (f:94dab6d6b2fb3548) and the Pia send it uses
     * (f:b32635a32276da0a) - the host's reply to a guest's join request never reaches the wire */
    {"f:94dab6d6b2fb3548", trace_call},
    {"f:b32635a32276da0a", trace_call},
    {"f:1e3eed3d04c1b6e8", trace_call},     /* EventProtocol send to one station (f:7c8175016a643b47) */
    {"f:4d7ed1f97f5a1d02", trace_call},     /* EventProtocol send to all (f:df2677a9872c6a20) */
    /* the engine's transfer send routes per transfer group (0x00 / 0x01 / 0x40 / 0x80) and the Pia calls under them */
    {"f:306accbe89eced0c", trace_call},
    {"f:1ae05ae4b4b1e6d3", trace_call},
    {"f:64ae2a13295ef556", trace_call},
    {"f:a2528176ae4cf0d4", trace_call},
    {"f:1859563ab828e954", trace_call},
    {"f:6e6a66514d6de770", trace_call},
    {"f:7457f1f2dd1cb204", trace_call},
    {"f:18783a0c9435dd0a", trace_call},
    {"f:bfeaa22e77e03db4", trace_call},    /* BroadcastReliableProtocol slot 17 (vtable d:f:a6fb0da06fd0c509@1+0x10): bex's send to one station */
    {"f:a00453dd0a20ad75", trace_call},    /* BroadcastReliableProtocol slot 19: the check before it */
    /* BroadcastReliableProtocol slots 18 / 20 / 24 / 25 (looking for the receive bex uses) */
    {"f:ad3220780ec4b9ed", trace_call},
    {"f:251f411802c6c49d", trace_call},
    {"f:2e7c529d4c4c1449", trace_call},
    {"f:9a869cf03b7f6abf", trace_call},
    {"f:23341106d899d10e", trace_call},
    {"f:3e3326c91cfda491", trace_call},
    {"f:009d8d1fbf9d661b", trace_call},
    {"f:a9c3f4224a45a7a9", trace_call},
    {"f:0e552606e994833e", trace_call},
    {"f:3313e9732654745d", trace_call},          /* NetCreateNetworkJob::WaitCreateNetwork step */
    {"f:ceaa770b113f21de", trace_call},
    {"f:35028511b769bf83", trace_call},          /* NetCreateNetworkJob later steps (CompleteProcess ...) */
    {"f:6f1067c8f1291827", trace_call},
    {"f:276cfc11dfbd3e02", trace_call},
    {NULL, NULL}
};
