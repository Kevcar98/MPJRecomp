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

enum { P_SETUP, P_HOME, P_ONLINE, P_SETTINGS };

/* Logs for bug reports (launcher_logs.c) */
void logs_rotate(void);                                 /* <work>\run -> run_previous, before a start */
HANDLE logs_console_file(void);                         /* <work>\run\console.log, inheritable: the game's stdout / stderr */
void logs_build_open(void);                             /* <data>\build.log: the build's whole output */
void logs_build_line(const wchar_t *s);
void logs_build_close(void);
int logs_save_zip(wchar_t *out, int n);                 /* the zip on the Desktop; 1 = made */
void logs_save_and_show(HWND owner);
void logs_offer_after_crash(DWORD code);         /* the window's pages */

/* Settings page (launcher_settings.c); ids from ID_SETTINGS_FIRST */
#define ID_SETTINGS_FIRST 400
void settings_create(void);
void settings_show(int on);
int settings_command(WPARAM wp, LPARAM lp);             /* 1 = handled */

/* The look (launcher_ui.c): Windows 11 style, dark or light as Windows says */
typedef struct {
    COLORREF bg, side, card, card_line, text, text2, text3, btn, btn_hot, btn_down, btn_line, input, input_line,
             nav_sel, nav_hot, danger, good, track, accent, accent_hot, accent_down, on_accent;
} UiColors;
extern UiColors g_c;
extern HFONT g_f_body, g_f_small, g_f_semi, g_f_h2, g_f_title, g_f_play;
enum { UI_PRIMARY, UI_SECONDARY, UI_NAV, UI_SEGMENT, UI_TOGGLE, UI_PLAY, UI_LINK, UI_SHIELD };   /* button kinds */
enum { UI_PAGE, UI_CARD, UI_SIDE };                     /* what a control sits on */
enum { UI_TEXT, UI_TEXT2, UI_TEXT3, UI_DANGER, UI_GOOD, UI_ACCENT };   /* label colours */
void ui_init(void);                                     /* before the window: GDI+, colours, fonts */
int ui_dark(void);
void ui_window_frame(HWND top);
void ui_round(HDC dc, RECT r, int radius, COLORREF fill, COLORREF border);
HWND ui_button(const wchar_t *text, int kind, int x, int y, int w, int h, int id, int region);
int ui_on(HWND b);                                      /* toggles, segments, nav: chosen */
void ui_set_on(HWND b, int on);
HWND ui_label(const wchar_t *text, HFONT f, int colour, int x, int y, int w, int h, int region, DWORD style);
void ui_set_colour(HWND l, int colour);
HWND ui_input(int x, int y, int w, int h, int id, int region, DWORD style);
HWND ui_combo(int x, int y, int w, int id, int region);
HWND ui_progress(int x, int y, int w, int region);
int ui_card(int page, int x, int y, int w, int h);      /* a card drawn behind the page's controls; its number */
void ui_card_page(int card, int page);                  /* moved to another page (-1: none) */
void ui_draw_item(const DRAWITEMSTRUCT *d);
LRESULT ui_ctlcolor(UINT m, HDC dc, HWND w);
void ui_paint(HWND h, HDC dc, int page, int sidebar_w);
void ui_input_focus(HWND e);
void ui_theme_changed(HWND top);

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
