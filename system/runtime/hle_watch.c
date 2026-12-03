/* SPDX-License-Identifier: GPL-3.0-or-later
 * Diagnostic watch on the game's own functions: each name below is also in system/hle/overrides.txt, so every call (also
 * from inside main) reaches watch_call, which calls the lifted function unchanged. MPJ_WATCH=1 logs each call to
 * run/watch.log: thread, arguments x0..x3, result x0 (first 50000 lines). Without MPJ_WATCH nothing is logged.
 * 2026-11-23: VibrationNode / Connection lifetime (rumble crash in SyncSampleNumber at minigame load).
 * 2026-11-20: why the game's save data is never mounted (account entry, NOTES > M7 step 6 > Stop after that). */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

static void watch_call(Ctx *c) {
    static int on = -1;
    static volatile LONG lines;
    if (on < 0) on = getenv("MPJ_WATCH") != NULL;
    const char *n = mpj_hostfn_current_name();
    uint64_t a;
    void (*fn)(Ctx *) = (mpj_hle_addr_of_label(n, &a) || mpj_lookup_global(n, &a)) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "watch: the lifted %s is missing", n);
    uint64_t x[4] = {c->x[0], c->x[1], c->x[2], c->x[3]}, lr = c->x[30];
    fn(c);
    {   /* databrk.c: MPJ_DBRK=vibnode, data breakpoints on the first VibrationNode's list head */
        int mpj_databrk_vibnode(void); void mpj_databrk_set(const uint64_t *, int);
        static volatile LONG first;
        if (mpj_databrk_vibnode() && strcmp(n, "_ZN2nn3hid13VibrationNodeC2Ev") == 0 && !InterlockedExchange(&first, 1)) {
            uint64_t w[2] = {x[0] + 40, x[0] + 48};
            mpj_databrk_set(w, 2);
        }
    }
    if (on && InterlockedIncrement(&lines) <= 50000) {
        uint64_t off = 0;
        const char *caller = mpj_symbolize(lr, &off);
        MpjThread *t = mpj_thread_current();
        mpj_log_to("watch.log", "t%x %s (%llx, %llx, %llx, %llx) -> %llx   from %s+0x%llx", t ? t->handle : 0, n, (unsigned long long)x[0],
                   (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[3], (unsigned long long)c->x[0],
                   caller ? caller : "?", (unsigned long long)off);
        { MpjModule *m = mpj_module_at(lr); if (m) mpj_log_to("watch.log", "    return address %s+0x%llx", m->im->name, (unsigned long long)(lr - m->im->base)); }
        if (strstr(n, "AccountModule") && x[1] && mpj_mem_find(x[1])) {          /* (this, const Uid &): the Uid */
            uint64_t u[2]; memcpy(u, (void *)(uintptr_t)x[1], 16);
            mpj_log_to("watch.log", "    Uid %016llx %016llx", (unsigned long long)u[0], (unsigned long long)u[1]);
        }
    }
}

const HleEntry hle_watch_table[] = {
    {"h:717991af742f6d60", watch_call},
    {"h:9f752a5375e125c5", watch_call},
    {"_ZNK2nn5bezel13AccountModule14IsAccountValidERKNS_7account3UidE", watch_call},
    {"_ZN2nn5bezel13AccountModule11OpenAccountERKNS_7account3UidE", watch_call},
    {"h:e660bc99d280d50b", watch_call},
    {"h:b0853c0de5b07b68", watch_call},
    {"h:cb470bf257e92103", watch_call},
    {"_ZN2nn3hid13VibrationNodeC2Ev", watch_call},
    {"_ZN2nn3hid13VibrationNodeD2Ev", watch_call},
    {"_ZN2nn3hid13VibrationNodeD1Ev", watch_call},
    {"_ZN2nn3hid13VibrationNodeD0Ev", watch_call},
    {"_ZN2nn3hid23VibrationNodeConnection7ConnectEPNS0_13VibrationNodeES3_", watch_call},
    {"_ZN2nn3hid23VibrationNodeConnection10DisconnectEv", watch_call},
    {"_ZN2nn3hid23VibrationNodeConnectionD2Ev", watch_call},
    {NULL, NULL}
};
