/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::swkbd::ShowKeyboard (the console's software keyboard, a library applet): a Windows text box instead.
 * The SDK would start the swkbd applet through nn::applet / nn::am, which is not set up here (the game crashed in
 * nn::applet::StartLibraryAppletImmediately, NOTES 2026-11-24). The text box shows the header / sub text the game
 * set, starts with its initial text, keeps to its length limits and answers as the applet would:
 * Result 0 and the text in the caller's String (UTF-8 or UTF-16, as the config asks), or 0x29f when cancelled.
 *
 * Layout used (the applet's KeyboardConfig, as Ryujinx's SoftwareKeyboardConfig; checked against the lifted
 * nn::swkbd::MakePreset / SetHeaderText / SetInitialTextUtf8):
 *   ShowKeyboardArg: KeyboardConfig (0x518 bytes), then void *workBuf (+0x518), size_t workBufSize (+0x520)
 *   KeyboardConfig: +0x24 header text (UTF-16, 65), +0xA6 sub text (129), +0x1A8 guide text (257),
 *                   +0x3AC max length, +0x3B0 min length, +0x3B4 password mode, +0x3BD UTF-8 output,
 *                   +0x3C0 / +0x3C4 initial text offset in workBuf / length (UTF-16 units)
 *   String: {void *ptr; size_t bufSize}
 * MPJ_SWKBD=<text>: no text box, answer <text> at once (scripted runs); MPJ_SWKBD=- answers "cancelled". */
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "mpjrt.h"
#include "hle.h"

#define SWKBD_CANCELED 0x29fu

typedef struct {
    WCHAR header[66], sub[130], guide[258];
    WCHAR text[1024];
    int max_len, min_len, password;
} Box;

static void copy16(WCHAR *dst, size_t n, const uint8_t *src) {     /* NUL-terminated UTF-16 from guest memory */
    size_t i = 0;
    for (; i + 1 < n; i++) { uint16_t ch; memcpy(&ch, src + i * 2, 2); if (!ch) break; dst[i] = ch; }
    dst[i] = 0;
}

/* ---------------------------------------------------------------- the text box (in-memory dialog template) */
enum { ID_HEADER = 100, ID_SUB, ID_EDIT, ID_COUNT };

static WORD *align4(WORD *p) { return (WORD *)(((uintptr_t)p + 3) & ~(uintptr_t)3); }
static WORD *put_str(WORD *p, const WCHAR *s) { size_t n = wcslen(s) + 1; memcpy(p, s, n * 2); return p + n; }
static WORD *put_item(WORD *p, DWORD style, short x, short y, short cx, short cy, WORD id, WORD cls, const WCHAR *text) {
    p = align4(p);
    DLGITEMTEMPLATE *it = (DLGITEMTEMPLATE *)p;
    it->style = style | WS_CHILD | WS_VISIBLE; it->dwExtendedStyle = 0;
    it->x = x; it->y = y; it->cx = cx; it->cy = cy; it->id = id;
    p = (WORD *)(it + 1);
    *p++ = 0xFFFF; *p++ = cls;                     /* predefined class: 0x80 button, 0x81 edit, 0x82 static */
    p = put_str(p, text);
    *p++ = 0;                                      /* no creation data */
    return p;
}

static void update_ok(HWND d, const Box *b) {
    int n = GetWindowTextLengthW(GetDlgItem(d, ID_EDIT));
    EnableWindow(GetDlgItem(d, IDOK), n >= b->min_len);
    WCHAR s[48];
    wsprintfW(s, L"%d / %d", n, b->max_len);
    SetDlgItemTextW(d, ID_COUNT, s);
}

static INT_PTR CALLBACK box_proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    Box *b = (Box *)GetWindowLongPtrW(d, DWLP_USER);
    switch (m) {
    case WM_INITDIALOG: {
        b = (Box *)l;
        SetWindowLongPtrW(d, DWLP_USER, (LONG_PTR)b);
        HWND e = GetDlgItem(d, ID_EDIT);
        SendMessageW(e, EM_LIMITTEXT, (WPARAM)b->max_len, 0);
        SetWindowTextW(e, b->text);
        SendMessageW(e, EM_SETSEL, 0, -1);
        update_ok(d, b);
        SetForegroundWindow(d);
        SetFocus(e);
        return FALSE;                              /* focus set by hand */
    }
    case WM_COMMAND:
        if (LOWORD(w) == ID_EDIT && HIWORD(w) == EN_CHANGE) { update_ok(d, b); return TRUE; }
        if (LOWORD(w) == IDOK) {
            GetDlgItemTextW(d, ID_EDIT, b->text, (int)(sizeof b->text / sizeof b->text[0]));
            if ((int)wcslen(b->text) < b->min_len) return TRUE;
            EndDialog(d, IDOK); return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static BOOL CALLBACK find_game_window(HWND h, LPARAM l) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) { *(HWND *)l = h; return FALSE; }
    return TRUE;
}

static int show_box(Box *b) {                       /* 1 = OK (b->text holds the text), 0 = cancelled */
    static WORD tpl[2048];
    memset(tpl, 0, sizeof tpl);
    WORD *p = tpl;
    DLGTEMPLATE *dt = (DLGTEMPLATE *)p;
    dt->style = DS_MODALFRAME | DS_CENTER | DS_SETFOREGROUND | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dt->dwExtendedStyle = WS_EX_TOPMOST;
    dt->cdit = 6; dt->x = 0; dt->y = 0; dt->cx = 260; dt->cy = 92;
    p = (WORD *)(dt + 1);
    *p++ = 0; *p++ = 0;                             /* no menu, default class */
    p = put_str(p, L"Keyboard");
    *p++ = 10;                                      /* point size */
    p = put_str(p, L"Segoe UI");
    const WCHAR *head = b->header[0] ? b->header : b->guide[0] ? b->guide : L"Enter text";
    p = put_item(p, SS_LEFT | SS_NOPREFIX, 8, 6, 244, 12, ID_HEADER, 0x82, head);
    p = put_item(p, SS_LEFT | SS_NOPREFIX, 8, 20, 244, 10, ID_SUB, 0x82, b->sub);
    p = put_item(p, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP | (b->password ? ES_PASSWORD : 0), 8, 34, 244, 14, ID_EDIT, 0x81, L"");
    p = put_item(p, SS_LEFT, 8, 54, 100, 10, ID_COUNT, 0x82, L"");
    p = put_item(p, BS_DEFPUSHBUTTON | WS_TABSTOP, 148, 70, 50, 15, IDOK, 0x80, L"OK");
    p = put_item(p, BS_PUSHBUTTON | WS_TABSTOP, 202, 70, 50, 15, IDCANCEL, 0x80, L"Cancel");
    HWND owner = NULL;
    EnumWindows(find_game_window, (LPARAM)&owner);
    INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(NULL), dt, owner, box_proc, (LPARAM)b);
    if (r == -1) mpj_log_to("hle.log", "nn::swkbd: the text box could not open (error %lu): answered as cancelled", GetLastError());
    return r == IDOK;
}

/* ---------------------------------------------------------------- nn::swkbd::ShowKeyboard(String *, const ShowKeyboardArg &[, Trigger]) -> Result */
static void swkbd_show(Ctx *c) {
    uint8_t *str = (uint8_t *)(uintptr_t)c->x[0];
    const uint8_t *arg = (const uint8_t *)(uintptr_t)c->x[1];
    static Box b;                                   /* one keyboard at a time, as on the console */
    memset(&b, 0, sizeof b);
    copy16(b.header, 66, arg + 0x24);
    copy16(b.sub, 130, arg + 0xA6);
    copy16(b.guide, 258, arg + 0x1A8);
    int32_t mx, mn, pw, ioff, ilen;
    memcpy(&mx, arg + 0x3AC, 4); memcpy(&mn, arg + 0x3B0, 4); memcpy(&pw, arg + 0x3B4, 4);
    memcpy(&ioff, arg + 0x3C0, 4); memcpy(&ilen, arg + 0x3C4, 4);
    int utf8 = arg[0x3BD] != 0;
    uint64_t work; memcpy(&work, arg + 0x518, 8);
    b.max_len = mx > 0 && mx < 1000 ? mx : 500;
    b.min_len = mn > 0 && mn <= b.max_len ? mn : 0;
    b.password = pw != 0;
    if (work && ilen > 0 && ioff >= 0) {
        int n = ilen < 1000 ? ilen : 1000;
        for (int i = 0; i < n; i++) { uint16_t ch; memcpy(&ch, (const uint8_t *)(uintptr_t)work + ioff + i * 2, 2); b.text[i] = ch; }
        b.text[n] = 0;
    }
    char h8[200];
    WideCharToMultiByte(CP_UTF8, 0, b.header[0] ? b.header : b.guide, -1, h8, sizeof h8, NULL, NULL);
    mpj_log_to("hle.log", "nn::swkbd::ShowKeyboard: \"%s\", length %d..%d, %s output, initial text %d units", h8, b.min_len, b.max_len, utf8 ? "UTF-8" : "UTF-16", ilen);

    int ok;
    const char *auto_text = getenv("MPJ_SWKBD");
    if (auto_text) {
        ok = strcmp(auto_text, "-") != 0;
        if (ok) MultiByteToWideChar(CP_UTF8, 0, auto_text, -1, b.text, (int)(sizeof b.text / sizeof b.text[0]));
    } else {
        mpj_core_release();                         /* the guest waits for the applet; other threads run meanwhile */
        ok = show_box(&b);
        mpj_core_acquire();
    }
    if ((int)wcslen(b.text) > b.max_len) b.text[b.max_len] = 0;

    uint64_t ptr, size;
    memcpy(&ptr, str, 8); memcpy(&size, str + 8, 8);
    if (!ok || !ptr || !size) {
        mpj_log_to("hle.log", "nn::swkbd::ShowKeyboard: cancelled");
        c->x[0] = SWKBD_CANCELED;
        return;
    }
    uint8_t *out = (uint8_t *)(uintptr_t)ptr;
    if (utf8) {
        int n = WideCharToMultiByte(CP_UTF8, 0, b.text, -1, (char *)out, (int)(size > 0x7FFFFFFF ? 0x7FFFFFFF : size), NULL, NULL);
        if (n <= 0) out[0] = 0;
        out[size - 1] = 0;
    } else {
        size_t cap = size / 2, n = wcslen(b.text);
        if (n >= cap) n = cap - 1;
        memcpy(out, b.text, n * 2);
        memset(out + n * 2, 0, 2);
    }
    WideCharToMultiByte(CP_UTF8, 0, b.text, -1, h8, sizeof h8, NULL, NULL);
    mpj_log_to("hle.log", "nn::swkbd::ShowKeyboard: answered \"%s\"", h8);
    c->x[0] = 0;
}

const HleEntry hle_swkbd_table[] = {
    {"_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", swkbd_show},
    {"_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgENS0_7TriggerE", swkbd_show},
    {NULL, NULL}
};
