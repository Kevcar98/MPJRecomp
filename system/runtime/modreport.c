/* M11 step 1: module report. One row per module nn::ro loads (minigames mg*, boards, menus, plaza ...):
 * when it was loaded, how long it ran, the game frames in that time, the average and the lowest 1-second fps, and how
 * it ended (unloaded / process end / FATAL / freeze). Rows go to run/modules.csv (this run) and are appended to
 * reports/modules_all.csv in the work folder (every run, for the M11 table).
 *
 * Nothing runs per frame: the frame counter (threads.c, mpj_frame_count) is read at load / unload, and a sampler
 * thread reads it once a second for the lowest 1-second fps of the modules that are open. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

#define MR_MAX 64
typedef struct {
    int used;
    char name[64];
    double t0;                  /* uptime at load (s) */
    int64_t f0;                 /* game frame at load */
    int min_fps;                /* lowest frames in one whole second while open; -1 = no whole second yet */
} MrOpen;

static MrOpen g_open[MR_MAX];
static SRWLOCK g_lock = SRWLOCK_INIT;
static char g_run_start[32];
static int g_ended;             /* a process-end reason was written: later calls do nothing */

static void write_row(const MrOpen *m, const char *how) {
    double t = mpj_uptime(), ran = t - m->t0;
    int64_t frames = mpj_frame_count() - m->f0;
    double avg = ran > 0 ? (double)frames / ran : 0;
    char row[512];
    snprintf(row, sizeof row, "%s,%s,%.2f,%lld,%.2f,%lld,%.1f,%d,%s\n", g_run_start, m->name, m->t0, (long long)m->f0,
             ran, (long long)frames, avg, m->min_fps, how);
    char p[MAX_PATH];
    const char *hdr = "run_start,module,loaded_s,loaded_frame,ran_s,frames,avg_fps,min_1s_fps,ended\n";
    snprintf(p, sizeof p, "%s\\run\\modules.csv", mpj_work_dir);
    static int run_file_new = 1;                       /* this run's file starts empty */
    FILE *f = fopen(p, run_file_new ? "w" : "a");
    if (f) { if (run_file_new) fputs(hdr, f); fputs(row, f); fclose(f); run_file_new = 0; }
    snprintf(p, sizeof p, "%s\\reports", mpj_work_dir);
    CreateDirectoryA(p, NULL);
    snprintf(p, sizeof p, "%s\\reports\\modules_all.csv", mpj_work_dir);
    int fresh = GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES;
    f = fopen(p, "a");
    if (f) { if (fresh) fputs(hdr, f); fputs(row, f); fclose(f); }
}

static DWORD WINAPI sampler(void *arg) {
    (void)arg;
    int64_t last = mpj_frame_count();
    for (;;) {
        Sleep(1000);
        int64_t now = mpj_frame_count();
        int fps = (int)(now - last);
        last = now;
        AcquireSRWLockExclusive(&g_lock);
        double t = mpj_uptime();
        for (int i = 0; i < MR_MAX; i++)
            if (g_open[i].used && t - g_open[i].t0 >= 1.0 && (g_open[i].min_fps < 0 || fps < g_open[i].min_fps))
                g_open[i].min_fps = fps;
        ReleaseSRWLockExclusive(&g_lock);
    }
    return 0;
}

static void atexit_end(void) { mpj_modreport_end("process end"); }

/* only the game (mpj.exe): the unit tests map modules too and must not add rows to the all-runs table */
static int report_on(void) {
    static int on = -1;
    if (on < 0) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        on = n >= 8 && !_stricmp(exe + n - 8, "\\mpj.exe");
    }
    return on;
}

void mpj_modreport_loaded(const char *name) {
    static LONG started;
    if (!report_on()) return;
    if (!InterlockedExchange(&started, 1)) {
        FILETIME cr, e, k, u, lc;                       /* the process start, so every row of one run has the same key */
        SYSTEMTIME st;
        if (GetProcessTimes(GetCurrentProcess(), &cr, &e, &k, &u) && FileTimeToLocalFileTime(&cr, &lc)) FileTimeToSystemTime(&lc, &st);
        else GetLocalTime(&st);
        snprintf(g_run_start, sizeof g_run_start, "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
                 st.wHour, st.wMinute, st.wSecond);
        CloseHandle(CreateThread(NULL, 0, sampler, NULL, 0, NULL));
        atexit(atexit_end);
    }
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < MR_MAX; i++)
        if (!g_open[i].used) {
            g_open[i].used = 1;
            snprintf(g_open[i].name, sizeof g_open[i].name, "%s", name);
            g_open[i].t0 = mpj_uptime();
            g_open[i].f0 = mpj_frame_count();
            g_open[i].min_fps = -1;
            break;
        }
    ReleaseSRWLockExclusive(&g_lock);
}

void mpj_modreport_unloaded(const char *name) {
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < MR_MAX; i++)
        if (g_open[i].used && !strcmp(g_open[i].name, name)) {
            write_row(&g_open[i], "unloaded");
            g_open[i].used = 0;
            break;
        }
    ReleaseSRWLockExclusive(&g_lock);
}

void mpj_modreport_open(char *buf, size_t cap) {
    size_t k = 0;
    buf[0] = 0;
    AcquireSRWLockShared(&g_lock);
    for (int i = 0; i < MR_MAX && k + 1 < cap; i++)
        if (g_open[i].used) k += (size_t)snprintf(buf + k, cap - k, "%s%s", k ? " " : "", g_open[i].name);
    ReleaseSRWLockShared(&g_lock);
    if (k >= cap) buf[cap - 1] = 0;
}

/* how: "process end", "FATAL", "freeze". A freeze report writes the open modules' rows and keeps the game going (the
 * rows are not written again); FATAL and process end are final. */
void mpj_modreport_end(const char *how) {
    if (!TryAcquireSRWLockExclusive(&g_lock)) {         /* FATAL on a thread that holds the lock (or a racing end) */
        Sleep(50);
        if (!TryAcquireSRWLockExclusive(&g_lock)) return;
    }
    if (!g_ended) {
        for (int i = 0; i < MR_MAX; i++)
            if (g_open[i].used) { write_row(&g_open[i], how); g_open[i].used = 0; }
        if (strcmp(how, "freeze")) g_ended = 1;
    }
    ReleaseSRWLockExclusive(&g_lock);
}
