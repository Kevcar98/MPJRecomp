/* SPDX-License-Identifier: GPL-3.0-or-later
 * Boot, the way Horizon starts an application (NOTES > M4 first boot run, owner decision (a)):
 *   - rtld, main, subsdk0, sdk are mapped contiguously and UNRELOCATED, described per segment for svcQueryMemory;
 *   - the main thread starts at rtld+0 (x0 = 0, x1 = main thread handle) as lifted code;
 *   - rtld relocates every module itself, then calls nn::init::Start in sdk.
 * Our own reference relocation (the C port of the Python loader) is computed on the side and checked against
 * layout.txt first; when rtld reaches nn::init::Start, rtld's result in guest memory is checked against it. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mpjrt.h"

static MpjImage *scope[3];             /* main, subsdk0, sdk: global symbol scope and the checked modules */

static LONG WINAPI on_exception(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    MpjThread *t = mpj_thread_current();
    Ctx *mpj_fiber_current_ctx(void);                  /* fiber.c: a fiber's own registers */
    Ctx *fc = mpj_fiber_current_ctx();
    uint64_t addr = ep->ExceptionRecord->NumberParameters > 1 ? ep->ExceptionRecord->ExceptionInformation[1] : 0;
    if (fc) mpj_log("(the fault is on a fiber: the registers below are the fiber's)");
    {   /* which host DLL the fault is in, and where (for a fault in host code: graphics, input, audio, system DLLs) */
        HMODULE hm = NULL; char mn[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ep->ExceptionRecord->ExceptionAddress, &hm) && hm)
            GetModuleFileNameA(hm, mn, sizeof mn);
        mpj_log("host fault in %s +0x%llx", mn, hm ? (unsigned long long)((uintptr_t)ep->ExceptionRecord->ExceptionAddress - (uintptr_t)hm) : 0ull);
    }
    uint64_t mpj_guest_function_of(uint64_t rip);     /* modules.c */
    uint64_t g = mpj_guest_function_of((uint64_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress), off = 0;
    const char *gn = g ? mpj_symbolize(g, &off) : NULL;
    mpj_fatal(fc ? fc : t ? &t->ctx : NULL, "host exception 0x%lx (%s) at host 0x%p, data address 0x%llx; in the lifted function "
              "0x%llx (%s+0x%llx)", code,
              code == EXCEPTION_ACCESS_VIOLATION ? "access violation" : code == EXCEPTION_STACK_OVERFLOW ? "stack overflow" : "other",
              ep->ExceptionRecord->ExceptionAddress, (unsigned long long)addr, (unsigned long long)g, gn ? gn : "?",
              (unsigned long long)off);
}

/* Called by dispatch.c the first time rtld calls nn::init::Start: rtld has finished relocating. */
void mpj_on_init_start(Ctx *c) {
    static volatile LONG done;
    if (InterlockedExchange(&done, 1)) return;
    mpj_log("boot: rtld calls nn::init::Start(x0 0x%llx, x1 0x%llx, x2 0x%llx, x3 0x%llx, x4 0x%llx)",
            (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
            (unsigned long long)c->x[3], (unsigned long long)c->x[4]);
    if (mpj_verify_rtld_relocation(scope, 3)) mpj_fatal(c, "rtld's relocation differs from the reference");
    MpjImage *rtld = mpj_image("rtld");                                 /* M7d: unwind tables of the exefs modules */
    if (rtld) mpj_eh_image(rtld->base, rtld->map_size, rtld->name, 1);
    for (int i = 0; i < 3; i++) mpj_eh_image(scope[i]->base, scope[i]->map_size, scope[i]->name, 1);
}

int mpj_run(const char *dump_dir, const char *work_dir) {
    mpj_log_open(work_dir);
    mpj_dump_dir = dump_dir;
    mpj_log("mpj: dump %s, work %s", dump_dir, work_dir);
    AddVectoredExceptionHandler(1, on_exception);
    mpj_core_init();                                   /* core.c: core exclusivity */
    { void mpj_databrk_init(void); mpj_databrk_init(); }   /* databrk.c: MPJ_DBRK diagnostic data breakpoints */
    if (getenv("MPJ_ONE_CPU")) { SetProcessAffinityMask(GetCurrentProcess(), 1); mpj_log("MPJ_ONE_CPU: the whole process runs on CPU 0 (race test)"); }
    mpj_eh_init();
    { void mpj_movie_init(void); mpj_movie_init(); }
    if (mpj_reserve_guest_regions()) return MPJ_EXIT_REGIONS;      /* mpj.exe starts again (launcher/main.c) */
    if (mpj_load_layout(work_dir)) return 1;

    static const char *names[] = {"rtld", "main", "subsdk0", "sdk"};
    MpjImage *im[4];
    for (int i = 0; i < 4; i++) {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s\\exefs\\%s", dump_dir, names[i]);
        im[i] = mpj_image(names[i]);
        if (!im[i]) { mpj_log("layout.txt has no %s", names[i]); return 1; }
        if (mpj_load_nso(im[i], p)) return 1;
    }
    for (int i = 0; i < 3; i++) scope[i] = im[i + 1];
    if (mpj_link(scope, 3)) { mpj_log("loader: reference relocation differs from layout.txt - refusing to run"); return 1; }
    if (mpj_load_nros(dump_dir)) { mpj_log("loader: NRO reference relocation differs from layout.txt - refusing to run"); return 1; }
    if (mpj_mem_span(im[0]->base, im[3]->base + im[3]->map_size, "exefs")) return 1;
    for (int i = 0; i < 4; i++)
        if (mpj_map_unrelocated(im[i])) return 1;

    char *bin = mpj_bin_dir;
    snprintf(bin, sizeof mpj_bin_dir, "%s\\gen\\bin", work_dir);
    for (int i = 0; i < 4; i++)
        if (mpj_load_module(NULL, im[i], bin)) return 1;
    {   /* host layers next to mpj.exe (graphics/ -> mpjgfx.dll, input/ -> mpjinput.dll, audio/ -> mpjaudio.dll): each registers its handlers
         * before they are bound */
        static const char *const layer[][2] = {{"mpjinput.dll", "mpjinput_init"}, {"mpjgfx.dll", "mpjgfx_init"}, {"mpjaudio.dll", "mpjaudio_init"}};
        for (int i = 0; i < 3; i++) {
            HMODULE g = LoadLibraryA(layer[i][0]);
            int (*init)(void) = g ? (int (*)(void))(void *)GetProcAddress(g, layer[i][1]) : NULL;
            if (!init) mpj_log("boot: %s not loaded (error %lu): its handlers are missing", layer[i][0], GetLastError());
            else if (init()) { mpj_log("boot: %s failed", layer[i][1]); return 1; }
            else mpj_log("boot: %s loaded (at %.1f s)", layer[i][0], mpj_uptime());
        }
    }
    if (mpj_hle_bind_addresses()) return 1;

    MpjThread *t = mpj_thread_new(im[0]->base, 0, mpj_guest_stack(0x100000), 44, 0);   /* npdm: prio 44, 1 MiB */
    if (!t || !t->stack_top) { mpj_log("cannot create the main thread"); return 1; }
    t->ctx.x[1] = t->handle;
    mpj_log("boot: main thread 0x%x, entry rtld+0x0, guest stack top 0x%llx, TLS 0x%llx", t->handle,
            (unsigned long long)t->stack_top, (unsigned long long)t->ctx.tpidrro);
    if (mpj_thread_start(t)) { mpj_log("cannot start the main thread"); return 1; }
    WaitForSingleObject(t->host_thread, INFINITE);
    mpj_log("boot: main thread finished");
    return 0;
}
