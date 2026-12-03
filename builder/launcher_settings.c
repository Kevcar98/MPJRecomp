/* SPDX-License-Identifier: GPL-3.0-or-later
 * The launcher's Settings page: the F1 menu's rows (graphics/wt/pcmenu_rows.h, the same list the game's menu uses),
 * before the game starts. Each row is read from and written to the file the game's menu writes it to, in the work
 * folder: config\graphics.ini (most rows), mpj.ini (volume, player name, console mode, language, motion),
 * config\controllers.ini (face buttons; the keyboard's player, key `player`). A change is written at once, line by line:
 * other keys and comments stay. Not here (they need the controllers live, in the game): the per-button Controls page
 * and the Players page. */
#include "launcher.h"
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <uxtheme.h>
#include <vssym32.h>
#include "../graphics/wt/pcmenu_rows.h"

/* ------------------------------------------------------------------------------------------- small key = value files */
static char *read_all(const wchar_t *path, size_t *len) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)(n > 0 ? n : 0) + 1);
    if (b && n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) { b[n > 0 ? n : 0] = 0; *len = (size_t)(n > 0 ? n : 0); }
    return b;
}

/* line [s, e) holds `key = ...`: 1 and the value's span [vs, ve) (spaces and a trailing ; or # comment left out) */
static int line_kv(const char *b, size_t s, size_t e, const char *key, size_t *vs, size_t *ve) {
    size_t k = s, kn = strlen(key);
    if (s == 0 && e >= 3 && !memcmp(b, "\xEF\xBB\xBF", 3)) k = 3;
    while (k < e && (b[k] == ' ' || b[k] == '\t')) k++;
    if (e - k <= kn || _strnicmp(b + k, key, kn)) return 0;
    size_t p = k + kn;
    while (p < e && (b[p] == ' ' || b[p] == '\t')) p++;
    if (p >= e || b[p] != '=') return 0;
    p++;
    while (p < e && (b[p] == ' ' || b[p] == '\t')) p++;
    size_t q = p;
    while (q < e && b[q] != '\r' && b[q] != '\n' && !((b[q] == ';' || b[q] == '#') && q > p && (b[q - 1] == ' ' || b[q - 1] == '\t'))) q++;
    while (q > p && (b[q - 1] == ' ' || b[q - 1] == '\t')) q--;
    *vs = p; *ve = q;
    return 1;
}

int ini_get(const wchar_t *path, const char *key, char *out, int n) {
    size_t len, vs, ve;
    char *b = read_all(path, &len);
    if (!b) return 0;
    int found = 0;
    for (size_t s = 0; s < len && !found; ) {
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;
        if (line_kv(b, s, e, key, &vs, &ve)) { snprintf(out, (size_t)n, "%.*s", (int)(ve - vs), b + vs); found = 1; }
        s = e;
    }
    free(b);
    return found;
}

static void make_parent(const wchar_t *path) {
    wchar_t d[MAX_PATH];
    _snwprintf(d, MAX_PATH, L"%ls", path);
    wchar_t *s = wcsrchr(d, L'\\');
    if (s) { *s = 0; CreateDirectoryW(d, NULL); }
}

int ini_set(const wchar_t *path, const char *key, const char *value, const char *after) {
    size_t len = 0, vs, ve;
    char *b = read_all(path, &len);
    const char *nl = !b || strstr(b, "\r\n") ? "\r\n" : "\n";
    wchar_t tmp[MAX_PATH + 8];
    _snwprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path);
    make_parent(path);
    FILE *f = _wfopen(tmp, L"wb");
    if (!f) { free(b); return 0; }
    int have = 0, done = 0;
    for (size_t s = 0; b && s < len && !have; ) {              /* the key there at all? */
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;
        have = line_kv(b, s, e, key, &vs, &ve);
        s = e;
    }
    for (size_t s = 0; b && s < len; ) {
        size_t e = s;
        while (e < len && b[e] != '\n') e++;
        if (e < len) e++;
        if (!done && have && line_kv(b, s, e, key, &vs, &ve)) {
            fwrite(b + s, 1, vs - s, f); fputs(value, f); fwrite(b + ve, 1, e - ve, f);
            done = 1;
        } else {
            fwrite(b + s, 1, e - s, f);
            size_t k = s;
            while (k < e && (b[k] == ' ' || b[k] == '\t')) k++;
            if (!have && !done && after && !_strnicmp(b + k, after, strlen(after))) {
                if (e == s || b[e - 1] != '\n') fputs(nl, f);
                fprintf(f, "%s = %s%s", key, value, nl);
                done = 1;
            }
        }
        s = e;
    }
    if (!done) {
        if (b && len && b[len - 1] != '\n') fputs(nl, f);
        if (after) fprintf(f, "%s%s%s", len ? nl : "", after, nl);
        fprintf(f, "%s = %s%s", key, value, nl);
    }
    free(b);
    int ok = !fclose(f) && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp);
    return ok;
}

void launcher_ini_path(wchar_t *out) { _snwprintf(out, MAX_PATH, L"%ls\\launcher.ini", g_data); }

/* ------------------------------------------------------------------------------------------------- the rows' files */
enum { F_GFX, F_MPJ, F_CTL };
static int row_file(const Row *r) {
    switch (r->apply) {
    case A_INI: case A_TEXT: case A_VOLUME: case A_MOTION: return F_MPJ;
    case A_LAYOUT: case A_KBPLAYER: return F_CTL;
    default: return F_GFX;
    }
}
static void file_path(int f, wchar_t *out) {
    _snwprintf(out, MAX_PATH, f == F_MPJ ? L"%ls\\work\\mpj.ini" : f == F_CTL ? L"%ls\\work\\config\\controllers.ini"
                                                                         : L"%ls\\work\\config\\graphics.ini", g_data);
}
static const char *file_key(const Row *r) { return r->apply == A_KBPLAYER ? "player" : r->key; }      /* [keyboard] player */
static const char *file_after(const Row *r) {         /* a missing key goes into its section */
    return r->apply == A_KBPLAYER ? "[keyboard]" : row_file(r) == F_CTL ? "[general]" : NULL;
}

/* ---------------------------------------------------------------------------------------------------------- the page */
static const wchar_t *const k_tabs[] = {L"Display", L"Picture", L"Game", L"Controls"};
static const char *const k_tab_keys[4][9] = {
    {"window", "size", "vsync", "aspect", 0},
    {"resolution_scale", "upscaler", "sharpness", "frame_generation", "frame_generator", "hdr", "hdr_paper_white", "hdr_peak", 0},
    {"volume", "nickname", "docked", "language", 0},
    {"layout", "motion", "kb_player", 0},
};
#define MAXR 24
static struct { const Row *r; HWND label, ctl; int tab, extra; } g_r[MAXR];
static int g_n, g_tab;
static HWND w_tab, w_help, w_defaults, w_back, w_note;

static int nvals(const Row *r) { int n = 0; while (n < ROW_VALUES && r->val[n]) n++; return n; }
static int find_val(const Row *r, const char *v) {      /* as pcmenu.c: numbers compare as numbers (1 = 1.0) */
    for (int k = 0; k < nvals(r); k++) {
        if (!_stricmp(r->val[k], v)) return k;
        char *e;
        double a = strtod(v, &e), b = atof(r->val[k]);
        if (e != v && !*e && strspn(r->val[k], "+-.0123456789") == strlen(r->val[k]) && fabs(a - b) < 1e-6) return k;
    }
    return -1;
}

static void row_value(int i, char *v, int n) {          /* the file's value, else the game's default */
    const Row *r = g_r[i].r;
    wchar_t p[MAX_PATH];
    file_path(row_file(r), p);
    if (r->apply == A_SIZE) {
        char w[16], h[16];
        if (ini_get(p, "width", w, 16) && ini_get(p, "height", h, 16)) snprintf(v, (size_t)n, "%sx%s", w, h);
        else snprintf(v, (size_t)n, "1280x720");
        return;
    }
    if (!ini_get(p, file_key(r), v, n)) snprintf(v, (size_t)n, "%s", r->dflt ? r->dflt : "");
}

static void row_load(int i) {
    const Row *r = g_r[i].r;
    char v[128];
    wchar_t w[160];
    row_value(i, v, sizeof v);
    if (r->apply == A_TEXT) { utf8_to_wide(v, w, 160); SetWindowTextW(g_r[i].ctl, w); return; }
    SendMessageW(g_r[i].ctl, CB_RESETCONTENT, 0, 0);
    for (int k = 0; k < nvals(r); k++) {
        utf8_to_wide(r->name[k] ? r->name[k] : r->val[k], w, 160);
        SendMessageW(g_r[i].ctl, CB_ADDSTRING, 0, (LPARAM)w);
    }
    int k = find_val(r, v);
    g_r[i].extra = k < 0;
    if (k < 0) {                                        /* a value of the file that is none of the row's: shown as it is */
        wchar_t raw[160];
        utf8_to_wide(v, raw, 160);
        k = (int)SendMessageW(g_r[i].ctl, CB_ADDSTRING, 0, (LPARAM)raw);
    }
    SendMessageW(g_r[i].ctl, CB_SETCURSEL, (WPARAM)k, 0);
}

static int row_write(int i, const char *val) {
    const Row *r = g_r[i].r;
    wchar_t p[MAX_PATH];
    file_path(row_file(r), p);
    if (r->apply == A_SIZE) {
        char w[16] = "", h[16] = "";
        if (sscanf(val, "%15[0-9]x%15[0-9]", w, h) != 2) return 0;
        return ini_set(p, "width", w, NULL) && ini_set(p, "height", h, NULL);
    }
    return ini_set(p, file_key(r), val, file_after(r));
}

static void row_save(int i) {
    const Row *r = g_r[i].r;
    if (r->apply == A_TEXT) {                           /* the player's name: letters, digits, space; up to 10 (as F1) */
        wchar_t w[64];
        char v[64];
        GetWindowTextW(g_r[i].ctl, w, 64);
        int n = 0;
        for (wchar_t *s = w; *s && n < 10; s++)
            if ((*s >= L'a' && *s <= L'z') || (*s >= L'A' && *s <= L'Z') || (*s >= L'0' && *s <= L'9') || *s == L' ') v[n++] = (char)*s;
        while (n && v[n - 1] == ' ') n--;
        v[n] = 0;
        if (n) row_write(i, v);
        row_load(i);
        return;
    }
    int k = (int)SendMessageW(g_r[i].ctl, CB_GETCURSEL, 0, 0);
    if (k < 0 || k >= nvals(r)) return;                 /* the file's own value, still chosen */
    if (!row_write(i, r->val[k])) MessageBoxW(g_main, L"This setting could not be written.", L"MPJ Recomp", MB_OK | MB_ICONWARNING);
    row_load(i);
}

static void show_help(int i) {
    wchar_t w[1024];
    const Row *r = g_r[i].r;
    utf8_to_wide(r->apply == A_TEXT ? "Your name in the game (as the console's user name): letters, digits and space, up to 10. "
                                      "Applies at the next start." : r->help ? r->help : "", w, 1024);
    SetWindowTextW(w_help, w);
}

static void tab_show(int t, int on) {
    g_tab = t;
    wchar_t ctl[MAX_PATH];
    file_path(F_CTL, ctl);
    int no_ctl = GetFileAttributesW(ctl) == INVALID_FILE_ATTRIBUTES;
    int y = 52;
    for (int i = 0; i < g_n; i++) {
        int vis = on && g_r[i].tab == t;
        if (vis) {
            SetWindowPos(g_r[i].label, NULL, S(36), S(y + 4), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
            SetWindowPos(g_r[i].ctl, HWND_TOP, S(250), S(y), 0, 0, SWP_NOSIZE);
            EnableWindow(g_r[i].ctl, !(no_ctl && row_file(g_r[i].r) == F_CTL));
            row_load(i);
            y += 32;
        }
        ShowWindow(g_r[i].label, vis ? SW_SHOW : SW_HIDE);
        ShowWindow(g_r[i].ctl, vis ? SW_SHOW : SW_HIDE);
    }
    ShowWindow(w_note, on && t == 3 && no_ctl ? SW_SHOW : SW_HIDE);
    SetWindowTextW(w_help, L"Changes are saved at once, to the same files the game's F1 menu uses.");
}

void settings_create(void) {
    w_tab = ui_child(WC_TABCONTROLW, L"", WS_CLIPSIBLINGS, 0, 16, 12, 608, 360, ID_SETTINGS_FIRST + 100);
    for (int t = 0; t < 4; t++) {
        TCITEMW it = {0};
        it.mask = TCIF_TEXT;
        it.pszText = (LPWSTR)k_tabs[t];
        SendMessageW(w_tab, TCM_INSERTITEMW, (WPARAM)t, (LPARAM)&it);
    }
    for (int t = 0; t < 4; t++)
        for (int j = 0; k_tab_keys[t][j] && g_n < MAXR; j++)
            for (int i = 0; i < (int)(sizeof k_rows / sizeof k_rows[0]); i++) {
                const Row *r = &k_rows[i];
                if (strcmp(r->key, k_tab_keys[t][j])) continue;
                wchar_t w[128];
                utf8_to_wide(r->label, w, 128);
                g_r[g_n].r = r;
                g_r[g_n].tab = t;
                g_r[g_n].label = ui_child(L"STATIC", w, 0, 0, 36, 56, 206, 22, 0);
                g_r[g_n].ctl = r->apply == A_TEXT
                    ? ui_child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, 250, 52, 330, 24, ID_SETTINGS_FIRST + g_n)
                    : ui_child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 250, 52, 330, 300, ID_SETTINGS_FIRST + g_n);
                if (r->apply == A_TEXT) SendMessageW(g_r[g_n].ctl, EM_LIMITTEXT, 10, 0);
                g_n++;
                break;
            }
    w_note = ui_child(L"STATIC", L"Start the game once to set these: its controller file is made at the first start.",
                      0, 0, 36, 160, 560, 22, 0);
    w_help = ui_child(L"STATIC", L"", SS_LEFT, 0, 36, 312, 568, 54, 0);
    w_defaults = ui_child(L"BUTTON", L"Defaults", WS_TABSTOP, 0, 16, 384, 120, 30, ID_SETTINGS_FIRST + 101);
    w_back = ui_child(L"BUTTON", L"Back", WS_TABSTOP, 0, 504, 384, 120, 30, ID_SETTINGS_BACK);
    settings_show(0);
}

void settings_show(int on) {
    ShowWindow(w_tab, on ? SW_SHOW : SW_HIDE);
    ShowWindow(w_help, on ? SW_SHOW : SW_HIDE);
    ShowWindow(w_defaults, on ? SW_SHOW : SW_HIDE);
    ShowWindow(w_back, on ? SW_SHOW : SW_HIDE);
    if (on) TabCtrl_SetCurSel(w_tab, g_tab);
    tab_show(g_tab, on);
}

static void defaults(void) {
    wchar_t q[128];
    _snwprintf(q, 128, L"Set every row of %ls back to the game's default?", k_tabs[g_tab]);
    if (MessageBoxW(g_main, q, L"MPJ Recomp", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    for (int i = 0; i < g_n; i++) {
        if (g_r[i].tab != g_tab || !IsWindowEnabled(g_r[i].ctl)) continue;
        const Row *r = g_r[i].r;
        row_write(i, r->apply == A_SIZE ? "1280x720" : r->dflt ? r->dflt : "");
        row_load(i);
    }
}

int settings_command(WPARAM wp, LPARAM lp) {
    (void)lp;
    int id = LOWORD(wp), code = HIWORD(wp);
    if (id == ID_SETTINGS_FIRST + 101) { defaults(); return 1; }
    if (id < ID_SETTINGS_FIRST || id >= ID_SETTINGS_FIRST + g_n) return 0;
    int i = id - ID_SETTINGS_FIRST;
    if (code == CBN_SELCHANGE) row_save(i);
    else if (code == EN_KILLFOCUS) row_save(i);
    else if (code == CBN_SETFOCUS || code == EN_SETFOCUS) {
        show_help(i);
        if (code == EN_SETFOCUS) PostMessageW(g_r[i].ctl, EM_SETSEL, 0, -1);
    }
    return 1;
}

void settings_notify(NMHDR *n) {
    if (n->hwndFrom == w_tab && n->code == TCN_SELCHANGE) tab_show(TabCtrl_GetCurSel(w_tab), 1);
}

int settings_is_label(HWND w) {                         /* drawn on the tab page's own colour */
    if (w == w_help || w == w_note) return 1;
    for (int i = 0; i < g_n; i++)
        if (w == g_r[i].label) return 1;
    return 0;
}

HBRUSH settings_label_brush(void) {                     /* the tab page's colour (the theme's pane, else the window's) */
    static HBRUSH b;
    if (b) return b;
    COLORREF c = GetSysColor(COLOR_WINDOW);
    HTHEME t = OpenThemeData(w_tab, L"TAB");
    if (t) {
        HDC sc = GetDC(NULL), dc = CreateCompatibleDC(sc);
        HBITMAP bm = CreateCompatibleBitmap(sc, 40, 40), ob = SelectObject(dc, bm);
        RECT r = {0, 0, 40, 40};
        if (SUCCEEDED(DrawThemeBackground(t, dc, TABP_PANE, 0, &r, NULL))) c = GetPixel(dc, 20, 20);
        SelectObject(dc, ob);
        DeleteObject(bm);
        DeleteDC(dc);
        ReleaseDC(NULL, sc);
        CloseThemeData(t);
    }
    return b = CreateSolidBrush(c);
}
