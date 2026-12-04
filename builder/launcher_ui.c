/* SPDX-License-Identifier: GPL-3.0-or-later
 * MPJRecomp.exe's look (drawing only; the pages and what they do are in mpj_recomp.c and launcher_settings.c).
 * Windows 11 style: dark or light as Windows' app mode says (switching live), the Windows accent colour, a dark title
 * bar in dark mode, Segoe UI Variable where installed, rounded cards and controls drawn anti-aliased with GDI+'s flat
 * API (gdiplus.dll, part of Windows). The controls stay ordinary Win32 windows (keyboard, Tab order, screen readers):
 * buttons are owner-drawn, edits borderless inside a drawn frame, combo boxes take Windows' own dark theme. */
#include "launcher.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <stdio.h>
#include <string.h>

UiColors g_c;
HFONT g_f_body, g_f_small, g_f_semi, g_f_h2, g_f_title, g_f_play;

/* ------------------------------------------------------------------------------------- GDI+ flat API (gdiplus.dll) */
typedef struct { UINT32 version; void *debug; BOOL no_thread, no_codecs; } GpStartupInput;
typedef void GpGraphics, GpPath, GpBrush, GpPen;
int WINAPI GdiplusStartup(ULONG_PTR *token, const GpStartupInput *in, void *out);
int WINAPI GdipCreateFromHDC(HDC dc, GpGraphics **g);
int WINAPI GdipDeleteGraphics(GpGraphics *g);
int WINAPI GdipSetSmoothingMode(GpGraphics *g, int mode);
int WINAPI GdipSetPixelOffsetMode(GpGraphics *g, int mode);
int WINAPI GdipCreateSolidFill(UINT32 argb, GpBrush **b);
int WINAPI GdipDeleteBrush(GpBrush *b);
int WINAPI GdipCreatePen1(UINT32 argb, float width, int unit, GpPen **p);
int WINAPI GdipDeletePen(GpPen *p);
int WINAPI GdipCreatePath(int fill, GpPath **p);
int WINAPI GdipDeletePath(GpPath *p);
int WINAPI GdipAddPathArc(GpPath *p, float x, float y, float w, float h, float start, float sweep);
int WINAPI GdipClosePathFigure(GpPath *p);
int WINAPI GdipFillPath(GpGraphics *g, GpBrush *b, GpPath *p);
int WINAPI GdipDrawPath(GpGraphics *g, GpPen *pen, GpPath *p);
int WINAPI GdipFillEllipse(GpGraphics *g, GpBrush *b, float x, float y, float w, float h);
int WINAPI GdipFillPolygon2(GpGraphics *g, GpBrush *b, const float *pts, int n);

static UINT32 argb(COLORREF c) { return 0xFF000000u | (UINT32)GetRValue(c) << 16 | (UINT32)GetGValue(c) << 8 | GetBValue(c); }
static GpPath *round_path(float x, float y, float w, float h, float r) {
    GpPath *p = NULL;
    GdipCreatePath(0, &p);
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    float d = r * 2;
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
    return p;
}
static GpGraphics *gfx(HDC dc) {
    GpGraphics *g = NULL;
    GdipCreateFromHDC(dc, &g);
    GdipSetSmoothingMode(g, 4);                          /* anti-alias */
    GdipSetPixelOffsetMode(g, 4);                        /* half pixel: crisp edges */
    return g;
}
/* a rounded rectangle: fill (CLR_NONE: none), border (CLR_NONE: none), radius in 96-dpi units */
void ui_round(HDC dc, RECT r, int radius, COLORREF fill, COLORREF border) {
    GpGraphics *g = gfx(dc);
    float rr = (float)S(radius);
    if (fill != CLR_NONE) {
        GpPath *p = round_path((float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), rr);
        GpBrush *b; GdipCreateSolidFill(argb(fill), &b); GdipFillPath(g, b, p); GdipDeleteBrush(b); GdipDeletePath(p);
    }
    if (border != CLR_NONE) {
        GpPath *p = round_path(r.left + 0.5f, r.top + 0.5f, r.right - r.left - 1.0f, r.bottom - r.top - 1.0f, rr);
        GpPen *pen; GdipCreatePen1(argb(border), 1.0f, 2, &pen); GdipDrawPath(g, pen, p); GdipDeletePen(pen); GdipDeletePath(p);
    }
    GdipDeleteGraphics(g);
}
static void ellipse(HDC dc, float x, float y, float d, COLORREF c) {
    GpGraphics *g = gfx(dc);
    GpBrush *b; GdipCreateSolidFill(argb(c), &b); GdipFillEllipse(g, b, x, y, d, d); GdipDeleteBrush(b);
    GdipDeleteGraphics(g);
}
static void triangle(HDC dc, float x, float y, float s, COLORREF c) {      /* a "play" mark, pointing right */
    float pts[6] = {x, y, x + s * 0.87f, y + s / 2, x, y + s};
    GpGraphics *g = gfx(dc);
    GpBrush *b; GdipCreateSolidFill(argb(c), &b); GdipFillPolygon2(g, b, pts, 3); GdipDeleteBrush(b);
    GdipDeleteGraphics(g);
}

/* ------------------------------------------------------------------------------------------------- theme, fonts */
static int g_dark;
static HBRUSH br_bg, br_side, br_card, br_input;
int ui_dark(void) { return g_dark; }

static int reg_dword(HKEY root, const wchar_t *key, const wchar_t *name, DWORD *out) {
    DWORD n = sizeof *out;
    return RegGetValueW(root, key, name, RRF_RT_REG_DWORD, NULL, out, &n) == ERROR_SUCCESS;
}
static COLORREF mix(COLORREF a, COLORREF b, int pct_b) {
    return RGB((GetRValue(a) * (100 - pct_b) + GetRValue(b) * pct_b) / 100, (GetGValue(a) * (100 - pct_b) + GetGValue(b) * pct_b) / 100,
               (GetBValue(a) * (100 - pct_b) + GetBValue(b) * pct_b) / 100);
}
static void accent_colours(void) {
    /* Explorer\Accent AccentPalette: 8 RGBA colours, light 3, light 2, light 1, base, dark 1, dark 2, dark 3. Windows 11
     * draws accent buttons in light 2 on dark mode (dark text) and dark 1 on light mode (white text). */
    BYTE pal[32];
    DWORD n = sizeof pal;
    COLORREF base = RGB(0, 103, 192);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette",
                     RRF_RT_REG_BINARY, NULL, pal, &n) == ERROR_SUCCESS && n >= 32) {
        int i = g_dark ? 1 : 4;
        g_c.accent = RGB(pal[4 * i], pal[4 * i + 1], pal[4 * i + 2]);
    } else {
        DWORD a;                                          /* DWM AccentColor: 0xAABBGGRR */
        if (reg_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", &a)) base = a & 0xFFFFFF;
        g_c.accent = g_dark ? mix(base, RGB(255, 255, 255), 45) : base;
    }
    int lum = (GetRValue(g_c.accent) * 299 + GetGValue(g_c.accent) * 587 + GetBValue(g_c.accent) * 114) / 1000;
    g_c.on_accent = lum > 150 ? RGB(0, 0, 0) : RGB(255, 255, 255);
    g_c.accent_hot = mix(g_c.accent, g_dark ? RGB(0, 0, 0) : RGB(255, 255, 255), 10);
    g_c.accent_down = mix(g_c.accent, g_dark ? RGB(0, 0, 0) : RGB(255, 255, 255), 20);
}

void ui_theme_load(void) {
    DWORD light = 1;
    reg_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", &light);
    g_dark = !light;
    wchar_t force[16];                                    /* MPJ_LAUNCHER_THEME=dark / light: for tests and screenshots */
    if (GetEnvironmentVariableW(L"MPJ_LAUNCHER_THEME", force, 16)) g_dark = !_wcsicmp(force, L"dark");
    if (g_dark) {
        g_c.bg = RGB(32, 32, 32);        g_c.side = RGB(26, 26, 26);       g_c.card = RGB(43, 43, 43);
        g_c.card_line = RGB(56, 56, 56); g_c.text = RGB(255, 255, 255);    g_c.text2 = RGB(197, 197, 197);
        g_c.text3 = RGB(150, 150, 150);  g_c.btn = RGB(55, 55, 55);        g_c.btn_hot = RGB(62, 62, 62);
        g_c.btn_down = RGB(48, 48, 48);  g_c.btn_line = RGB(70, 70, 70);   g_c.input = RGB(31, 31, 31);
        g_c.input_line = RGB(76, 76, 76); g_c.nav_sel = RGB(45, 45, 45);   g_c.nav_hot = RGB(38, 38, 38);
        g_c.danger = RGB(255, 153, 164); g_c.good = RGB(108, 203, 95);     g_c.track = RGB(64, 64, 64);
    } else {
        g_c.bg = RGB(243, 243, 243);     g_c.side = RGB(235, 235, 235);    g_c.card = RGB(255, 255, 255);
        g_c.card_line = RGB(229, 229, 229); g_c.text = RGB(26, 26, 26);    g_c.text2 = RGB(96, 96, 96);
        g_c.text3 = RGB(130, 130, 130);  g_c.btn = RGB(251, 251, 251);     g_c.btn_hot = RGB(246, 246, 246);
        g_c.btn_down = RGB(240, 240, 240); g_c.btn_line = RGB(214, 214, 214); g_c.input = RGB(255, 255, 255);
        g_c.input_line = RGB(200, 200, 200); g_c.nav_sel = RGB(224, 224, 224); g_c.nav_hot = RGB(229, 229, 229);
        g_c.danger = RGB(196, 43, 28);   g_c.good = RGB(15, 123, 15);      g_c.track = RGB(220, 220, 220);
    }
    accent_colours();
    if (br_bg) { DeleteObject(br_bg); DeleteObject(br_side); DeleteObject(br_card); DeleteObject(br_input); }
    br_bg = CreateSolidBrush(g_c.bg); br_side = CreateSolidBrush(g_c.side);
    br_card = CreateSolidBrush(g_c.card); br_input = CreateSolidBrush(g_c.input);
}

static int CALLBACK font_found(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM p) {
    (void)lf; (void)tm; (void)type; *(int *)p = 1; return 0;
}
static HFONT font(const wchar_t *face, int pt, int weight) {
    return CreateFontW(-MulDiv(pt, S(96), 72), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, face);
}
static void fonts(void) {
    int found = 0;
    LOGFONTW lf = {0};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy(lf.lfFaceName, L"Segoe UI Variable Text");
    HDC dc = GetDC(NULL);
    EnumFontFamiliesExW(dc, &lf, font_found, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    const wchar_t *text = found ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t *disp = found ? L"Segoe UI Variable Display" : L"Segoe UI";
    g_f_body = font(text, 10, FW_NORMAL);
    g_f_small = font(text, 9, FW_NORMAL);
    g_f_semi = font(text, 10, FW_SEMIBOLD);
    g_f_h2 = font(disp, 13, FW_SEMIBOLD);
    g_f_title = font(disp, 22, FW_SEMIBOLD);
    g_f_play = font(disp, 15, FW_SEMIBOLD);
    g_font = g_f_body;
    g_font_big = g_f_title;
}

/* Windows' dark menus / scroll bars / combo lists for this program (uxtheme ordinals 135 SetPreferredAppMode, 133
 * AllowDarkModeForWindow: what Explorer uses; absent on old Windows 10: then the light ones) */
static BOOL (WINAPI *p_allow_dark)(HWND, BOOL);
static void dark_mode_api(void) {
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    int (WINAPI *pref)(int) = (int (WINAPI *)(int))(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    p_allow_dark = (BOOL (WINAPI *)(HWND, BOOL))(void *)GetProcAddress(ux, MAKEINTRESOURCEA(133));
    if (pref) pref(1);                                    /* AllowDark: follow the app mode */
}

void ui_init(void) {
    ULONG_PTR tok;
    GpStartupInput in = {1, NULL, FALSE, FALSE};
    GdiplusStartup(&tok, &in, NULL);
    dark_mode_api();
    ui_theme_load();
    fonts();
}

/* the window's frame: dark title bar in dark mode, caption in the sidebar's colour, rounded corners (Windows 11) */
void ui_window_frame(HWND h) {
    BOOL dark = g_dark;
    DwmSetWindowAttribute(h, 20, &dark, sizeof dark);    /* DWMWA_USE_IMMERSIVE_DARK_MODE */
    COLORREF cap = g_c.side, txt = g_c.text;
    DwmSetWindowAttribute(h, 35, &cap, sizeof cap);      /* DWMWA_CAPTION_COLOR (Windows 11; ignored before) */
    DwmSetWindowAttribute(h, 36, &txt, sizeof txt);      /* DWMWA_TEXT_COLOR */
    int round = 2;
    DwmSetWindowAttribute(h, 33, &round, sizeof round);  /* DWMWA_WINDOW_CORNER_PREFERENCE: round */
}

/* ---------------------------------------------------------------------------------------------------- controls */
#define P_KIND L"ui_kind"
#define P_ON L"ui_on"
#define P_HOT L"ui_hot"
#define P_CARD L"ui_card"
#define P_COL L"ui_col"

static HBRUSH region_brush(HWND w) { return GetPropW(w, P_CARD) ? br_card : GetPropW(w, L"ui_side") ? br_side : br_bg; }
static COLORREF region_colour(HWND w) { return GetPropW(w, P_CARD) ? g_c.card : GetPropW(w, L"ui_side") ? g_c.side : g_c.bg; }

static LRESULT CALLBACK hover_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    (void)id; (void)data;
    if (m == WM_MOUSEMOVE && !GetPropW(h, P_HOT)) {
        SetPropW(h, P_HOT, (HANDLE)1);
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        InvalidateRect(h, NULL, FALSE);
    } else if (m == WM_MOUSELEAVE) {
        RemovePropW(h, P_HOT);
        InvalidateRect(h, NULL, FALSE);
    } else if (m == WM_ERASEBKGND) return 1;
    else if (m == WM_LBUTTONDBLCLK) m = WM_LBUTTONDOWN;  /* two quick clicks are two clicks */
    else if (m == WM_NCDESTROY) { RemovePropW(h, P_HOT); RemovePropW(h, P_KIND); RemovePropW(h, P_ON); RemovePropW(h, P_CARD); }
    return DefSubclassProc(h, m, wp, lp);
}

HWND ui_button(const wchar_t *text, int kind, int x, int y, int w, int h, int id, int region) {
    HWND b = ui_child(L"BUTTON", text, WS_TABSTOP | BS_OWNERDRAW, 0, x, y, w, h, id);
    SetPropW(b, P_KIND, (HANDLE)(INT_PTR)(kind + 1));
    if (region == UI_CARD) SetPropW(b, P_CARD, (HANDLE)1);
    if (region == UI_SIDE) SetPropW(b, L"ui_side", (HANDLE)1);
    SetWindowSubclass(b, hover_proc, 1, 0);
    SendMessageW(b, WM_SETFONT, (WPARAM)(kind == UI_PLAY ? g_f_play : kind == UI_NAV || kind == UI_PRIMARY ? g_f_semi : g_f_body), FALSE);
    return b;
}
int ui_on(HWND b) { return GetPropW(b, P_ON) != NULL; }
void ui_set_on(HWND b, int on) {
    if (on) SetPropW(b, P_ON, (HANDLE)1); else RemovePropW(b, P_ON);
    InvalidateRect(b, NULL, FALSE);
}

HWND ui_label(const wchar_t *text, HFONT f, int colour, int x, int y, int w, int h, int region, DWORD style) {
    HWND l = ui_child(L"STATIC", text, style | SS_NOPREFIX, 0, x, y, w, h, 0);
    SendMessageW(l, WM_SETFONT, (WPARAM)f, FALSE);
    SetPropW(l, P_COL, (HANDLE)(INT_PTR)(colour + 1));
    if (region == UI_CARD) SetPropW(l, P_CARD, (HANDLE)1);
    if (region == UI_SIDE) SetPropW(l, L"ui_side", (HANDLE)1);
    return l;
}
void ui_set_colour(HWND l, int colour) {
    SetPropW(l, P_COL, (HANDLE)(INT_PTR)(colour + 1));
    InvalidateRect(l, NULL, TRUE);
}

#define MAX_INPUTS 32
static HWND g_inputs[MAX_INPUTS];
static int g_ninputs;
static void themed(HWND w, const wchar_t *dark_class) {
    if (p_allow_dark) p_allow_dark(w, g_dark);
    SetWindowTheme(w, g_dark ? dark_class : NULL, NULL);
}
/* an edit inside a drawn rounded frame (x, y, w, h: the frame) */
HWND ui_input(int x, int y, int w, int h, int id, int region, DWORD style) {
    int multi = (style & ES_MULTILINE) != 0;
    HWND e = ui_child(L"EDIT", L"", WS_TABSTOP | style, 0, x + 10, y + (multi ? 6 : (h - 20) / 2), w - (multi ? 12 : 20),
                      multi ? h - 12 : 20, id);
    if (region == UI_CARD) SetPropW(e, P_CARD, (HANDLE)1);
    if (g_ninputs < MAX_INPUTS) g_inputs[g_ninputs++] = e;
    SetPropW(e, L"ui_frame", (HANDLE)(INT_PTR)MAKELONG(x, y));
    SetPropW(e, L"ui_frame2", (HANDLE)(INT_PTR)MAKELONG(w, h));
    if (multi) themed(e, L"DarkMode_Explorer");
    return e;
}
HWND ui_combo(int x, int y, int w, int id, int region) {
    HWND c = ui_child(WC_COMBOBOXW, L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0, x, y, w, 320, id);
    if (region == UI_CARD) SetPropW(c, P_CARD, (HANDLE)1);
    SetPropW(c, L"ui_combo", (HANDLE)1);
    themed(c, L"DarkMode_CFD");
    SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)-1, S(24));      /* after the theme (it sets the font's height again) */
    return c;
}

/* ------------------------------------------------------------------------------------------- the progress bar */
static LRESULT CALLBACK progress_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case PBM_SETRANGE32: SetPropW(h, L"ui_max", (HANDLE)(INT_PTR)(lp > 0 ? lp : 100)); return 0;
    case PBM_SETPOS: SetPropW(h, L"ui_pos", (HANDLE)(INT_PTR)wp); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, region_brush(h));
        int max = (int)(INT_PTR)GetPropW(h, L"ui_max"), pos = (int)(INT_PTR)GetPropW(h, L"ui_pos");
        if (max <= 0) max = 100;
        int mid = (r.bottom - r.top) / 2, th = S(4);
        RECT t = {r.left, r.top + mid - th / 2, r.right, r.top + mid - th / 2 + th};
        ui_round(dc, t, 2, g_c.track, CLR_NONE);
        if (pos > 0) {
            RECT f = t;
            f.right = f.left + (int)((long long)(t.right - t.left) * (pos > max ? max : pos) / max);
            if (f.right - f.left < th) f.right = f.left + th;
            ui_round(dc, f, 2, g_c.accent, CLR_NONE);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCDESTROY: RemovePropW(h, L"ui_max"); RemovePropW(h, L"ui_pos"); RemovePropW(h, P_CARD); break;
    }
    return DefWindowProcW(h, m, wp, lp);
}
HWND ui_progress(int x, int y, int w, int region) {
    static int reg;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = progress_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.lpszClassName = L"MPJProgress";
        RegisterClassW(&wc);
        reg = 1;
    }
    HWND p = ui_child(L"MPJProgress", L"", 0, 0, x, y, w, 12, 0);
    if (region == UI_CARD) SetPropW(p, P_CARD, (HANDLE)1);
    SendMessageW(p, PBM_SETRANGE32, 0, 1000);
    return p;
}

/* ----------------------------------------------------------------------------------------------------- drawing */
static void text_in(HDC dc, const wchar_t *t, RECT r, COLORREF c, HFONT f, UINT fmt) {
    HFONT of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, t, -1, &r, fmt | DT_NOPREFIX);
    SelectObject(dc, of);
}
static void shield(HDC dc, int x, int y, int s, COLORREF c) {      /* a small shield outline: "asks for admin rights" */
    HPEN p = CreatePen(PS_SOLID, S(1) + 1, c), op = SelectObject(dc, p);
    HBRUSH ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    POINT pts[6] = {{x + s / 2, y}, {x + s, y + s / 5}, {x + s, y + s / 2}, {x + s / 2, y + s}, {x, y + s / 2}, {x, y + s / 5}};
    Polygon(dc, pts, 6);
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(p);
}

void ui_draw_item(const DRAWITEMSTRUCT *d) {
    if (d->CtlType != ODT_BUTTON) return;
    HWND b = d->hwndItem;
    int kind = (int)(INT_PTR)GetPropW(b, P_KIND) - 1, hot = GetPropW(b, P_HOT) != NULL, on = ui_on(b);
    int down = (d->itemState & ODS_SELECTED) != 0, off = (d->itemState & ODS_DISABLED) != 0;
    int focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    RECT r = d->rcItem;
    int w = r.right - r.left, h = r.bottom - r.top;
    /* off-screen, then one copy: no flicker */
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP bm = CreateCompatibleBitmap(d->hDC, w, h), obm = SelectObject(dc, bm);
    RECT a = {0, 0, w, h};
    FillRect(dc, &a, region_brush(b));
    wchar_t t[128];
    GetWindowTextW(b, t, 128);
    HFONT f = (HFONT)SendMessageW(b, WM_GETFONT, 0, 0);
    COLORREF tc = off ? g_c.text3 : g_c.text;
    switch (kind) {
    case UI_PRIMARY: case UI_PLAY: {
        COLORREF fill = off ? g_c.btn_line : down ? g_c.accent_down : hot ? g_c.accent_hot : g_c.accent;
        ui_round(dc, a, kind == UI_PLAY ? 8 : 4, fill, CLR_NONE);
        tc = off ? g_c.text3 : g_c.on_accent;
        if (kind == UI_PLAY) {
            HFONT of = SelectObject(dc, f);
            SIZE sz;
            GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
            SelectObject(dc, of);
            int tri = S(14), gap = S(12), x0 = (w - (tri + gap + sz.cx)) / 2;
            triangle(dc, (float)x0, (float)(h - tri) / 2, (float)tri, tc);
            RECT tr = {x0 + tri + gap, 0, w, h};
            text_in(dc, t, tr, tc, f, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        } else text_in(dc, t, a, tc, f, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        break;
    }
    case UI_SECONDARY: case UI_SHIELD: {
        COLORREF fill = off ? g_c.btn : down ? g_c.btn_down : hot ? g_c.btn_hot : g_c.btn;
        ui_round(dc, a, 4, fill, g_c.btn_line);
        if (kind == UI_SHIELD) {
            HFONT of = SelectObject(dc, f);
            SIZE sz;
            GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
            SelectObject(dc, of);
            int s = S(14), gap = S(8), x0 = (w - (s + gap + sz.cx)) / 2;
            shield(dc, x0, (h - s) / 2, s, off ? g_c.text3 : g_c.accent);
            RECT tr = {x0 + s + gap, 0, w, h};
            text_in(dc, t, tr, tc, f, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        } else text_in(dc, t, a, tc, f, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        break;
    }
    case UI_LINK: {
        RECT tr = a;
        text_in(dc, t, tr, off ? g_c.text3 : hot ? g_c.accent_hot : g_c.accent, f, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        break;
    }
    case UI_NAV: {
        if (on || hot) ui_round(dc, a, 4, on ? g_c.nav_sel : g_c.nav_hot, CLR_NONE);
        if (on) { RECT bar = {0, h / 2 - S(8), S(3), h / 2 + S(8)}; ui_round(dc, bar, 2, g_c.accent, CLR_NONE); }
        RECT tr = {S(16), 0, w, h};
        text_in(dc, t, tr, off ? g_c.text3 : g_c.text, on ? g_f_semi : g_f_body, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        break;
    }
    case UI_SEGMENT: {
        COLORREF fill = on ? g_c.accent : down ? g_c.btn_down : hot ? g_c.btn_hot : g_c.btn;
        ui_round(dc, a, 4, fill, on ? CLR_NONE : g_c.btn_line);
        text_in(dc, t, a, on ? g_c.on_accent : tc, on ? g_f_semi : f, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
        break;
    }
    case UI_TOGGLE: {                                     /* a switch at the right, the text at the left */
        int tw = S(40), th = S(20);
        RECT tr = {w - tw, (h - th) / 2, w, (h - th) / 2 + th};
        if (on) ui_round(dc, tr, 10, off ? g_c.btn_line : hot ? g_c.accent_hot : g_c.accent, CLR_NONE);
        else ui_round(dc, tr, 10, hot ? g_c.btn_hot : g_c.input, off ? g_c.btn_line : g_c.text2);
        float k = (float)S(hot && !off ? 14 : 12), kx = on ? (float)(tr.right - S(4)) - k : (float)(tr.left + S(4)) + (hot ? 0.0f : 1.0f);
        ellipse(dc, kx, (float)tr.top + (th - k) / 2, k, on ? g_c.on_accent : off ? g_c.text3 : g_c.text2);
        RECT lr = {0, 0, w - tw - S(12), h};
        text_in(dc, t, lr, tc, f, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        break;
    }
    }
    if (focus && kind != UI_TOGGLE) {
        RECT fr = a;
        ui_round(dc, fr, kind == UI_PLAY ? 8 : 4, CLR_NONE, g_c.text);
    } else if (focus) {
        RECT fr = {w - S(44), (h - S(24)) / 2, w, (h - S(24)) / 2 + S(24)};
        ui_round(dc, fr, 12, CLR_NONE, g_c.text);
    }
    BitBlt(d->hDC, r.left, r.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
}

/* WM_CTLCOLOR*: labels and edits on their region's colour */
LRESULT ui_ctlcolor(UINT m, HDC dc, HWND w) {
    SetBkMode(dc, OPAQUE);
    if (m == WM_CTLCOLOREDIT || (m == WM_CTLCOLORSTATIC && GetPropW(w, L"ui_frame"))) {
        SetTextColor(dc, IsWindowEnabled(w) ? g_c.text : g_c.text3);
        SetBkColor(dc, g_c.input);
        return (LRESULT)br_input;
    }
    if (m == WM_CTLCOLORLISTBOX) {
        SetTextColor(dc, g_c.text);
        SetBkColor(dc, g_c.input);
        return (LRESULT)br_input;
    }
    int col = (int)(INT_PTR)GetPropW(w, P_COL) - 1;
    COLORREF c = col == UI_TEXT2 ? g_c.text2 : col == UI_TEXT3 ? g_c.text3 : col == UI_DANGER ? g_c.danger
               : col == UI_GOOD ? g_c.good : col == UI_ACCENT ? g_c.accent : g_c.text;
    SetTextColor(dc, c);
    SetBkColor(dc, region_colour(w));
    return (LRESULT)region_brush(w);
}

/* the parent's own drawing: background, sidebar, the page's cards, the input frames */
#define MAX_CARDS 24
static struct { int page; RECT r; } g_cards[MAX_CARDS];
static int g_ncards;
int ui_card(int page, int x, int y, int w, int h) {
    if (g_ncards >= MAX_CARDS) return -1;
    RECT r = {S(x), S(y), S(x + w), S(y + h)};
    g_cards[g_ncards].page = page;
    g_cards[g_ncards].r = r;
    return g_ncards++;
}
void ui_card_page(int card, int page) { if (card >= 0 && card < g_ncards) g_cards[card].page = page; }
void ui_paint(HWND h, HDC dc, int page, int sidebar_w) {
    RECT c;
    GetClientRect(h, &c);
    FillRect(dc, &c, br_bg);
    if (sidebar_w) {
        RECT s = {0, 0, S(sidebar_w), c.bottom};
        FillRect(dc, &s, br_side);
        RECT line = {s.right - 1, 0, s.right, c.bottom};
        HBRUSH lb = CreateSolidBrush(g_c.card_line);
        FillRect(dc, &line, lb);
        DeleteObject(lb);
    }
    for (int i = 0; i < g_ncards; i++)
        if (g_cards[i].page == page) ui_round(dc, g_cards[i].r, 8, g_c.card, g_c.card_line);
    for (int i = 0; i < g_ninputs; i++) {
        HWND e = g_inputs[i];
        if (!IsWindowVisible(e)) continue;
        LONG a = (LONG)(INT_PTR)GetPropW(e, L"ui_frame"), b = (LONG)(INT_PTR)GetPropW(e, L"ui_frame2");
        RECT fr = {S(LOWORD(a)), S(HIWORD(a)), S(LOWORD(a) + LOWORD(b)), S(HIWORD(a) + HIWORD(b))};
        int focus = GetFocus() == e;
        ui_round(dc, fr, 4, g_c.input, focus ? g_c.accent : g_c.input_line);
        if (focus) { RECT u = {fr.left + S(2), fr.bottom - S(2), fr.right - S(2), fr.bottom}; ui_round(dc, u, 1, g_c.accent, CLR_NONE); }
    }
}
/* an input got or lost the focus: its frame again */
void ui_input_focus(HWND e) {
    LONG a = (LONG)(INT_PTR)GetPropW(e, L"ui_frame"), b = (LONG)(INT_PTR)GetPropW(e, L"ui_frame2");
    if (!a && !b) return;
    RECT fr = {S(LOWORD(a)), S(HIWORD(a)), S(LOWORD(a) + LOWORD(b)), S(HIWORD(a) + HIWORD(b))};
    InvalidateRect(GetParent(e), &fr, FALSE);
}

/* Windows' app mode changed: new colours everywhere */
void ui_theme_changed(HWND top) {
    ui_theme_load();
    ui_window_frame(top);
    for (int i = 0; i < g_ninputs; i++) if (GetWindowLongW(g_inputs[i], GWL_STYLE) & ES_MULTILINE) themed(g_inputs[i], L"DarkMode_Explorer");
    for (HWND c = GetWindow(top, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (GetPropW(c, L"ui_combo")) { themed(c, L"DarkMode_CFD"); SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)-1, S(24)); }
    RedrawWindow(top, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}
