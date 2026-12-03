/* SPDX-License-Identifier: GPL-3.0-or-later
 * MPJRecomp.exe's game launcher: shared between mpj_recomp.c (the window, its pages, prepare / play),
 * launcher_settings.c (the Settings page: the F1 menu's rows, written to the game's own files) and
 * launcher_update.c (the update check and install from the project's GitHub releases). */
#ifndef MPJ_LAUNCHER_H
#define MPJ_LAUNCHER_H
#include <windows.h>

extern wchar_t g_dir[MAX_PATH];                         /* the release folder (MPJRecomp.exe's) */
extern wchar_t g_data[MAX_PATH];                        /* <g_dir>\recompdata */
extern HWND g_main;
extern HFONT g_font, g_font_big;
int S(int v);                                           /* 96-dpi units -> pixels */
HWND ui_child(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int x, int y, int w, int h, int id);
void utf8_to_wide(const char *s, wchar_t *out, int n);

/* small "key = value" files (UTF-8): the first line whose key matches; set keeps every other line and its comments
 * (a missing key: after the line `after` when given and found, else at the end). 1 = found / written. */
int ini_get(const wchar_t *path, const char *key, char *out, int n);
int ini_set(const wchar_t *path, const char *key, const char *value, const char *after);
void launcher_ini_path(wchar_t *out);                   /* <data>\launcher.ini: the launcher's own choices */

/* Settings page (launcher_settings.c); ids from ID_SETTINGS_FIRST */
#define ID_SETTINGS_FIRST 400
#define ID_SETTINGS_BACK (ID_SETTINGS_FIRST + 102)      /* handled by the window: back to the main page */
void settings_create(void);
void settings_show(int on);
int settings_command(WPARAM wp, LPARAM lp);             /* 1 = handled */
void settings_notify(NMHDR *n);
int settings_is_label(HWND w);
HBRUSH settings_label_brush(void);                      /* their background */

/* Updates (launcher_update.c). Messages to g_main: */
#define WM_UPDATE_INFO (WM_APP + 10)                    /* the check's answer, wParam: 1 = a newer release (g_update),
                                                           0 = up to date, 2 = no release page set, 3 = checks off,
                                                           4 = checked within the day, up to date, 5 = no release published yet; -1 = failed (lParam:
                                                           wide reason, HeapAlloc'd, or 0) */
#define WM_UPDATE_PROGRESS (WM_APP + 11)                /* wParam: per mille of the download / install step; lParam: wide text (HeapAlloc'd) or 0 */
#define WM_UPDATE_DONE (WM_APP + 12)                    /* wParam 1 = installed (start the new program), 0 = failed (lParam: wide reason, HeapAlloc'd) */
typedef struct {
    wchar_t tag[64], page[512], url[1024], asset[256];
    unsigned long long size;
    char sha256[65];                                    /* lower-case hex, "" when GitHub gave none */
} UpdateInfo;
extern UpdateInfo g_update;
int update_repo(char *owner_repo, int n);               /* "owner/repo" (MPJ_UPDATE_REPO); 0 = none */
void update_check_start(int force);                     /* a thread; answers WM_UPDATE_INFO (at most once a day unless force) */
void update_install_start(void);                        /* a thread: download, check, unpack, swap the release's files */
void update_cleanup(void);                              /* at start: the previous update's old files away */
int version_newer(const wchar_t *tag, const wchar_t *have);
void release_version(wchar_t *out, int n);              /* <g_dir>\VERSION, "" when none */

#endif
