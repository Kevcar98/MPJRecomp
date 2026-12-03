/* SPDX-License-Identifier: GPL-3.0-or-later
 * MPJRecomp.exe: the one program the release ships (the game's launcher, its build step and its start).
 *   MPJRecomp.exe --prepare [--game <dump>] [--data <data>] [--keep] [--jobs N]
 *       builds the recomp from the player's own copy: runs builder\setup.py on the Python that comes with the bundled
 *       toolchain (toolchain\llvm-mingw\python), with the arguments after --prepare; its output (progress lines) goes
 *       to this program's output; its exit code is ours.
 *   MPJRecomp.exe --play [args] | MPJRecomp.exe <args> *       plays: runs <data>\work\gen\bin\mpj.exe with the args (none: the dump from <data>\work\mpj.ini), waits, and
 *       returns its exit code. Not built yet: exit 3.
 *   MPJRecomp.exe (no args, by hand)
 *       the launcher window. Not built for this release: its setup page (pick the extracted game, build it with the
 *       same setup.py, progress bar). Built: its main page (Play, Settings: the F1 menu's settings before the game
 *       starts, the update check). "Start the game directly next time" skips the window; Shift held at start brings it
 *       back.
 * <data>: the recompdata folder beside this program (setup.py does the same).
 * A window program (no console): the processes it starts get no console window either, and stop with it. */
#define COBJMACROS
#include "launcher.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define EXIT_NOT_BUILT 3

wchar_t g_dir[MAX_PATH], g_data[MAX_PATH];
HWND g_main;
HFONT g_font, g_font_big;

static void out(const char *s) {                        /* to the launcher's pipe, if there is one */
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s, (DWORD)strlen(s), &w, NULL);
}

static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

void utf8_to_wide(const char *s, wchar_t *o, int n) {
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, o, n)) o[0] = 0;
}

/* the command line after the program name, as typed */
static const wchar_t *args_after_program(void) {
    const wchar_t *r = GetCommandLineW();
    if (*r == L'"') { r++; while (*r && *r != L'"') r++; if (*r) r++; }
    else while (*r && *r != L' ' && *r != L'\t') r++;
    return r;
}

/* a job whose processes all end when it is closed (or when this program ends) */
static HANDLE kill_on_close_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    ZeroMemory(&li, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    return job;
}

/* starts exe with cmd (copied: CreateProcessW may write to it) in job, no console window; std handles from si */
static int start(const wchar_t *exe, const wchar_t *cmd, HANDLE job, STARTUPINFOW *si, PROCESS_INFORMATION *pi) {
    size_t len = wcslen(cmd) + 1;
    wchar_t *c = HeapAlloc(GetProcessHeap(), 0, len * sizeof *c);
    if (!c) return 0;
    memcpy(c, cmd, len * sizeof *c);
    int ok = CreateProcessW(exe, c, NULL, NULL, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, g_dir, si, pi);
    HeapFree(GetProcessHeap(), 0, c);
    if (!ok) return 0;
    if (job) AssignProcessToJobObject(job, pi->hProcess);
    ResumeThread(pi->hThread);
    CloseHandle(pi->hThread);
    return 1;
}

/* runs exe with cmd, std handles passed on; returns its exit code */
static int run(const wchar_t *exe, const wchar_t *cmd) {
    HANDLE job = kill_on_close_job();
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    if (!start(exe, cmd, job, &si, &pi)) {
        char m[200];
        snprintf(m, sizeof m, "error cannot start %ls (Windows error %lu)\n", wcsrchr(exe, L'\\') + 1, GetLastError());
        out(m);
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}

static wchar_t *join(const wchar_t *a, const wchar_t *b, const wchar_t *c) {
    size_t len = wcslen(a) + wcslen(b) + wcslen(c) + 16;
    wchar_t *s = HeapAlloc(GetProcessHeap(), 0, len * sizeof *s);
    if (s) _snwprintf(s, len, L"\"%ls\"%ls%ls", a, b, c);
    return s;
}

static int python_paths(wchar_t *py, wchar_t *script) {
    _snwprintf(py, MAX_PATH, L"%ls\\toolchain\\llvm-mingw\\python\\bin\\python.exe", g_dir);
    _snwprintf(script, MAX_PATH, L"%ls\\builder\\setup.py", g_dir);
    return exists(py) && exists(script);
}

static int prepare(const wchar_t *rest) {
    wchar_t py[MAX_PATH], script[MAX_PATH];
    if (!python_paths(py, script)) {
        out("error this release is incomplete (toolchain or builder folder missing)\n");
        return 1;
    }
    wchar_t mid[MAX_PATH + 16];
    _snwprintf(mid, MAX_PATH + 16, L" -I -u \"%ls\"", script);
    wchar_t *cmd = join(py, mid, rest);
    return cmd ? run(py, cmd) : 1;
}

static int play(const wchar_t *rest) {
    wchar_t mpj[MAX_PATH], built[MAX_PATH];
    _snwprintf(mpj, MAX_PATH, L"%ls\\work\\gen\\bin\\mpj.exe", g_data);
    _snwprintf(built, MAX_PATH, L"%ls\\work\\gen\\bin\\.built", g_data);
    if (!exists(mpj) || !exists(built)) {
        out("The game is not built yet. Start MPJRecomp.exe to set it up, or run MPJRecomp.exe --prepare --game <your extracted game>\n");
        return EXIT_NOT_BUILT;
    }
    wchar_t *cmd = join(mpj, L"", rest);
    return cmd ? run(mpj, cmd) : 1;
}

/* the first line of a small text file starting with prefix, the rest of it in out (UTF-8 file) */
static int read_line(const wchar_t *path, const char *prefix, wchar_t *outw, int n) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    char line[1024];
    int found = 0;
    size_t pl = strlen(prefix);
    while (!found && fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, prefix, pl)) continue;
        s += pl;
        while (*s == ' ' || *s == '\t' || *s == '=') s++;
        size_t l = strcspn(s, "\r\n");
        while (l && (s[l - 1] == ' ' || s[l - 1] == '\t')) l--;
        s[l] = 0;
        found = MultiByteToWideChar(CP_UTF8, 0, s, -1, outw, n) > 0;
    }
    fclose(f);
    return found;
}

/* built for this release: mpj.exe and .built there, and .built's "release" line is this release's VERSION */
static int built_for_this_release(void) {
    wchar_t mpj[MAX_PATH], built[MAX_PATH], ver[64], stamp[64] = L"";
    _snwprintf(mpj, MAX_PATH, L"%ls\\work\\gen\\bin\\mpj.exe", g_data);
    _snwprintf(built, MAX_PATH, L"%ls\\work\\gen\\bin\\.built", g_data);
    if (!exists(mpj) || !exists(built)) return 0;
    release_version(ver, 64);
    if (!*ver) return 1;                                /* no VERSION (a developer's folder): any finished build */
    return read_line(built, "release ", stamp, 64) && !wcscmp(stamp, ver);
}

/* ------------------------------------------------------------------------------------------------------- the window */
enum { ID_PATH = 100, ID_BROWSE, ID_BUILD, ID_COPY, ID_PLAY, ID_SETTINGS, ID_UPDATE, ID_NOTES, ID_TICK_UPDATE, ID_TICK_DIRECT };
#define WM_LINE (WM_APP + 1)                            /* lParam: one output line (HeapAlloc'd wide string) */
#define WM_DONE (WM_APP + 2)                            /* wParam: the build's exit code */
#define TAIL 14
#define CLIENT_W 640
#define CLIENT_H 440
enum { P_SETUP, P_HOME, P_SETTINGS };

static HWND w_intro, w_path, w_browse, w_build, w_prog, w_status, w_log, w_copy;                    /* setup */
static HWND w_title, w_ver, w_play, w_settings, w_upd, w_updb, w_notes, w_uprog, w_tick_upd, w_tick_direct;  /* home */
static int dpi = 96, page, building, wrong_input, status_red, upd_red, play_after, newer, updating, restart_after;
static HANDLE b_job, b_proc;
static wchar_t tail[TAIL][400];
static int tail_n;
int S(int v) { return MulDiv(v, dpi, 96); }

HWND ui_child(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_main,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, FALSE);
    return c;
}

static void set_status(const wchar_t *text, int red) {
    status_red = red;
    SetWindowTextW(w_status, text);
    InvalidateRect(w_status, NULL, TRUE);
}

static void set_update_line(const wchar_t *text, int red) {
    upd_red = red;
    SetWindowTextW(w_upd, text);
    InvalidateRect(w_upd, NULL, TRUE);
}

static void set_picking(int on) {                     /* the folder row and Build usable or not */
    EnableWindow(w_path, on);
    EnableWindow(w_browse, on);
    EnableWindow(w_build, on);
}

static void show(HWND *ws, int n, int on) { for (int i = 0; i < n; i++) ShowWindow(ws[i], on ? SW_SHOW : SW_HIDE); }

static void load_home(void) {
    wchar_t ver[64], built[MAX_PATH], when[64] = L"", line[200];
    release_version(ver, 64);
    _snwprintf(built, MAX_PATH, L"%ls\\work\\gen\\bin\\.built", g_data);
    read_line(built, "built ", when, 64);
    _snwprintf(line, 200, L"Version %ls%ls%ls", *ver ? ver : L"(developer build)", *when ? L"    Game built " : L"", when);
    SetWindowTextW(w_ver, line);
    wchar_t ini[MAX_PATH];
    char v[16];
    launcher_ini_path(ini);
    SendMessageW(w_tick_upd, BM_SETCHECK, !(ini_get(ini, "update_check", v, sizeof v) && !strcmp(v, "0")), 0);
    SendMessageW(w_tick_direct, BM_SETCHECK, ini_get(ini, "start_directly", v, sizeof v) && !strcmp(v, "1"), 0);
}

static void show_page(int p) {
    HWND setup[] = {w_intro, w_path, w_browse, w_build, w_prog, w_status};
    HWND home[] = {w_title, w_ver, w_play, w_settings, w_upd, w_updb, w_tick_upd, w_tick_direct};
    page = p;
    show(setup, 6, p == P_SETUP);
    if (p != P_SETUP) { ShowWindow(w_log, SW_HIDE); ShowWindow(w_copy, SW_HIDE); }
    show(home, 8, p == P_HOME);
    ShowWindow(w_notes, p == P_HOME && newer && *g_update.page ? SW_SHOW : SW_HIDE);
    ShowWindow(w_uprog, p == P_HOME && updating ? SW_SHOW : SW_HIDE);
    settings_show(p == P_SETTINGS);
    SetWindowTextW(g_main, p == P_SETUP ? L"MPJ Recomp - set up" : p == P_SETTINGS ? L"MPJ Recomp - settings" : L"MPJ Recomp");
    if (p == P_HOME) { load_home(); SetFocus(w_play); }
    if (p == P_SETUP) SetFocus(w_build);
}

/* reads the build's output (UTF-8 lines) and sends each line to the window; then its exit code */
static DWORD WINAPI reader(LPVOID arg) {
    HANDLE rd = arg;
    char buf[4096], line[2048];
    size_t ln = 0;
    DWORD got;
    while (ReadFile(rd, buf, sizeof buf, &got, NULL) && got) {
        for (DWORD i = 0; i < got; i++) {
            char ch = buf[i];
            if (ch == '\n' || ln == sizeof line - 1) {
                while (ln && line[ln - 1] == '\r') ln--;
                line[ln] = 0;
                int n = MultiByteToWideChar(CP_UTF8, 0, line, -1, NULL, 0);
                wchar_t *w = HeapAlloc(GetProcessHeap(), 0, (n ? n : 1) * sizeof *w);
                if (w) {
                    if (!n || !MultiByteToWideChar(CP_UTF8, 0, line, -1, w, n)) w[0] = 0;
                    PostMessageW(g_main, WM_LINE, 0, (LPARAM)w);
                }
                ln = 0;
                if (ch == '\n') continue;
            }
            line[ln++] = ch;
        }
    }
    CloseHandle(rd);
    WaitForSingleObject(b_proc, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(b_proc, &code);
    PostMessageW(g_main, WM_DONE, code, 0);
    return 0;
}

static void start_build(void) {
    wchar_t game[MAX_PATH], py[MAX_PATH], script[MAX_PATH];
    GetWindowTextW(w_path, game, MAX_PATH);
    wchar_t *g = game;                                  /* trim spaces and quotes; no trailing \ (it would escape ") */
    while (*g == L' ' || *g == L'"') g++;
    size_t l = wcslen(g);
    while (l && (g[l - 1] == L' ' || g[l - 1] == L'"')) g[--l] = 0;
    while (l > 3 && g[l - 1] == L'\\') g[--l] = 0;
    if (!l) { set_status(L"Pick the folder of your extracted game first.", 1); return; }
    if (l == 3 && g[2] == L'\\') g[2] = 0;              /* a drive root: D: */
    if (!python_paths(py, script)) { set_status(L"This release is incomplete (toolchain or builder folder missing).", 1); return; }

    size_t len = wcslen(py) + wcslen(script) + wcslen(g) + wcslen(g_data) + 64;
    wchar_t *cmd = HeapAlloc(GetProcessHeap(), 0, len * sizeof *cmd);
    if (!cmd) return;
    _snwprintf(cmd, len, L"\"%ls\" -I -u \"%ls\" --game \"%ls\" --data \"%ls\"", py, script, g, g_data);

    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { HeapFree(GetProcessHeap(), 0, cmd); return; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi;
    if (!b_job) b_job = kill_on_close_job();
    int ok = start(py, cmd, b_job, &si, &pi);
    HeapFree(GetProcessHeap(), 0, cmd);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); set_status(L"Cannot start the build.", 1); return; }
    b_proc = pi.hProcess;
    building = 1;
    wrong_input = 0;
    tail_n = 0;
    set_picking(0);
    ShowWindow(w_log, SW_HIDE);
    ShowWindow(w_copy, SW_HIDE);
    SendMessageW(w_prog, PBM_SETPOS, 0, 0);
    set_status(L"Starting the build...", 0);
    HANDLE t = CreateThread(NULL, 0, reader, rd, 0, NULL);
    if (t) CloseHandle(t);
}

static void on_line(wchar_t *s) {
    if (!wcsncmp(s, L"progress ", 9)) {
        wchar_t *end;
        double f = wcstod(s + 9, &end);
        while (*end == L' ') end++;
        SendMessageW(w_prog, PBM_SETPOS, (WPARAM)(f * 1000), 0);
        if (*end) set_status(end, 0);
        return;
    }
    if (!wcsncmp(s, L"wrong-input ", 12)) {             /* "wrong-input game <reason>" */
        wchar_t *r = wcschr(s + 12, L' ');
        wrong_input = 1;
        set_status(r ? r + 1 : s + 12, 1);
        return;
    }
    if (tail_n == TAIL) { memmove(tail[0], tail[1], sizeof tail - sizeof tail[0]); tail_n--; }
    _snwprintf(tail[tail_n++], 400, L"%ls", s);
}

static void on_done(DWORD code) {
    building = 0;
    CloseHandle(b_proc);
    b_proc = NULL;
    set_picking(1);
    if (code == 0) {
        SendMessageW(w_prog, PBM_SETPOS, 1000, 0);
        show_page(P_HOME);
        set_update_line(L"Built. Press Play, or set the game up first in Settings.", 0);
        update_check_start(0);
        return;
    }
    SendMessageW(w_prog, PBM_SETPOS, 0, 0);
    if (wrong_input) return;                             /* the reason is on the status line; pick again */
    wchar_t msg[96];
    _snwprintf(msg, 96, L"The build stopped (code %lu). Its last lines:", code);
    set_status(msg, 1);
    static wchar_t text[TAIL * 402];
    text[0] = 0;
    for (int i = 0; i < tail_n; i++) { wcscat(text, tail[i]); wcscat(text, L"\r\n"); }
    SetWindowTextW(w_log, text);
    ShowWindow(w_log, SW_SHOW);
    ShowWindow(w_copy, SW_SHOW);
}

static void browse(void) {
    IFileOpenDialog *d;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d)))
        return;
    FILEOPENDIALOGOPTIONS o;
    IFileOpenDialog_GetOptions(d, &o);
    IFileOpenDialog_SetOptions(d, o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(d, L"Your extracted game: the folder with exefs and romfs in it");
    if (SUCCEEDED(IFileOpenDialog_Show(d, g_main))) {
        IShellItem *it;
        if (SUCCEEDED(IFileOpenDialog_GetResult(d, &it))) {
            PWSTR p;
            if (SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p))) {
                SetWindowTextW(w_path, p);
                CoTaskMemFree(p);
                set_status(L"Press Build. It takes 15 to 60 minutes, once.", 0);
            }
            IShellItem_Release(it);
        }
    }
    IFileOpenDialog_Release(d);
}

/* --------------------------------------------------------------------------------------------------- updates (UI) */
static void on_update_info(int r, wchar_t *why) {
    wchar_t have[64], t[400];
    release_version(have, 64);
    newer = r == 1;
    SetWindowTextW(w_updb, newer ? L"Update..." : L"Check now");
    EnableWindow(w_updb, r != 2);
    switch (r) {
    case 1: _snwprintf(t, 400, L"A new version is out: %ls (you have %ls).", g_update.tag, have); set_update_line(t, 0); break;
    case 0: case 4: set_update_line(L"MPJ Recomp is up to date.", 0); break;
    case 2: set_update_line(L"Updates: this copy has no release page to ask.", 0); break;
    case 3: set_update_line(L"Update checks are off.", 0); break;
    case 5: set_update_line(L"No release has been published yet.", 0); break;
    default: _snwprintf(t, 400, L"Could not check for updates: %ls.", why ? why : L"no answer"); set_update_line(t, 1); break;
    }
    ShowWindow(w_notes, page == P_HOME && newer && *g_update.page ? SW_SHOW : SW_HIDE);
}

static void update_clicked(void) {
    if (!newer) {
        set_update_line(L"Checking for updates...", 0);
        EnableWindow(w_updb, FALSE);
        update_check_start(1);
        return;
    }
    wchar_t q[600];
    if (!*g_update.sha256 || !*g_update.url) {
        _snwprintf(q, 600, L"MPJ Recomp %ls has no Windows download with a checksum, so it cannot be installed from here.%ls",
                   g_update.tag, *g_update.page ? L" Open its page with What's new." : L"");
        MessageBoxW(g_main, q, L"MPJ Recomp", MB_OK | MB_ICONINFORMATION);
        return;
    }
    _snwprintf(q, 600, L"Download and install MPJ Recomp %ls (%.1f MB)?\n\nAfterwards the game is built again from your "
               L"copy (15 to 60 minutes). Your saves and settings stay.", g_update.tag, g_update.size / 1048576.0);
    if (MessageBoxW(g_main, q, L"MPJ Recomp", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    updating = 1;
    EnableWindow(w_play, FALSE);
    EnableWindow(w_settings, FALSE);
    EnableWindow(w_updb, FALSE);
    SendMessageW(w_uprog, PBM_SETPOS, 0, 0);
    ShowWindow(w_uprog, SW_SHOW);
    set_update_line(L"Downloading...", 0);
    update_install_start();
}

static void update_done(int ok, wchar_t *why) {
    updating = 0;
    if (ok) {
        set_update_line(L"Installed. Starting the new version...", 0);
        restart_after = 1;
        DestroyWindow(g_main);
        return;
    }
    ShowWindow(w_uprog, SW_HIDE);
    EnableWindow(w_play, TRUE);
    EnableWindow(w_settings, TRUE);
    EnableWindow(w_updb, TRUE);
    wchar_t t[600];
    _snwprintf(t, 600, L"The update was not installed: %ls.", why ? why : L"unknown reason");
    set_update_line(t, 1);
}

static void restart_new_version(void) {
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 4];
    _snwprintf(exe, MAX_PATH, L"%ls\\MPJRecomp.exe", g_dir);
    _snwprintf(cmd, MAX_PATH + 4, L"\"%ls\"", exe);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, g_dir, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

static void tick(HWND w, const char *key) {
    wchar_t ini[MAX_PATH];
    launcher_ini_path(ini);
    CreateDirectoryW(g_data, NULL);
    int on = SendMessageW(w, BM_GETCHECK, 0, 0) == BST_CHECKED;
    ini_set(ini, key, on ? "1" : "0", NULL);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: {
        g_main = h;
        /* setup page */
        w_intro = ui_child(L"STATIC", L"Pick your extracted MPJ 2.2.0: the folder with exefs "
                           L"and romfs in it (dumped from your own Switch; no keys needed).", 0, 0, 24, 20, 592, 34, 0);
        w_path = ui_child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 24, 64, 476, 24, ID_PATH);
        w_browse = ui_child(L"BUTTON", L"Browse...", WS_TABSTOP, 0, 510, 63, 106, 26, ID_BROWSE);
        w_build = ui_child(L"BUTTON", L"Build", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 24, 102, 110, 30, ID_BUILD);
        w_prog = ui_child(PROGRESS_CLASSW, L"", 0, 0, 146, 107, 470, 20, 0);
        SendMessageW(w_prog, PBM_SETRANGE32, 0, 1000);
        w_status = ui_child(L"STATIC", L"", SS_LEFT, 0, 24, 144, 592, 34, 0);
        w_log = ui_child(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL,
                         WS_EX_CLIENTEDGE, 24, 184, 592, 196, 0);
        w_copy = ui_child(L"BUTTON", L"Copy", WS_TABSTOP, 0, 510, 390, 106, 28, ID_COPY);
        ShowWindow(w_log, SW_HIDE);                      /* the log of a failed build, shown then */
        ShowWindow(w_copy, SW_HIDE);
        wchar_t ini[MAX_PATH], prev[MAX_PATH];           /* a copy picked for an earlier build */
        _snwprintf(ini, MAX_PATH, L"%ls\\work\\mpj.ini", g_data);
        if (read_line(ini, "dump", prev, MAX_PATH)) SetWindowTextW(w_path, prev);
        /* main page */
        w_title = ui_child(L"STATIC", L"MPJ Recomp", 0, 0, 24, 16, 592, 44, 0);
        SendMessageW(w_title, WM_SETFONT, (WPARAM)g_font_big, FALSE);
        w_ver = ui_child(L"STATIC", L"", 0, 0, 24, 62, 592, 20, 0);
        w_play = ui_child(L"BUTTON", L"Play", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 24, 98, 200, 52, ID_PLAY);
        SendMessageW(w_play, WM_SETFONT, (WPARAM)g_font_big, FALSE);
        w_settings = ui_child(L"BUTTON", L"Settings", WS_TABSTOP, 0, 236, 98, 150, 52, ID_SETTINGS);
        w_upd = ui_child(L"STATIC", L"", SS_LEFT, 0, 24, 180, 350, 40, 0);
        w_notes = ui_child(L"BUTTON", L"What's new", WS_TABSTOP, 0, 384, 176, 110, 30, ID_NOTES);
        w_updb = ui_child(L"BUTTON", L"Check now", WS_TABSTOP, 0, 506, 176, 110, 30, ID_UPDATE);
        w_uprog = ui_child(PROGRESS_CLASSW, L"", 0, 0, 24, 226, 592, 18, 0);
        SendMessageW(w_uprog, PBM_SETRANGE32, 0, 1000);
        w_tick_upd = ui_child(L"BUTTON", L"Check for updates once a day", WS_TABSTOP | BS_AUTOCHECKBOX, 0, 24, 262, 592, 24, ID_TICK_UPDATE);
        w_tick_direct = ui_child(L"BUTTON", L"Start the game directly next time (hold Shift while MPJRecomp starts to see this window again)",
                                 WS_TABSTOP | BS_AUTOCHECKBOX, 0, 24, 292, 592, 24, ID_TICK_DIRECT);
        settings_create();
        return 0;
    }
    case WM_COMMAND:
        if (page == P_SETTINGS && LOWORD(wp) == ID_SETTINGS_BACK) { show_page(P_HOME); return 0; }
        if (page == P_SETTINGS && settings_command(wp, lp)) return 0;
        switch (LOWORD(wp)) {
        case ID_BROWSE: browse(); return 0;
        case ID_BUILD: if (!building) start_build(); return 0;
        case ID_COPY: SendMessageW(w_log, EM_SETSEL, 0, -1); SendMessageW(w_log, WM_COPY, 0, 0); return 0;
        case ID_PLAY: if (!updating) { play_after = 1; DestroyWindow(h); } return 0;
        case ID_SETTINGS: if (!updating) show_page(P_SETTINGS); return 0;
        case ID_UPDATE: if (!updating) update_clicked(); return 0;
        case ID_NOTES:
            if (!_wcsnicmp(g_update.page, L"https://", 8)) ShellExecuteW(h, L"open", g_update.page, NULL, NULL, SW_SHOWNORMAL);
            return 0;
        case ID_TICK_UPDATE: tick(w_tick_upd, "update_check"); return 0;
        case ID_TICK_DIRECT: tick(w_tick_direct, "start_directly"); return 0;
        }
        break;
    case WM_NOTIFY: if (page == P_SETTINGS) settings_notify((NMHDR *)lp); break;
    case WM_LINE: on_line((wchar_t *)lp); HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_DONE: on_done((DWORD)wp); return 0;
    case WM_UPDATE_INFO: on_update_info((int)wp, (wchar_t *)lp); if (lp) HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_UPDATE_PROGRESS:
        SendMessageW(w_uprog, PBM_SETPOS, wp, 0);
        if (lp) { set_update_line((wchar_t *)lp, 0); HeapFree(GetProcessHeap(), 0, (void *)lp); }
        return 0;
    case WM_UPDATE_DONE: update_done((int)wp, (wchar_t *)lp); if (lp) HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_CTLCOLORSTATIC:
        if (page == P_SETTINGS && settings_is_label((HWND)lp)) {
            SetBkMode((HDC)wp, TRANSPARENT);
            SetTextColor((HDC)wp, GetSysColor(COLOR_WINDOWTEXT));
            return (LRESULT)settings_label_brush();
        }
        if ((HWND)lp == w_status || (HWND)lp == w_upd) {
            int red = (HWND)lp == w_status ? status_red : upd_red;
            SetTextColor((HDC)wp, red ? RGB(190, 0, 0) : GetSysColor(COLOR_WINDOWTEXT));
            SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
            return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
        }
        break;
    case WM_CLOSE:
        if (updating) {
            MessageBoxW(h, L"The update is being installed. Wait for it to finish.", L"MPJ Recomp", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        if (building) {
            if (MessageBoxW(h, L"Stop the build? It starts from the beginning next time.", L"MPJ Recomp",
                            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                return 0;
            TerminateJobObject(b_job, 1);               /* python, ninja, clang */
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* in front at start: Windows may refuse a new program the foreground (the program that started it lost it, e.g. while
 * Shift is held); then with the foreground window's input attached, and at least above the other windows */
static void bring_to_front(HWND h) {
    SetForegroundWindow(h);
    if (GetForegroundWindow() == h) return;
    HWND fg = GetForegroundWindow();
    DWORD fg_thread = fg ? GetWindowThreadProcessId(fg, NULL) : 0, me = GetCurrentThreadId();
    if (fg_thread && fg_thread != me && AttachThreadInput(me, fg_thread, TRUE)) {
        BringWindowToTop(h);
        SetForegroundWindow(h);
        AttachThreadInput(me, fg_thread, FALSE);
    }
    if (GetForegroundWindow() != h) {
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        FlashWindow(h, TRUE);
    }
}

static int launcher_window(int first_page) {
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES};
    InitCommonControlsEx(&icc);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HDC dc = GetDC(NULL);
    dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    NONCLIENTMETRICSW ncm = {sizeof ncm};
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW big = ncm.lfMessageFont;
    big.lfHeight = big.lfHeight * 2;
    big.lfWeight = FW_SEMIBOLD;
    g_font_big = CreateFontIndirectW(&big);

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = L"MPJRecompWindow";
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = {0, 0, S(CLIENT_W), S(CLIENT_H)};
    AdjustWindowRect(&r, style, FALSE);
    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, L"MPJ Recomp", style, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (!h) return EXIT_NOT_BUILT;
    show_page(first_page);
    if (first_page == P_HOME) update_check_start(0);
    ShowWindow(h, SW_SHOWNORMAL);
    bring_to_front(h);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(h, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (b_job) CloseHandle(b_job);
    CoUninitialize();
    if (restart_after) { restart_new_version(); return 0; }
    return play_after ? play(L"") : (first_page == P_SETUP && !built_for_this_release() ? EXIT_NOT_BUILT : 0);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cl, int show_cmd) {
    (void)inst; (void)prev; (void)cl; (void)show_cmd;
    DWORD n = GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    if (!n || n >= MAX_PATH) { out("error cannot find this program's folder\n"); return 1; }
    wchar_t *s = wcsrchr(g_dir, L'\\');
    if (s) *s = 0;
    _snwprintf(g_data, MAX_PATH, L"%ls\\recompdata", g_dir);

    const wchar_t *rest = args_after_program();
    while (*rest == L' ' || *rest == L'\t') rest++;
    if (!wcsncmp(rest, L"--prepare", 9) && (rest[9] == 0 || rest[9] == L' ' || rest[9] == L'\t'))
        return prepare(rest + 9);
    if (!wcsncmp(rest, L"--play", 6) && (rest[6] == 0 || rest[6] == L' ' || rest[6] == L'\t'))
        return play(rest + 6);                          /* the game's own args may follow */
    if (*rest) return play(rest - 1);                   /* keep the separating space before the args */

    int shift = GetAsyncKeyState(VK_SHIFT) & 0x8000;
    update_cleanup();                                   /* a finished update's old files */
    if (!built_for_this_release()) return launcher_window(P_SETUP);
    wchar_t ini[MAX_PATH];
    char v[16];
    launcher_ini_path(ini);
    if (!shift && ini_get(ini, "start_directly", v, sizeof v) && !strcmp(v, "1")) return play(L"");
    return launcher_window(P_HOME);
}
