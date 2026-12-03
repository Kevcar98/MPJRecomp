/* SPDX-License-Identifier: GPL-3.0-or-later
 * mpj.exe — runs the recompiled game.
 *   mpj.exe <dump dir> <work dir>
 *   mpj.exe <dump dir>                 the work folder is the one this mpj.exe was built into (<work>\gen\bin\mpj.exe)
 *   mpj.exe                            also the dump from <work>\mpj.ini: dump = <dump dir>
 * Everything the game writes goes under the work folder (run\, save\, config\, gfx\, reports\, mpj.ini).
 * The guest's big regions (heap, stack, NRO slots, alias) are reserved at fixed addresses first thing; now and then
 * something the process loaded before that already sits there (Windows error 487, a matter of chance: address space
 * layout randomisation). Then mpj_run returns MPJ_EXIT_REGIONS and this starts a new process, up to 5 times. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mpj_run(const char *dump_dir, const char *work_dir);
#define MPJ_EXIT_REGIONS 75

/* <work> from this program's own place: <work>\gen\bin\mpj.exe */
static int work_from_exe(char *out, size_t n) {
    char p[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, p, sizeof p);
    if (!len || len >= sizeof p) return 0;
    for (int up = 0; up < 3; up++) {                 /* mpj.exe, bin, gen */
        char *s = strrchr(p, '\\');
        if (!s) return 0;
        *s = 0;
    }
    snprintf(out, n, "%s", p);
    return 1;
}

/* "dump = ..." from <work>\mpj.ini (the same "key = value" lines the runtime reads, hle.c) */
static int dump_from_ini(const char *work, char *out, size_t n) {
    char path[MAX_PATH], line[1024];
    snprintf(path, sizeof path, "%s\\mpj.ini", work);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int found = 0;
    while (!found && fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (_strnicmp(s, "dump", 4)) continue;
        s += 4;
        while (*s == ' ' || *s == '\t') s++;
        if (*s++ != '=') continue;
        while (*s == ' ' || *s == '\t') s++;
        size_t l = strcspn(s, "\r\n");
        while (l && (s[l - 1] == ' ' || s[l - 1] == '\t')) l--;
        if (l) { snprintf(out, n, "%.*s", (int)l, s); found = 1; }
    }
    fclose(f);
    return found;
}

int main(int argc, char **argv) {
    static char work[MAX_PATH], dump[MAX_PATH];
    if (argc > 3 || (argc < 3 && !work_from_exe(work, sizeof work)) || (argc == 1 && !dump_from_ini(work, dump, sizeof dump))) {
        fprintf(stderr, "usage: mpj <dump dir> [<work dir>]   (or mpj alone, with dump = <dump dir> in <work>\\mpj.ini)\n");
        return 2;
    }
    const char *dump_dir = argc >= 2 ? argv[1] : dump;
    const char *work_dir = argc == 3 ? argv[2] : work;
    const char *tries_env = getenv("MPJ_START_TRY");
    int tries = tries_env ? atoi(tries_env) : 0;
    if (tries == 0) {                               /* the first process: run, and start again while the regions are taken */
        /* the game process dies with this one (tools/iterate.sh stops this one with timeout) */
        HANDLE job = CreateJobObjectA(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        for (int t = 1; t <= 5; t++) {
            char n[8];
            snprintf(n, sizeof n, "%d", t);
            SetEnvironmentVariableA("MPJ_START_TRY", n);
            STARTUPINFOA si = {sizeof si};
            PROCESS_INFORMATION pi;
            if (!CreateProcessA(NULL, GetCommandLineA(), NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
                fprintf(stderr, "mpj: cannot start the game process (Windows error %lu)\n", GetLastError());
                return 1;
            }
            if (job) AssignProcessToJobObject(job, pi.hProcess);
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            if (code != MPJ_EXIT_REGIONS) return (int)code;
            fprintf(stderr, "mpj: a guest memory region was taken at start (try %d of 5): starting again\n", t);
        }
        return MPJ_EXIT_REGIONS;
    }
    return mpj_run(dump_dir, work_dir);
}
