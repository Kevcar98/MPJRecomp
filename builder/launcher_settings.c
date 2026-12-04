/* SPDX-License-Identifier: GPL-3.0-or-later
 * The launcher's Settings page: the F1 menu's rows (graphics/wt/pcmenu_rows.h, the same list the game's menu uses),
 * before the game starts. Each row is read from and written to the file the game's menu writes it to, in the work
 * folder: config\graphics.ini (most rows), mpj.ini (volume, player name, console mode, language, motion),
 * config\controllers.ini (input, button pictures, face buttons; the keyboard's player, key `player`; the Keyboard tab's
 * keys, [keyboard]). A change is written at once, line by line: other keys and comments stay. Not here (they need the
 * controllers live, in the game): the Players page. The Controller tab sets the button layouts without a pad. */
#include "launcher.h"
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../graphics/wt/pcmenu_rows.h"
#include "../input/wt/kb_names.h"                  /* the [keyboard] keys and their names (as the game's nnpad_sdl.c) */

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
    case A_LAYOUT: case A_KBPLAYER: case A_PROMPTS: case A_INPUT: return F_CTL;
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
#define NTAB 7
#define T_KEYS 4                                   /* the Keyboard tab: a grid of keys (key_grid), not rows */
#define T_PAD 5                                    /* the Controller tab: the button layouts (pad_*), not rows */
#define T_MOT 6                                    /* [mpj] 2026-12-04: Motion: Tilt with (a row), the controller's swing button
                                                      (mot_*), the motion keys (the key buttons from KB_MOTION on) */
#define NSEG 4                                     /* [mpj] 2026-12-04: the tab buttons; Keyboard and Controller are the bindings
                                                      view behind Controls' Edit bindings, picked by its Bindings for dropdown */
static const wchar_t *const k_tabs[NTAB] = {L"Display", L"Picture", L"Game", L"Controls", L"Keyboard", L"Controller", L"Motion"};
static const char *const k_tab_keys[NTAB][12] = {
    {"window", "size", "vsync", "aspect", 0},
    {"resolution_scale", "upscaler", "sharpness", "frame_generation", "frame_generator", "hdr", "hdr_paper_white", "hdr_peak", 0},
    {"volume", "nickname", "docked", "language", 0},
    {"input", "button_prompts", "layout", "kb_player", "motion", "motion_sensitivity", "motion_swing_strength", 0},
    {0},
    {0},
    {"motion_tilt", 0},
};
#define MAXR 32
static struct { const Row *r; HWND label, ctl; int tab, extra; } g_r[MAXR];
static int g_n, g_tab;
static HWND w_stitle, w_ssub, w_seg[NTAB], w_help, w_defaults, w_note, w_bind_l, w_bind, w_back, w_bfor_l, w_bfor;
#define ID_BIND (ID_SETTINGS_FIRST + 102)          /* Controls: Edit bindings */
#define ID_BACK (ID_SETTINGS_FIRST + 103)          /* the bindings view: back to Controls */
#define ID_BFOR (ID_SETTINGS_FIRST + 104)          /* the bindings view: Controller / Keyboard */
#define NOTE_CTL L"Start the game once to set these: its controller file is made at the first start."
#define SUB_IDLE L"The game's F1 menu settings, before it starts."
#define ID_TAB0 (ID_SETTINGS_FIRST + 110)          /* the tab buttons */
#define ID_KEY0 (ID_SETTINGS_FIRST + 120)          /* the Keyboard tab's key buttons */
#define HELP_IDLE L"Changes are saved at once, to the same files the game's F1 menu uses."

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

/* ---------------------------------------------------------------------- the Keyboard tab: one button per Switch button
 * or stick direction, showing its key(s); a click, then the new key or mouse button (Esc: as it was; Delete: unbound).
 * A key that did something else takes this one's old key (kb_assign, as the F1 menu's Keyboard page). */
#define NKEY 29                                    /* bindings 0..23 (24, walk, has no use in this game), then the motion keys */
#define NKEY_GRID 24                               /* the Keyboard view's; the rest are the Motion view's */
static const int k_key_order[NKEY] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 25, 26, 27, 28, 29};
#define HELP_KEYS L"Click a button, then press the new key or mouse button. Esc: as it was. Delete: unbound."
#define HELP_MOT L"Tilt with, Swing (controller): your controller. The keys: click, then press a key or mouse button (it may " \
                 L"also be another binding's). Esc: as it was. Delete: unbound."
static HWND w_klabel[NKEY], w_kbtn[NKEY];
static int g_kcap = -1, g_karmed;
static ULONGLONG g_kcap_t, g_kcap_end;
static void keys_read(int *b) {                    /* every binding: the file's, else the default */
    wchar_t p[MAX_PATH];
    char v[64];
    file_path(F_CTL, p);
    for (int j = 0; j < KB_BINDS; j++) b[j] = ini_get(p, kb_bind_key[j], v, sizeof v) ? kb_parse_vk(v) : kb_bind_default[j];
}
static void keys_load(void) {
    int b[KB_BINDS];
    keys_read(b);
    for (int k = 0; k < NKEY; k++) {
        char t[64];
        wchar_t w[64];
        if (k == g_kcap) snprintf(t, sizeof t, "Press a key\xE2\x80\xA6");
        else kb_bind_text(b[k_key_order[k]], 1, t, sizeof t);
        utf8_to_wide(t, w, 64);
        SetWindowTextW(w_kbtn[k], w);
    }
}
static int keys_write(const int *b) {              /* the bindings that differ from the file's */
    wchar_t p[MAX_PATH];
    int was[KB_BINDS], ok = 1;
    file_path(F_CTL, p);
    keys_read(was);
    for (int j = 0; j < KB_BINDS && ok; j++) {
        if (b[j] == was[j]) continue;
        char t[64];
        kb_bind_text(b[j], 0, t, sizeof t);
        ok = ini_set(p, kb_bind_key[j], t, "[keyboard]");
    }
    return ok;
}
static int key_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
static void CALLBACK key_timer(HWND h, UINT m, UINT_PTR id, DWORD t) {
    (void)m; (void)t;
    if (g_kcap < 0) { KillTimer(h, id); return; }
    int vk = GetForegroundWindow() == g_main ? kb_pressed(key_down) : 0;
    g_karmed |= !vk;
    ULONGLONG now = GetTickCount64();
    if (now - g_kcap_t < 8000 && !(g_karmed && vk)) return;
    if (g_karmed && vk && vk != VK_ESCAPE) {
        int b[KB_BINDS];
        keys_read(b);
        kb_assign(b, k_key_order[g_kcap], vk == VK_DELETE ? 0 : vk);
        if (!keys_write(b)) MessageBoxW(g_main, L"The keys could not be written.", L"MPJ Recomp", MB_OK | MB_ICONWARNING);
    }
    KillTimer(h, id);
    g_kcap = -1;
    g_kcap_end = now;                              /* the key that ended it (Enter, Space) must not start it again */
    keys_load();
    SetWindowTextW(w_help, g_tab == T_MOT ? HELP_MOT : HELP_KEYS);
}
static void key_capture(int k) {
    g_kcap = k; g_karmed = 0; g_kcap_t = GetTickCount64();
    keys_load();
    SetWindowTextW(w_help, L"Press the new key or mouse button for this. Esc leaves it as it is; Delete leaves it unbound.");
    SetTimer(g_main, 0x4B45, 30, key_timer);
}

/* ----------------------------------------------------------- the Controller tab: controllers.ini bind_buttons (every
 * player) and bind_buttons_p1..p8 (one player's own), as the F1 menu's Controls rows set them, without a pad: for each
 * Switch button, the controller button that does it. Picking a button that another row had swaps the two (each once).
 * The file's form: "game" / "all" (none), or 16 Switch names in the order A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS
 * LEFT UP RIGHT DOWN (nnpad_sdl.c bind_parse). */
static const char *const k_pro[16] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN"};
static const wchar_t *const k_pro_label[16] = {L"A", L"B", L"X", L"Y", L"Left stick press", L"Right stick press", L"L", L"R", L"ZL", L"ZR",
                                               L"Plus", L"Minus", L"D-pad left", L"D-pad up", L"D-pad right", L"D-pad down"};
static const int k_pad_order[16] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 12, 13, 14, 15};      /* as the F1 rows */
#define ID_MSWING (ID_SETTINGS_FIRST + 170)        /* [mpj] 2026-12-04: Motion: the controller's swing button */
static HWND w_mswing_l, w_mswing;
static int mswing_read(void) {                     /* [general] motion_swing_pad: a Pro index (default 5, the right stick press) */
    wchar_t p[MAX_PATH];
    char v[32];
    file_path(F_CTL, p);
    if (!ini_get(p, "motion_swing_pad", v, sizeof v)) return 5;
    for (int b = 0; b < 16; b++) if (!_stricmp(v, k_pro[b])) return b;
    return 5;
}
static void mswing_write(int b) {
    wchar_t p[MAX_PATH];
    file_path(F_CTL, p);
    if (!ini_set(p, "motion_swing_pad", b >= 0 && b < 16 ? k_pro[b] : "none", "[general]"))
        MessageBoxW(g_main, L"The swing button could not be written.", L"MPJ Recomp", MB_OK | MB_ICONWARNING);
}
#define ID_PADFOR (ID_SETTINGS_FIRST + 150)
#define ID_PADSET (ID_SETTINGS_FIRST + 151)
#define ID_PAD0 (ID_SETTINGS_FIRST + 152)
static HWND w_pfor_l, w_pfor, w_pset_l, w_pset, w_plabel[16], w_pcombo[16];
static int g_pch;                                  /* 0 every player, 1..8 one player */
static void pad_key(int ch, char *k, int n) { if (ch) snprintf(k, (size_t)n, "bind_buttons_p%d", ch); else snprintf(k, (size_t)n, "bind_buttons"); }
static int pad_read(int ch, unsigned char *o) {    /* 1 and the layout; 0 none (ch 0: every button its own; 1..8: as every player) */
    wchar_t p[MAX_PATH];
    char key[24], v[256];
    file_path(F_CTL, p);
    pad_key(ch, key, sizeof key);
    if (!ini_get(p, key, v, sizeof v)) return 0;
    unsigned char r[16];
    int n = 0, seen = 0;
    for (char *t = strtok(v, " \t,"); t; t = strtok(NULL, " \t,")) {
        int b = 0;
        while (b < 16 && _stricmp(t, k_pro[b])) b++;
        if (b == 16 || n == 16 || seen >> b & 1) return 0;
        seen |= 1 << b;
        r[n++] = (unsigned char)b;
    }
    if (n != 16) return 0;
    memcpy(o, r, 16);
    return 1;
}
static void pad_shown(unsigned char *r, int *custom) {      /* the layout the rows show for g_pch */
    *custom = pad_read(g_pch, r);
    if (*custom) return;
    if (g_pch && pad_read(0, r)) return;
    for (int b = 0; b < 16; b++) r[b] = (unsigned char)b;
}
static int pad_write(int ch, const unsigned char *r) {      /* r NULL: none */
    wchar_t p[MAX_PATH];
    char key[24], v[16 * 8] = "";
    file_path(F_CTL, p);
    pad_key(ch, key, sizeof key);
    if (!r) snprintf(v, sizeof v, "%s", ch ? "all" : "game");
    else for (int b = 0; b < 16; b++) { if (b) strcat(v, " "); strcat(v, k_pro[r[b]]); }
    return ini_set(p, key, v, "[general]");
}
static void pad_load(void) {
    unsigned char r[16];
    int custom;
    pad_shown(r, &custom);
    SendMessageW(w_pfor, CB_SETCURSEL, (WPARAM)g_pch, 0);
    SendMessageW(w_pset, CB_RESETCONTENT, 0, 0);
    SendMessageW(w_pset, CB_ADDSTRING, 0, (LPARAM)(g_pch ? L"Same as all players" : L"Default"));
    SendMessageW(w_pset, CB_ADDSTRING, 0, (LPARAM)L"Custom");
    SendMessageW(w_pset, CB_SETCURSEL, (WPARAM)custom, 0);
    for (int k = 0; k < 16; k++) SendMessageW(w_pcombo[k], CB_SETCURSEL, (WPARAM)r[k_pad_order[k]], 0);
}
static void pad_pick(int k) {                      /* row k: a button picked */
    int sel = (int)SendMessageW(w_pcombo[k], CB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= 16) return;
    unsigned char r[16];
    int custom, slot = k_pad_order[k];
    pad_shown(r, &custom);
    for (int b = 0; b < 16; b++) if (r[b] == sel) r[b] = r[slot];      /* the row that had it takes this one's old button */
    r[slot] = (unsigned char)sel;
    if (!pad_write(g_pch, r)) MessageBoxW(g_main, L"This setting could not be written.", L"MPJ Recomp", MB_OK | MB_ICONWARNING);
    pad_load();
}
static void pad_preset(void) {                     /* Default / Same as all players, or Custom (from what is shown) */
    int sel = (int)SendMessageW(w_pset, CB_GETCURSEL, 0, 0);
    unsigned char r[16];
    int custom;
    pad_shown(r, &custom);
    if (sel == custom) return;
    pad_write(g_pch, sel ? r : NULL);
    pad_load();
}
static void pad_show(int on) {
    HWND w[] = {w_pfor_l, w_pfor, w_pset_l, w_pset};
    for (int i = 0; i < 4; i++) ShowWindow(w[i], on ? SW_SHOW : SW_HIDE);
    for (int k = 0; k < 16; k++) { ShowWindow(w_plabel[k], on ? SW_SHOW : SW_HIDE); ShowWindow(w_pcombo[k], on ? SW_SHOW : SW_HIDE); }
    if (on) pad_load();
}
#define HELP_PAD L"Left: the Switch button. Right: the controller button that does it (by its place: on an Xbox or " \
                 L"PlayStation pad, the button where the Switch one is). Picking one that another row has swaps the two."

static void tab_show(int t, int on) {
    g_tab = t;
    wchar_t ctl[MAX_PATH];
    file_path(F_CTL, ctl);
    int no_ctl = GetFileAttributesW(ctl) == INVALID_FILE_ATTRIBUTES;
    for (int i = 0; i < g_n; i++) {
        int vis = on && g_r[i].tab == t;
        if (vis) {
            EnableWindow(g_r[i].ctl, !(no_ctl && row_file(g_r[i].r) == F_CTL));
            row_load(i);
        }
        ShowWindow(g_r[i].label, vis ? SW_SHOW : SW_HIDE);
        ShowWindow(g_r[i].ctl, vis ? SW_SHOW : SW_HIDE);
    }
    int binds = t == T_KEYS || t == T_PAD || t == T_MOT;
    for (int k = 0; k < NSEG; k++) ui_set_on(w_seg[k], k == (binds ? 3 : t));      /* the bindings: under Controls */
    ShowWindow(w_bind_l, on && t == 3 ? SW_SHOW : SW_HIDE);
    ShowWindow(w_bind, on && t == 3 ? SW_SHOW : SW_HIDE);
    EnableWindow(w_bind, !no_ctl);
    HWND bw[] = {w_back, w_bfor_l, w_bfor};
    for (int k = 0; k < 3; k++) ShowWindow(bw[k], on && binds ? SW_SHOW : SW_HIDE);
    SendMessageW(w_bfor, CB_SETCURSEL, t == T_MOT ? 2 : t == T_KEYS, 0);
    SetWindowTextW(w_ssub, binds ? L"Button bindings: what presses each Switch button." : SUB_IDLE);
    for (int k = 0; k < NKEY; k++) {
        int vis = on && t == (k < NKEY_GRID ? T_KEYS : T_MOT) && !no_ctl;
        ShowWindow(w_klabel[k], vis ? SW_SHOW : SW_HIDE);      /* no file yet: the note alone */
        ShowWindow(w_kbtn[k], vis ? SW_SHOW : SW_HIDE);
    }
    ShowWindow(w_mswing_l, on && t == T_MOT && !no_ctl ? SW_SHOW : SW_HIDE);
    ShowWindow(w_mswing, on && t == T_MOT && !no_ctl ? SW_SHOW : SW_HIDE);
    if (on && t == T_MOT && !no_ctl) SendMessageW(w_mswing, CB_SETCURSEL, mswing_read(), 0);
    if (on && (t == T_KEYS || t == T_MOT)) keys_load();
    pad_show(on && t == T_PAD && !no_ctl);
    ShowWindow(w_note, on && binds && no_ctl ? SW_SHOW : SW_HIDE);
    SetWindowTextW(w_help, on && t == T_KEYS ? HELP_KEYS : on && t == T_MOT ? HELP_MOT
                           : on && t == T_PAD ? HELP_PAD : on && t == 3 && no_ctl ? NOTE_CTL : HELP_IDLE);
    if (on) InvalidateRect(g_main, NULL, FALSE);         /* the text box's frame (Game: the player's name) */
}

/* [mpj] 2026-12-04: a row's top; Controls holds ten (with Tilt with, Swing button and Edit bindings): closer together */
static int row_y(int tab, int k) { return tab == 3 ? 174 + 35 * k : 178 + 42 * k; }

/* the page: a title, the tabs as a row of buttons, one card with the tab's rows (label left, choice right), help below */
void settings_create(void) {
    w_stitle = ui_label(L"Settings", g_f_title, UI_TEXT, 240, 28, 300, 44, UI_PAGE, 0);
    w_ssub = ui_label(SUB_IDLE, g_f_body, UI_TEXT2, 240, 74, 608, 22, UI_PAGE, 0);
    for (int t = 0; t < NSEG; t++) w_seg[t] = ui_button(k_tabs[t], UI_SEGMENT, 240 + t * 81, 110, 78, 34, ID_TAB0 + t, UI_PAGE);
    /* [mpj] 2026-12-04: the bindings view's Back (in the tab row) and Controller / Keyboard (by the title) */
    w_back = ui_button(L"Back", UI_SECONDARY, 572, 110, 100, 34, ID_BACK, UI_PAGE);
    w_bfor_l = ui_label(L"Bindings for", g_f_semi, UI_TEXT, 556, 40, 96, 22, UI_PAGE, 0);
    w_bfor = ui_combo(656, 36, 192, ID_BFOR, UI_PAGE);
    SendMessageW(w_bfor, CB_ADDSTRING, 0, (LPARAM)L"Controller");
    SendMessageW(w_bfor, CB_ADDSTRING, 0, (LPARAM)L"Keyboard");
    SendMessageW(w_bfor, CB_ADDSTRING, 0, (LPARAM)L"Motion");
    w_defaults = ui_button(L"Defaults", UI_SECONDARY, 728, 110, 120, 34, ID_SETTINGS_FIRST + 101, UI_PAGE);
    ui_card(P_SETTINGS, 240, 160, 608, 364);
    int per_tab[NTAB] = {0};
    for (int t = 0; t < NTAB; t++)
        for (int j = 0; k_tab_keys[t][j] && g_n < MAXR; j++)
            for (int i = 0; i < (int)(sizeof k_rows / sizeof k_rows[0]); i++) {
                const Row *r = &k_rows[i];
                if (strcmp(r->key, k_tab_keys[t][j])) continue;
                wchar_t w[128];
                utf8_to_wide(r->label, w, 128);
                int y = row_y(t, per_tab[t]++);
                g_r[g_n].r = r;
                g_r[g_n].tab = t;
                g_r[g_n].label = ui_label(w, g_f_body, UI_TEXT, 264, y + 7, 260, 22, UI_CARD, 0);
                g_r[g_n].ctl = r->apply == A_TEXT ? ui_input(536, y, 288, 32, ID_SETTINGS_FIRST + g_n, UI_CARD, ES_AUTOHSCROLL)
                                                  : ui_combo(536, y, 288, ID_SETTINGS_FIRST + g_n, UI_CARD);
                if (r->apply == A_TEXT) SendMessageW(g_r[g_n].ctl, EM_LIMITTEXT, 10, 0);
                g_n++;
                break;
            }
    for (int k = 0; k < NKEY_GRID; k++) {          /* the Keyboard tab: two columns of twelve */
        int col = k / 12, y = 172 + 29 * (k % 12), x = col ? 548 : 256;
        wchar_t w[64];
        utf8_to_wide(kb_bind_label[k_key_order[k]], w, 64);
        w_klabel[k] = ui_label(w, g_f_body, UI_TEXT, x, y + 3, 124, 22, UI_CARD, 0);
        w_kbtn[k] = ui_button(L"", UI_SECONDARY, x + 128, y, 152, 26, ID_KEY0 + k, UI_CARD);
    }
    /* [mpj] 2026-12-04, the Motion view: Tilt with (row 0, a row of the table), Swing (controller), the five motion keys */
    w_mswing_l = ui_label(L"Swing (controller)", g_f_body, UI_TEXT, 264, row_y(T_MOT, 1) + 7, 260, 22, UI_CARD, 0);
    w_mswing = ui_combo(536, row_y(T_MOT, 1), 288, ID_MSWING, UI_CARD);
    for (int b = 0; b < 16; b++) SendMessageW(w_mswing, CB_ADDSTRING, 0, (LPARAM)k_pro_label[b]);
    for (int k = NKEY_GRID; k < NKEY; k++) {
        static const wchar_t *const ml[5] = {L"Tilt left (keyboard)", L"Tilt forward (keyboard)", L"Tilt right (keyboard)", L"Tilt back (keyboard)", L"Swing (keyboard)"};
        int y = row_y(T_MOT, 2 + k - NKEY_GRID);
        w_klabel[k] = ui_label(ml[k - NKEY_GRID], g_f_body, UI_TEXT, 264, y + 7, 260, 22, UI_CARD, 0);
        w_kbtn[k] = ui_button(L"", UI_SECONDARY, 536, y, 288, 32, ID_KEY0 + k, UI_CARD);
    }
    /* the Controller tab: whose layout and Default / Custom, then two columns of eight Switch buttons */
    w_pfor_l = ui_label(L"Edit for", g_f_semi, UI_TEXT, 264, 180, 90, 22, UI_CARD, 0);
    w_pfor = ui_combo(356, 176, 180, ID_PADFOR, UI_CARD);
    SendMessageW(w_pfor, CB_ADDSTRING, 0, (LPARAM)L"All players");
    for (int p = 1; p <= 8; p++) { wchar_t w[16]; _snwprintf(w, 16, L"Player %d", p); SendMessageW(w_pfor, CB_ADDSTRING, 0, (LPARAM)w); }
    w_pset_l = ui_label(L"Layout", g_f_semi, UI_TEXT, 556, 180, 70, 22, UI_CARD, 0);
    w_pset = ui_combo(628, 176, 196, ID_PADSET, UI_CARD);
    for (int k = 0; k < 16; k++) {
        int col = k / 8, y = 226 + 37 * (k % 8), x = col ? 556 : 264;
        w_plabel[k] = ui_label(k_pro_label[k_pad_order[k]], g_f_body, UI_TEXT, x, y + 5, 128, 22, UI_CARD, 0);
        w_pcombo[k] = ui_combo(x + 132, y, 136, ID_PAD0 + k, UI_CARD);
        for (int b = 0; b < 16; b++) SendMessageW(w_pcombo[k], CB_ADDSTRING, 0, (LPARAM)k_pro_label[b]);
    }
    w_bind_l = ui_label(L"Button bindings", g_f_body, UI_TEXT, 264, row_y(3, per_tab[3]) + 7, 260, 22, UI_CARD, 0);      /* Controls' last row */
    w_bind = ui_button(L"Edit bindings", UI_SECONDARY, 536, row_y(3, per_tab[3]), 288, 32, ID_BIND, UI_CARD);
    w_note = ui_label(NOTE_CTL, g_f_body, UI_TEXT2, 264, 230, 560, 22, UI_CARD, 0);
    w_help = ui_label(HELP_IDLE, g_f_body, UI_TEXT2, 240, 536, 608, 48, UI_PAGE, SS_LEFT);
    settings_show(0);
}

void settings_show(int on) {
    HWND ws[] = {w_stitle, w_ssub, w_seg[0], w_seg[1], w_seg[2], w_seg[3], w_help, w_defaults};
    for (int i = 0; i < (int)(sizeof ws / sizeof ws[0]); i++) ShowWindow(ws[i], on ? SW_SHOW : SW_HIDE);
    tab_show(g_tab, on);
}

static void defaults(void) {
    wchar_t q[128];
    _snwprintf(q, 128, L"Set every row of %ls back to the game's default?", k_tabs[g_tab]);
    if (MessageBoxW(g_main, q, L"MPJ Recomp", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    if (g_tab == T_KEYS) {                          /* every key back to the game's default */
        wchar_t c[MAX_PATH];
        file_path(F_CTL, c);
        if (GetFileAttributesW(c) == INVALID_FILE_ATTRIBUTES) return;
        int b[KB_BINDS];
        keys_read(b);
        memcpy(b, kb_bind_default, KB_MOTION * sizeof *b);      /* [mpj] the motion keys are the Motion view's */
        keys_write(b);
        keys_load();
        return;
    }
    if (g_tab == T_MOT) {                           /* [mpj] 2026-12-04: the motion keys, the swing button, Tilt with */
        wchar_t c[MAX_PATH];
        file_path(F_CTL, c);
        if (GetFileAttributesW(c) != INVALID_FILE_ATTRIBUTES) {
            int b[KB_BINDS];
            keys_read(b);
            memcpy(b + KB_MOTION, kb_bind_default + KB_MOTION, (KB_BINDS - KB_MOTION) * sizeof *b);
            keys_write(b);
            mswing_write(5);
        }
        for (int i = 0; i < g_n; i++) if (g_r[i].tab == T_MOT) { row_write(i, g_r[i].r->dflt); row_load(i); }
        tab_show(T_MOT, 1);
        return;
    }
    if (g_tab == T_PAD) {                           /* the layout shown (all players or one player) back to none */
        wchar_t c[MAX_PATH];
        file_path(F_CTL, c);
        if (GetFileAttributesW(c) == INVALID_FILE_ATTRIBUTES) return;
        pad_write(g_pch, NULL);
        pad_load();
        return;
    }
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
    if (g_kcap >= 0 || GetTickCount64() - g_kcap_end < 400) return 1;      /* a key being pressed for the Keyboard tab: nothing else */
    if (id == ID_SETTINGS_FIRST + 101) { defaults(); return 1; }
    if (id >= ID_TAB0 && id < ID_TAB0 + NSEG) { if (id - ID_TAB0 != g_tab) tab_show(id - ID_TAB0, 1); return 1; }
    if (id == ID_BIND || id == ID_BACK) { if (code == BN_CLICKED) tab_show(id == ID_BIND ? T_PAD : 3, 1); return 1; }
    if (id == ID_BFOR) { if (code == CBN_SELCHANGE) { LRESULT k = SendMessageW(w_bfor, CB_GETCURSEL, 0, 0); tab_show(k == 2 ? T_MOT : k == 1 ? T_KEYS : T_PAD, 1); } return 1; }
    if (id == ID_MSWING) { if (code == CBN_SELCHANGE) { LRESULT k = SendMessageW(w_mswing, CB_GETCURSEL, 0, 0); if (k >= 0 && k < 16) mswing_write((int)k); } return 1; }
    if (id >= ID_KEY0 && id < ID_KEY0 + NKEY) { if (code == BN_CLICKED) key_capture(id - ID_KEY0); return 1; }
    if (id == ID_PADFOR) { if (code == CBN_SELCHANGE) { int s = (int)SendMessageW(w_pfor, CB_GETCURSEL, 0, 0); if (s >= 0 && s <= 8) { g_pch = s; pad_load(); } } return 1; }
    if (id == ID_PADSET) { if (code == CBN_SELCHANGE) pad_preset(); return 1; }
    if (id >= ID_PAD0 && id < ID_PAD0 + 16) { if (code == CBN_SELCHANGE) pad_pick(id - ID_PAD0); return 1; }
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
