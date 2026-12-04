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

/* runs exe with cmd, its output to out / err (NULL: ours passed on); returns its exit code */
static int run_to(const wchar_t *exe, const wchar_t *cmd, HANDLE o, HANDLE e) {
    HANDLE job = kill_on_close_job();
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = o ? o : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = e ? e : GetStdHandle(STD_ERROR_HANDLE);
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
static int run(const wchar_t *exe, const wchar_t *cmd) { return run_to(exe, cmd, NULL, NULL); }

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

/* Online play (the launcher's "Online play" choice, launcher.ini online = 0 / lan; "1" from the first version = lan): the
 * game sees a network (MPJ_NIFM_FAKE) and links with the other PCs over UDP (MPJ_PIA_LOCAL: rooms over the link; as
 * tools/play_online.ps1). LAN: the home network, or a virtual LAN (Radmin VPN, ZeroTier); the room search goes out on
 * every network adapter, so no address is needed; MPJ_LDN_PEERS (the optional host's address box) where it still does
 * not reach. No Nintendo server is involved. */
static int online_lan(void) {
    wchar_t ini[MAX_PATH];
    char v[16];
    launcher_ini_path(ini);
    return ini_get(ini, "online", v, sizeof v) && (!strcmp(v, "lan") || !strcmp(v, "1"));
}
static void online_env(void) {
    wchar_t ini[MAX_PATH], wp[256];
    char peers[256];
    launcher_ini_path(ini);
    if (!online_lan()) return;
    SetEnvironmentVariableW(L"MPJ_NIFM_FAKE", L"1");
    SetEnvironmentVariableW(L"MPJ_PIA_LOCAL", L"1");     /* the game's rooms made locally over the link, not by its server */
    if (ini_get(ini, "online_peers", peers, sizeof peers) && *peers) {
        MultiByteToWideChar(CP_UTF8, 0, peers, -1, wp, 256);
        SetEnvironmentVariableW(L"MPJ_LDN_PEERS", wp);
    }
}

static int play(const wchar_t *rest) {
    wchar_t mpj[MAX_PATH], built[MAX_PATH];
    _snwprintf(mpj, MAX_PATH, L"%ls\\work\\gen\\bin\\mpj.exe", g_data);
    _snwprintf(built, MAX_PATH, L"%ls\\work\\gen\\bin\\.built", g_data);
    if (!exists(mpj) || !exists(built)) {
        out("The game is not built yet. Start MPJRecomp.exe to set it up, or run MPJRecomp.exe --prepare --game <your extracted game>\n");
        return EXIT_NOT_BUILT;
    }
    online_env();
    wchar_t *cmd = join(mpj, L"", rest);
    if (!cmd) return 1;
    /* logs (NOTES 2026-12-04): the last run's kept as run_previous; with no console of ours (started from the window or
     * Explorer) the game's console output goes to run\console.log, and an error end offers a zip of the logs */
    logs_rotate();
    HANDLE so = GetStdHandle(STD_OUTPUT_HANDLE), log = INVALID_HANDLE_VALUE;
    int console = so && so != INVALID_HANDLE_VALUE;
    if (!console) log = logs_console_file();
    int code = log != INVALID_HANDLE_VALUE ? run_to(mpj, cmd, log, log) : run(mpj, cmd);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (!console && code != 0) logs_offer_after_crash((DWORD)code);
    return code;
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
/* ID_SETTINGS: the sidebar's Settings; ID_ONLINE / ID_ONLINE_LAN: Online play's Off / LAN */
enum { ID_PATH = 100, ID_BROWSE, ID_BUILD, ID_COPY, ID_PLAY, ID_SETTINGS, ID_UPDATE, ID_NOTES, ID_TICK_UPDATE, ID_TICK_DIRECT,
       ID_ONLINE, ID_PEERS, ID_FIREWALL, ID_ONLINE_LAN, ID_NAV_HOME, ID_NAV_ONLINE, ID_LOGS };
#define WM_LINE (WM_APP + 1)                            /* lParam: one output line (HeapAlloc'd wide string) */
#define WM_DONE (WM_APP + 2)                            /* wParam: the build's exit code */
#define WM_FW_DONE (WM_APP + 3)                         /* wParam: the firewall step's result (FW_*) */
#define TAIL 14
#define CLIENT_W 880
#define CLIENT_H 600
#define SIDE_W 208                                      /* the sidebar (not on the setup page) */

static HWND w_setup_title, w_intro, w_path_lbl, w_path, w_browse, w_build, w_prog, w_status, w_log, w_copy;       /* setup */
static HWND w_side_name, w_side_sub, w_nav_home, w_nav_online, w_settings, w_side_ver;                          /* sidebar */
static HWND w_title, w_ver, w_play, w_play_head, w_play_hint, w_upd_head, w_upd, w_updb, w_notes, w_uprog,
            w_tick_upd, w_tick_direct, w_tick_hint, w_help_head, w_help_text, w_logs, w_setup_logs;                                                             /* home */
static HWND w_on_title, w_on_sub, w_mode_lbl, w_online, w_online_lan, w_mode_hint, w_peers_lbl, w_peers, w_peers_hint,
            w_fw_lbl, w_fw_text, w_firewall, w_fw_status, w_on_foot;                                            /* online */
static int log_card = -1;                               /* the failed build's log: its own card, shown with it */
static int dpi = 96, page, building, wrong_input, fw_busy, play_after, newer, updating, restart_after;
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
    SetWindowTextW(w_status, text);
    ui_set_colour(w_status, red ? UI_DANGER : UI_TEXT2);
}

static void set_update_line(const wchar_t *text, int red) {
    SetWindowTextW(w_upd, text);
    ui_set_colour(w_upd, red ? UI_DANGER : UI_TEXT2);
}

static void set_fw_line(const wchar_t *text, int colour) {
    SetWindowTextW(w_fw_status, text);
    ui_set_colour(w_fw_status, colour);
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
    _snwprintf(line, 200, L"Version %ls", *ver ? ver : L"(developer build)");
    SetWindowTextW(w_side_ver, line);
    wchar_t ini[MAX_PATH];
    char v[16];
    launcher_ini_path(ini);
    ui_set_on(w_tick_upd, !(ini_get(ini, "update_check", v, sizeof v) && !strcmp(v, "0")));
    ui_set_on(w_tick_direct, ini_get(ini, "start_directly", v, sizeof v) && !strcmp(v, "1"));
    char peers[256];
    wchar_t wpeers[256] = L"";
    if (ini_get(ini, "online_peers", peers, sizeof peers)) MultiByteToWideChar(CP_UTF8, 0, peers, -1, wpeers, 256);
    SetWindowTextW(w_peers, wpeers);
}

/* Online play's Off / LAN shown, and what goes with it */
static void show_online_mode(void) {
    int lan = online_lan();
    ui_set_on(w_online, !lan);
    ui_set_on(w_online_lan, lan);
    EnableWindow(w_peers, lan);
    EnableWindow(w_firewall, lan && !fw_busy);
    InvalidateRect(g_main, NULL, FALSE);                 /* the address box's frame */
    SetWindowTextW(w_play_hint, lan ? L"Online play: LAN. In the game, pick Online Match to make or join a room."
                                    : L"Online play is off. Turn it on in Online to play with friends.");
}

/* "Allow through firewall" (online play): Windows Firewall drops what another PC sends first to a program it has no
 * Allow rule for, or a Block rule (a cancelled "allow access" prompt makes one, and Block wins): the other player then
 * could not join this PC's room (NOTES 2026-12-04). The button runs PowerShell elevated (Windows shows its own admin
 * prompt; nothing runs without the player's Yes) for this install's mpj.exe: its Block rules removed, one Allow rule for
 * incoming UDP on every network type added (kept if it is there already). */
enum { FW_DONE, FW_FAILED, FW_CANCELLED, FW_NOGAME };
static DWORD WINAPI firewall_job(LPVOID hwnd) {
    wchar_t exe[MAX_PATH], q[2 * MAX_PATH], script[2048], b64[8192], params[8400];
    _snwprintf(exe, MAX_PATH, L"%ls\\work\\gen\\bin\\mpj.exe", g_data);
    int r = FW_FAILED;
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) { PostMessageW((HWND)hwnd, WM_FW_DONE, FW_NOGAME, 0); return 0; }
    int k = 0;                                           /* the path in a single-quoted PowerShell string: ' doubled */
    for (const wchar_t *p = exe; *p && k < 2 * MAX_PATH - 2; p++) { if (*p == L'\'') q[k++] = L'\''; q[k++] = *p; }
    q[k] = 0;
    _snwprintf(script, 2048,
        L"$ErrorActionPreference='Stop'; $exe='%ls'; "
        L"Get-NetFirewallApplicationFilter -Program $exe -ErrorAction SilentlyContinue | Get-NetFirewallRule | "
        L"Where-Object { $_.Action -eq 'Block' } | Remove-NetFirewallRule; "
        L"$have = Get-NetFirewallApplicationFilter -Program $exe -ErrorAction SilentlyContinue | Get-NetFirewallRule | "
        L"Where-Object { $_.Action -eq 'Allow' -and $_.Direction -eq 'Inbound' -and $_.Enabled -eq 'True' -and $_.Profile -eq 'Any' }; "
        L"if (-not $have) { New-NetFirewallRule -DisplayName 'MPJ Recomp online' -Direction Inbound -Protocol UDP -Program $exe "
        L"-Action Allow -Profile Any | Out-Null }; exit 0", q);
    /* -EncodedCommand: base64 of the UTF-16LE script (no quoting through the command line) */
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *s = (const unsigned char *)script;
    size_t n = wcslen(script) * 2, o = 0;
    for (size_t i = 0; i < n && o + 4 < 8192; i += 3) {
        unsigned v = s[i] << 16 | (i + 1 < n ? s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        b64[o++] = t[v >> 18 & 63]; b64[o++] = t[v >> 12 & 63];
        b64[o++] = i + 1 < n ? t[v >> 6 & 63] : L'='; b64[o++] = i + 2 < n ? t[v & 63] : L'=';
    }
    b64[o] = 0;
    _snwprintf(params, 8400, L"-NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -EncodedCommand %ls", b64);
    SHELLEXECUTEINFOW e = {sizeof e};
    e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    e.hwnd = (HWND)hwnd;
    e.lpVerb = L"runas";
    e.lpFile = L"powershell.exe";
    e.lpParameters = params;
    e.nShow = SW_HIDE;
    if (!ShellExecuteExW(&e)) r = GetLastError() == ERROR_CANCELLED ? FW_CANCELLED : FW_FAILED;
    else {
        DWORD code = 1;
        if (e.hProcess) { WaitForSingleObject(e.hProcess, 60000); GetExitCodeProcess(e.hProcess, &code); CloseHandle(e.hProcess); }
        r = code == 0 ? FW_DONE : FW_FAILED;
    }
    PostMessageW((HWND)hwnd, WM_FW_DONE, (WPARAM)r, 0);
    return 0;
}

/* the friend's address box -> launcher.ini online_peers: IPv4 addresses, comma separated (spaces and ; become commas;
 * anything else is dropped) */
static void save_peers(void) {
    wchar_t w[256], ini[MAX_PATH];
    char out[256];
    int n = 0, comma = 1;
    GetWindowTextW(w_peers, w, 256);
    for (wchar_t *p = w; *p && n < (int)sizeof out - 1; p++) {
        if ((*p >= L'0' && *p <= L'9') || *p == L'.') { out[n++] = (char)*p; comma = 0; }
        else if ((*p == L',' || *p == L' ' || *p == L';' || *p == L'\t') && !comma) { out[n++] = ','; comma = 1; }
    }
    while (n && out[n - 1] == ',') n--;
    out[n] = 0;
    launcher_ini_path(ini);
    CreateDirectoryW(g_data, NULL);
    ini_set(ini, "online_peers", out, NULL);
}

static void show_page(int p) {
    HWND setup[] = {w_setup_title, w_intro, w_path_lbl, w_path, w_browse, w_build, w_prog, w_status};
    HWND side[] = {w_side_name, w_side_sub, w_nav_home, w_nav_online, w_settings, w_side_ver};
    HWND home[] = {w_title, w_ver, w_play, w_play_head, w_play_hint, w_upd_head, w_upd, w_updb, w_tick_upd, w_tick_direct, w_tick_hint,
                   w_help_head, w_help_text, w_logs};
    HWND online[] = {w_on_title, w_on_sub, w_mode_lbl, w_online, w_online_lan, w_mode_hint, w_peers_lbl, w_peers, w_peers_hint,
                     w_fw_lbl, w_fw_text, w_firewall, w_fw_status, w_on_foot};
    page = p;
    SendMessageW(g_main, WM_SETREDRAW, FALSE, 0);
    show(setup, 8, p == P_SETUP);
    if (p != P_SETUP) { ShowWindow(w_log, SW_HIDE); ShowWindow(w_copy, SW_HIDE); ShowWindow(w_setup_logs, SW_HIDE); ui_card_page(log_card, -1); }
    show(side, 6, p != P_SETUP);
    show(home, 14, p == P_HOME);
    show(online, 14, p == P_ONLINE);
    ShowWindow(w_notes, p == P_HOME && newer && *g_update.page ? SW_SHOW : SW_HIDE);
    ShowWindow(w_uprog, p == P_HOME && updating ? SW_SHOW : SW_HIDE);
    settings_show(p == P_SETTINGS);
    ui_set_on(w_nav_home, p == P_HOME);
    ui_set_on(w_nav_online, p == P_ONLINE);
    ui_set_on(w_settings, p == P_SETTINGS);
    SetWindowTextW(g_main, p == P_SETUP ? L"MPJ Recomp - set up" : L"MPJ Recomp");
    if (p != P_SETUP) { load_home(); show_online_mode(); }
    SendMessageW(g_main, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(g_main, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    if (p == P_HOME) SetFocus(w_play);
    if (p == P_ONLINE) SetFocus(online_lan() ? w_online_lan : w_online);
    if (p == P_SETTINGS) SetFocus(w_settings);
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
    ShowWindow(w_setup_logs, SW_HIDE);
    ui_card_page(log_card, -1);
    InvalidateRect(g_main, NULL, FALSE);
    SendMessageW(w_prog, PBM_SETPOS, 0, 0);
    logs_build_open();
    set_status(L"Starting the build...", 0);
    HANDLE t = CreateThread(NULL, 0, reader, rd, 0, NULL);
    if (t) CloseHandle(t);
}

static void on_line(wchar_t *s) {
    if (wcsncmp(s, L"progress ", 9)) logs_build_line(s);    if (!wcsncmp(s, L"progress ", 9)) {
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
    logs_build_close();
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
    ui_card_page(log_card, P_SETUP);
    ShowWindow(w_log, SW_SHOW);
    ShowWindow(w_copy, SW_SHOW);
    ShowWindow(w_setup_logs, SW_SHOW);
    InvalidateRect(g_main, NULL, FALSE);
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
    InvalidateRect(w_updb, NULL, FALSE);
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
    EnableWindow(w_nav_online, FALSE);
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
    EnableWindow(w_nav_online, TRUE);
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

static void tick(HWND w, const char *key) {           /* a switch flipped: its new state written */
    wchar_t ini[MAX_PATH];
    launcher_ini_path(ini);
    CreateDirectoryW(g_data, NULL);
    ui_set_on(w, !ui_on(w));
    ini_set(ini, key, ui_on(w) ? "1" : "0", NULL);
}

static void set_online(int lan) {
    wchar_t ini[MAX_PATH];
    launcher_ini_path(ini);
    CreateDirectoryW(g_data, NULL);
    ini_set(ini, "online", lan ? "lan" : "0", NULL);
    show_online_mode();
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: {
        g_main = h;
        ui_window_frame(h);
        /* setup page (no sidebar) */
        w_setup_title = ui_label(L"Set up MPJ Recomp", g_f_title, UI_TEXT, 40, 28, 800, 44, UI_PAGE, 0);
        w_intro = ui_label(L"Pick your extracted MPJ 2.2.0: the folder with exefs and romfs in it (dumped from your own "
                           L"Switch; no keys needed). The game is built from it once, on this PC.", g_f_body, UI_TEXT2, 40, 76, 800, 44, UI_PAGE, 0);
        ui_card(P_SETUP, 40, 132, 800, 212);
        w_path_lbl = ui_label(L"Game folder", g_f_semi, UI_TEXT, 64, 152, 400, 22, UI_CARD, 0);
        w_path = ui_input(64, 180, 600, 34, ID_PATH, UI_CARD, ES_AUTOHSCROLL);
        w_browse = ui_button(L"Browse...", UI_SECONDARY, 676, 180, 140, 34, ID_BROWSE, UI_CARD);
        w_build = ui_button(L"Build", UI_PRIMARY, 64, 232, 140, 36, ID_BUILD, UI_CARD);
        w_prog = ui_progress(222, 244, 594, UI_CARD);
        w_status = ui_label(L"Building takes 15 to 60 minutes, once.", g_f_body, UI_TEXT2, 64, 284, 752, 40, UI_CARD, SS_LEFT);
        log_card = ui_card(-1, 40, 360, 800, 196);
        w_log = ui_input(64, 378, 752, 120, 0, UI_CARD, ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_HSCROLL);
        w_copy = ui_button(L"Copy", UI_SECONDARY, 696, 510, 120, 32, ID_COPY, UI_CARD);
        w_setup_logs = ui_button(L"Save logs", UI_SECONDARY, 564, 510, 120, 32, ID_LOGS, UI_CARD);
        ShowWindow(w_setup_logs, SW_HIDE);
        ShowWindow(w_log, SW_HIDE);                      /* the log of a failed build, shown then */
        ShowWindow(w_copy, SW_HIDE);
        wchar_t ini[MAX_PATH], prev[MAX_PATH];           /* a copy picked for an earlier build */
        _snwprintf(ini, MAX_PATH, L"%ls\\work\\mpj.ini", g_data);
        if (read_line(ini, "dump", prev, MAX_PATH)) SetWindowTextW(w_path, prev);
        /* sidebar */
        w_side_name = ui_label(L"MPJ Recomp", g_f_h2, UI_TEXT, 24, 26, 172, 30, UI_SIDE, 0);
        w_side_sub = ui_label(L"for MPJ 2.2.0", g_f_small, UI_TEXT3, 24, 56, 172, 20, UI_SIDE, 0);
        w_nav_home = ui_button(L"Home", UI_NAV, 12, 100, 184, 38, ID_NAV_HOME, UI_SIDE);
        w_nav_online = ui_button(L"Online play", UI_NAV, 12, 142, 184, 38, ID_NAV_ONLINE, UI_SIDE);
        w_settings = ui_button(L"Settings", UI_NAV, 12, 184, 184, 38, ID_SETTINGS, UI_SIDE);
        w_side_ver = ui_label(L"", g_f_small, UI_TEXT3, 24, CLIENT_H - 40, 172, 20, UI_SIDE, 0);
        /* home */
        w_title = ui_label(L"MPJ Recomp", g_f_title, UI_TEXT, 240, 28, 608, 44, UI_PAGE, 0);
        w_ver = ui_label(L"", g_f_body, UI_TEXT2, 240, 74, 608, 22, UI_PAGE, 0);
        ui_card(P_HOME, 240, 112, 608, 124);
        w_play = ui_button(L"Play", UI_PLAY, 264, 136, 200, 76, ID_PLAY, UI_CARD);
        w_play_head = ui_label(L"Ready to play", g_f_h2, UI_TEXT, 488, 140, 336, 30, UI_CARD, 0);
        w_play_hint = ui_label(L"", g_f_body, UI_TEXT2, 488, 172, 336, 44, UI_CARD, SS_LEFT);
        ui_card(P_HOME, 240, 252, 608, 228);
        w_upd_head = ui_label(L"Updates", g_f_h2, UI_TEXT, 264, 270, 280, 30, UI_CARD, 0);
        w_notes = ui_button(L"What's new", UI_SECONDARY, 572, 268, 120, 32, ID_NOTES, UI_CARD);
        w_updb = ui_button(L"Check now", UI_SECONDARY, 704, 268, 120, 32, ID_UPDATE, UI_CARD);
        w_upd = ui_label(L"", g_f_body, UI_TEXT2, 264, 306, 560, 22, UI_CARD, SS_LEFT | SS_ENDELLIPSIS);
        w_uprog = ui_progress(264, 332, 560, UI_CARD);
        w_tick_upd = ui_button(L"Check for updates once a day", UI_TOGGLE, 264, 354, 560, 36, ID_TICK_UPDATE, UI_CARD);
        w_tick_direct = ui_button(L"Start the game directly next time", UI_TOGGLE, 264, 394, 560, 36, ID_TICK_DIRECT, UI_CARD);
        w_tick_hint = ui_label(L"Hold Shift while MPJRecomp starts to see this window again.", g_f_small, UI_TEXT3, 264, 432, 560, 22, UI_CARD, 0);
        ui_card(P_HOME, 240, 496, 608, 84);
        w_help_head = ui_label(L"Problems?", g_f_semi, UI_TEXT, 264, 512, 400, 22, UI_CARD, 0);
        w_help_text = ui_label(L"One zip on your Desktop, to send with a bug report.", g_f_body,
                               UI_TEXT2, 264, 536, 420, 40, UI_CARD, SS_LEFT);
        w_logs = ui_button(L"Save logs", UI_SECONDARY, 704, 520, 120, 32, ID_LOGS, UI_CARD);
        /* online */
        w_on_title = ui_label(L"Online play", g_f_title, UI_TEXT, 240, 28, 608, 44, UI_PAGE, 0);
        w_on_sub = ui_label(L"Play with friends at home or over a VPN such as Radmin VPN or ZeroTier. Rooms are made between "
                            L"your PCs; no Nintendo server is involved.", g_f_body, UI_TEXT2, 240, 74, 608, 44, UI_PAGE, 0);
        ui_card(P_ONLINE, 240, 128, 608, 380);
        w_mode_lbl = ui_label(L"Mode", g_f_semi, UI_TEXT, 264, 148, 300, 22, UI_CARD, 0);
        w_online = ui_button(L"Off", UI_SEGMENT, 264, 176, 120, 34, ID_ONLINE, UI_CARD);
        w_online_lan = ui_button(L"LAN", UI_SEGMENT, 390, 176, 120, 34, ID_ONLINE_LAN, UI_CARD);
        w_mode_hint = ui_label(L"Home network or a VPN (Radmin VPN, ZeroTier)", g_f_body, UI_TEXT2, 528, 183, 296, 22, UI_CARD, 0);
        w_peers_lbl = ui_label(L"Host's address (optional)", g_f_semi, UI_TEXT, 264, 232, 400, 22, UI_CARD, 0);
        w_peers = ui_input(264, 260, 300, 34, ID_PEERS, UI_CARD, ES_AUTOHSCROLL);
        SendMessageW(w_peers, EM_SETLIMITTEXT, 200, 0);
        w_peers_hint = ui_label(L"Leave empty: rooms are found by themselves, at home or on a VPN like Radmin VPN or ZeroTier. "
                                L"If a room does not show up, type the host's VPN or home address.", g_f_body, UI_TEXT2, 264, 302, 560, 44, UI_CARD, SS_LEFT);
        w_fw_lbl = ui_label(L"Windows Firewall", g_f_semi, UI_TEXT, 264, 364, 400, 22, UI_CARD, 0);
        w_fw_text = ui_label(L"Lets other players reach this PC. Windows asks for admin rights first.", g_f_body, UI_TEXT2,
                             264, 390, 380, 44, UI_CARD, SS_LEFT);
        w_firewall = ui_button(L"Allow", UI_SHIELD, 664, 386, 160, 36, ID_FIREWALL, UI_CARD);
        w_fw_status = ui_label(L"", g_f_body, UI_TEXT2, 264, 446, 560, 44, UI_CARD, SS_LEFT);
        w_on_foot = ui_label(L"Everyone picks LAN here; then in the game: Online Match.", g_f_small, UI_TEXT3, 240, 520, 608, 22, UI_PAGE, 0);
        settings_create();
        return 0;
    }
    case WM_COMMAND:
        if (lp && (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)) ui_input_focus((HWND)lp);
        if (page == P_SETTINGS && settings_command(wp, lp)) return 0;
        switch (LOWORD(wp)) {
        case IDOK:                                       /* Enter */
            if (page == P_HOME && !updating) { play_after = 1; DestroyWindow(h); }
            else if (page == P_SETUP && !building) start_build();
            return 0;
        case ID_LOGS: logs_save_and_show(h); return 0;
        case ID_NAV_HOME: if (page != P_HOME) show_page(P_HOME); return 0;
        case ID_NAV_ONLINE: if (!updating && page != P_ONLINE) show_page(P_ONLINE); return 0;
        case ID_BROWSE: browse(); return 0;
        case ID_BUILD: if (!building) start_build(); return 0;
        case ID_COPY: SendMessageW(w_log, EM_SETSEL, 0, -1); SendMessageW(w_log, WM_COPY, 0, 0); return 0;
        case ID_PLAY: if (!updating) { save_peers(); play_after = 1; DestroyWindow(h); } return 0;
        case ID_SETTINGS: if (!updating && page != P_SETTINGS) show_page(P_SETTINGS); return 0;
        case ID_UPDATE: if (!updating) update_clicked(); return 0;
        case ID_NOTES:
            if (!_wcsnicmp(g_update.page, L"https://", 8)) ShellExecuteW(h, L"open", g_update.page, NULL, NULL, SW_SHOWNORMAL);
            return 0;
        case ID_TICK_UPDATE: tick(w_tick_upd, "update_check"); return 0;
        case ID_TICK_DIRECT: tick(w_tick_direct, "start_directly"); return 0;
        case ID_ONLINE: set_online(0); return 0;
        case ID_ONLINE_LAN: set_online(1); return 0;
        case ID_FIREWALL:
            if (!fw_busy) {
                HANDLE th = CreateThread(NULL, 0, firewall_job, h, 0, NULL);
                if (th) { fw_busy = 1; CloseHandle(th); EnableWindow(w_firewall, FALSE); set_fw_line(L"Waiting for Windows' admin prompt (Yes to allow)...", UI_TEXT2); }
            }
            return 0;
        case ID_PEERS: if (HIWORD(wp) == EN_KILLFOCUS) save_peers(); return 0;
        }
        break;
    case WM_LINE: on_line((wchar_t *)lp); HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_DONE: on_done((DWORD)wp); return 0;
    case WM_FW_DONE:
        fw_busy = 0;
        EnableWindow(w_firewall, online_lan());
        set_fw_line(wp == FW_DONE ? L"Done: the game is allowed (other players can reach this PC)."
                    : wp == FW_CANCELLED ? L"Not changed: the admin prompt was cancelled."
                    : wp == FW_NOGAME ? L"Build the game first." : L"The firewall could not be changed.", wp == FW_DONE ? UI_GOOD : UI_DANGER);
        return 0;
    case WM_UPDATE_INFO: on_update_info((int)wp, (wchar_t *)lp); if (lp) HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_UPDATE_PROGRESS:
        SendMessageW(w_uprog, PBM_SETPOS, wp, 0);
        if (lp) { set_update_line((wchar_t *)lp, 0); HeapFree(GetProcessHeap(), 0, (void *)lp); }
        return 0;
    case WM_UPDATE_DONE: update_done((int)wp, (wchar_t *)lp); if (lp) HeapFree(GetProcessHeap(), 0, (void *)lp); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: return ui_ctlcolor(m, (HDC)wp, (HWND)lp);
    case WM_DRAWITEM: ui_draw_item((const DRAWITEMSTRUCT *)lp); return TRUE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {                                     /* off-screen, then one copy: no flicker */
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT c;
        GetClientRect(h, &c);
        HDC md = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, c.right, c.bottom), ob = SelectObject(md, bm);
        ui_paint(h, md, page, page == P_SETUP ? 0 : SIDE_W);
        BitBlt(dc, 0, 0, c.right, c.bottom, md, 0, 0, SRCCOPY);
        SelectObject(md, ob);
        DeleteObject(bm);
        DeleteDC(md);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETTINGCHANGE:                               /* Windows' light / dark app mode or accent changed */
        if (lp && !wcscmp((const wchar_t *)lp, L"ImmersiveColorSet")) ui_theme_changed(h);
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
    ui_init();                                          /* colours, fonts (g_font, g_font_big too), GDI+ */

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = NULL;                            /* painted in WM_PAINT */
    wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = L"MPJRecompWindow";
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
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
