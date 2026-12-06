/* SPDX-License-Identifier: GPL-3.0-or-later
 * Logs for bug reports (NOTES 2026-12-04). The game writes <work>\run\*.log itself; here:
 *   - before each start the last run's folder becomes run_previous (a crash's logs survive the restart after it);
 *   - the game's console output (printf / stderr) goes to run\console.log when there is no console (started from the
 *     launcher window or Explorer);
 *   - the build's whole output goes to <data>\build.log;
 *   - "Save logs": one zip on the Desktop with the logs, the settings files, the version and a few lines about the PC.
 *     No game files, no saves. Made with Windows' own tar.exe (Windows 10 1803 and later). */
#include "launcher.h"
#include <shlobj.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static void work_path(wchar_t *out, const wchar_t *rest) { _snwprintf(out, MAX_PATH, L"%ls\\work%ls%ls", g_data, *rest ? L"\\" : L"", rest); }

/* a folder and everything in it away (our own log folders only) */
static void remove_tree(const wchar_t *dir) {
    wchar_t pat[MAX_PATH], p[MAX_PATH];
    _snwprintf(pat, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(pat, &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
            _snwprintf(p, MAX_PATH, L"%ls\\%ls", dir, f.cFileName);
            if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(p);
            else { SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL); DeleteFileW(p); }
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

void logs_rotate(void) {
    wchar_t run[MAX_PATH], prev[MAX_PATH];
    work_path(run, L"run");
    work_path(prev, L"run_previous");
    if (GetFileAttributesW(run) == INVALID_FILE_ATTRIBUTES) return;
    remove_tree(prev);
    MoveFileW(run, prev);                                /* fails (kept as it is) if a game still has a file open */
}

HANDLE logs_console_file(void) {
    wchar_t work[MAX_PATH], run[MAX_PATH], p[MAX_PATH];
    work_path(work, L"");
    work_path(run, L"run");
    CreateDirectoryW(g_data, NULL);
    CreateDirectoryW(work, NULL);
    CreateDirectoryW(run, NULL);
    _snwprintf(p, MAX_PATH, L"%ls\\console.log", run);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};    /* inherited by the game */
    return CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
}

/* ------------------------------------------------------------------------------------------------- build.log */
static HANDLE g_build_log = INVALID_HANDLE_VALUE;
void logs_build_open(void) {
    wchar_t p[MAX_PATH];
    CreateDirectoryW(g_data, NULL);
    _snwprintf(p, MAX_PATH, L"%ls\\build.log", g_data);
    g_build_log = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}
void logs_build_line(const wchar_t *s) {
    if (g_build_log == INVALID_HANDLE_VALUE) return;
    char b[2100];
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, b, (int)sizeof b - 2, NULL, NULL);
    if (n <= 0) return;
    b[n - 1] = '\r'; b[n] = '\n';
    DWORD w;
    WriteFile(g_build_log, b, (DWORD)n + 1, &w, NULL);
}
void logs_build_close(void) {
    if (g_build_log != INVALID_HANDLE_VALUE) CloseHandle(g_build_log);
    g_build_log = INVALID_HANDLE_VALUE;
}

/* ------------------------------------------------------------------------------------------------------ the zip */
#define MAX_FILE (64ull << 20)                          /* a log larger than this is left out (said in system.txt) */
static FILE *g_sys;
static void copy_file(const wchar_t *from, const wchar_t *to) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(from, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return;
    unsigned long long size = (unsigned long long)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    if (size > MAX_FILE) { if (g_sys) fprintf(g_sys, "left out (%llu MB): %ls\r\n", size >> 20, from); return; }
    CopyFileW(from, to, FALSE);                          /* a log the game has open is shared for reading: copies */
}
static void copy_tree(const wchar_t *from, const wchar_t *to) {
    if (GetFileAttributesW(from) == INVALID_FILE_ATTRIBUTES) return;
    CreateDirectoryW(to, NULL);
    wchar_t pat[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    _snwprintf(pat, MAX_PATH, L"%ls\\*", from);
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW(pat, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
        _snwprintf(a, MAX_PATH, L"%ls\\%ls", from, f.cFileName);
        _snwprintf(b, MAX_PATH, L"%ls\\%ls", to, f.cFileName);
        if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) copy_tree(a, b); else copy_file(a, b);
    } while (FindNextFileW(h, &f));
    FindClose(h);
}
static void copy_one(const wchar_t *from, const wchar_t *dir, const wchar_t *name) {
    wchar_t to[MAX_PATH];
    _snwprintf(to, MAX_PATH, L"%ls\\%ls", dir, name);
    copy_file(from, to);
}

static void system_info(FILE *f) {
    typedef LONG (WINAPI *RtlGetVersion_t)(OSVERSIONINFOW *);
    OSVERSIONINFOW v = {sizeof v};
    RtlGetVersion_t rgv = (RtlGetVersion_t)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (rgv) rgv(&v);
    wchar_t s[256];
    DWORD n = sizeof s;
    fprintf(f, "Windows %lu.%lu build %lu\r\n", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString",
                     RRF_RT_REG_SZ, NULL, s, &n) == ERROR_SUCCESS) fprintf(f, "CPU: %ls\r\n", s);
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    fprintf(f, "Logical processors: %lu\r\n", si.dwNumberOfProcessors);
    MEMORYSTATUSEX m = {sizeof m};
    if (GlobalMemoryStatusEx(&m)) fprintf(f, "RAM: %.1f GB (%.1f GB free)\r\n", m.ullTotalPhys / 1073741824.0, m.ullAvailPhys / 1073741824.0);
    DISPLAY_DEVICEW d = {sizeof d};
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &d, 0); i++, d.cb = sizeof d)
        if (d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) fprintf(f, "Display adapter: %ls%s\r\n", d.DeviceString,
                                                                       d.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? " (primary)" : "");
    HDC dc = GetDC(NULL);
    fprintf(f, "Screen: %d x %d, %d dpi\r\n", GetDeviceCaps(dc, DESKTOPHORZRES), GetDeviceCaps(dc, DESKTOPVERTRES), GetDeviceCaps(dc, LOGPIXELSY));
    ReleaseDC(NULL, dc);
    wchar_t ver[64];
    release_version(ver, 64);
    fprintf(f, "MPJ Recomp: %ls\r\n", *ver ? ver : L"(developer build)");
}

/* the zip on the Desktop; out: its path. 1 = made */
int logs_save_zip(wchar_t *out, int n) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[32], stage[MAX_PATH], tmp[MAX_PATH], p[MAX_PATH], d[MAX_PATH];
    _snwprintf(stamp, 32, L"%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(stage, MAX_PATH, L"%lsMPJRecomp-logs-%ls", tmp, stamp);
    CreateDirectoryW(stage, NULL);

    _snwprintf(p, MAX_PATH, L"%ls\\system.txt", stage);
    g_sys = _wfopen(p, L"wb");
    if (g_sys) system_info(g_sys);
    work_path(p, L"run"); _snwprintf(d, MAX_PATH, L"%ls\\run", stage); copy_tree(p, d);
    work_path(p, L"run_previous"); _snwprintf(d, MAX_PATH, L"%ls\\run_previous", stage); copy_tree(p, d);
    work_path(p, L"config"); _snwprintf(d, MAX_PATH, L"%ls\\config", stage); CreateDirectoryW(d, NULL);
    {   /* config: the .ini files only */
        wchar_t pat[MAX_PATH], a[MAX_PATH];
        _snwprintf(pat, MAX_PATH, L"%ls\\*.ini", p);
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW(pat, &f);
        if (h != INVALID_HANDLE_VALUE) {
            do { _snwprintf(a, MAX_PATH, L"%ls\\%ls", p, f.cFileName); copy_one(a, d, f.cFileName); } while (FindNextFileW(h, &f));
            FindClose(h);
        }
    }
    work_path(p, L"mpj.ini"); copy_one(p, stage, L"mpj.ini");
    work_path(p, L"gen\\bin\\mpj_freeze.txt"); copy_one(p, stage, L"mpj_freeze.txt");
    work_path(p, L"gen\\bin\\.built"); copy_one(p, stage, L"build_stamp.txt");
    _snwprintf(p, MAX_PATH, L"%ls\\launcher.ini", g_data); copy_one(p, stage, L"launcher.ini");
    _snwprintf(p, MAX_PATH, L"%ls\\build.log", g_data); copy_one(p, stage, L"build.log");
    _snwprintf(p, MAX_PATH, L"%ls\\VERSION", g_dir); copy_one(p, stage, L"VERSION");
    if (g_sys) { fclose(g_sys); g_sys = NULL; }

    PWSTR desk = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_Desktop, 0, NULL, &desk))) { remove_tree(stage); return 0; }
    _snwprintf(out, n, L"%ls\\MPJRecomp-logs-%ls.zip", desk, stamp);
    CoTaskMemFree(desk);

    wchar_t tar[MAX_PATH], cmd[4 * MAX_PATH + 1024];
    GetSystemDirectoryW(tar, MAX_PATH);
    wcscat(tar, L"\\tar.exe");
    /* [mpj] 2026-12-05: the stage's entries by name, not ".": with "." every name in the zip began with "./" and
     * Explorer showed the zip as empty (owner: "zip empty with no log") */
    int k = _snwprintf(cmd, 4 * MAX_PATH, L"\"%ls\" -a -c -f \"%ls\" -C \"%ls\"", tar, out, stage);
    {
        wchar_t pat[MAX_PATH];
        _snwprintf(pat, MAX_PATH, L"%ls\\*", stage);
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW(pat, &f);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
                if (k > 0 && k < 4 * MAX_PATH + 1024 - (int)wcslen(f.cFileName) - 4)
                    k += _snwprintf(cmd + k, 4 * MAX_PATH + 1024 - k, L" \"%ls\"", f.cFileName);
            } while (FindNextFileW(h, &f));
            FindClose(h);
        }
    }
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    if (CreateProcessW(tar, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, stage, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 120000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    remove_tree(stage);
    return code == 0 && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

/* asks nothing: makes the zip and shows it in Explorer, or says why not */
void logs_save_and_show(HWND owner) {
    wchar_t zip[MAX_PATH], m[MAX_PATH + 200];
    HCURSOR old = SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_WAIT));
    int ok = logs_save_zip(zip, MAX_PATH);
    SetCursor(old);
    if (!ok) {
        MessageBoxW(owner, L"The logs could not be saved (Windows' tar.exe is needed: Windows 10 version 1803 or later).",
                    L"MPJ Recomp", MB_OK | MB_ICONWARNING);
        return;
    }
    _snwprintf(m, MAX_PATH + 200, L"/select,\"%ls\"", zip);
    ShellExecuteW(owner, L"open", L"explorer.exe", m, NULL, SW_SHOWNORMAL);
}

/* after the game ended with an error code (no console): offer the zip */
void logs_offer_after_crash(DWORD code) {
    wchar_t m[600];
    _snwprintf(m, 600, L"The game stopped unexpectedly (code 0x%lX).\n\nSave its logs for a bug report? They go into one zip "
               L"file on your Desktop: the logs, your settings files (they include the path of your game folder) and a few "
               L"lines about your PC. No game files and no saves.", code);
    if (MessageBoxW(NULL, m, L"MPJ Recomp", MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND) == IDYES) logs_save_and_show(NULL);
}
