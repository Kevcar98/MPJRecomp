/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] 2026-12-04: the keyboard's bindings of controllers.ini [keyboard], one table for the three that use them:
 * nnpad_sdl.c (reads and writes the file), the F1 menu's Keyboard page (pcmenu.c, through nnpad_sdl.c's exports) and the
 * game launcher's Keyboard tab (builder/launcher_settings.c, writes the file before the game starts). Key names: a letter
 * or digit, LEFT UP RIGHT DOWN ENTER BACKSPACE SPACE TAB ESC SHIFT CTRL ALT LSHIFT RSHIFT LCTRL RCTRL LALT RALT F1..F12,
 * NUM0..NUM9, MOUSE1..MOUSE5, or 0x<virtual key code>. A binding holds up to two keys: vk | vk2 << 8. */
#ifndef MPJ_KB_NAMES_H
#define MPJ_KB_NAMES_H
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KB_BINDS 30
#define KB_MOTION 25                         /* [mpj] 2026-12-04: 25..29 the emulated Joy-Con's own keys (tilt left, up, right,
                                                down, swing): a group of their own (kb_assign), not Switch buttons */
/* the [keyboard] keys: 0..15 the Switch buttons, 16..19 the left stick, 20..23 the right stick, 24 walk, 25..29 motion */
static const char *const kb_bind_key[KB_BINDS] = {"A", "B", "X", "Y", "STICK_L", "STICK_R", "L", "R", "ZL", "ZR", "PLUS", "MINUS",
    "LEFT", "UP", "RIGHT", "DOWN", "LSTICK_LEFT", "LSTICK_UP", "LSTICK_RIGHT", "LSTICK_DOWN", "RSTICK_LEFT", "RSTICK_UP", "RSTICK_RIGHT", "RSTICK_DOWN", "WALK",
    "MOTION_LEFT", "MOTION_UP", "MOTION_RIGHT", "MOTION_DOWN", "MOTION_SWING"};
static const char *const kb_bind_label[KB_BINDS] = {"A", "B", "X", "Y", "Left stick press", "Right stick press", "L", "R", "ZL", "ZR", "Plus", "Minus",
    "D-pad left", "D-pad up", "D-pad right", "D-pad down", "Move left", "Move up", "Move right", "Move down",
    "Right stick left", "Right stick up", "Right stick right", "Right stick down", "Walk (slow move)",
    "Tilt left", "Tilt forward", "Tilt right", "Tilt back", "Swing"};
#define KB2(a, b) ((a) | (b) << 8)
/* the defaults: A = right mouse or Enter, B = Space or Backspace, X = left mouse, Y = E, ZL = Q or mouse 4, L = R, ZR = left
 * Shift, R = F, right stick press = middle mouse or V, left stick press = C, D-pad = the arrows or 1 2 3 T, Minus = Tab,
 * Plus = Esc, left stick = W A S D (walk: left Ctrl), right stick = I J K L (and the mouse) */
static const int kb_bind_default[KB_BINDS] = {KB2(VK_RBUTTON, VK_RETURN), KB2(VK_SPACE, VK_BACK), VK_LBUTTON, 'E', 'C', KB2(VK_MBUTTON, 'V'),
    'R', 'F', KB2('Q', VK_XBUTTON1), VK_LSHIFT, VK_ESCAPE, VK_TAB, KB2(VK_LEFT, '1'), KB2(VK_UP, '2'), KB2(VK_RIGHT, '3'), KB2(VK_DOWN, 'T'),
    'A', 'W', 'D', 'S', 'J', 'I', 'L', 'K', VK_LCONTROL,
    'J', 'I', 'L', 'K', KB2(VK_MBUTTON, 'V')};      /* motion: as the right stick's keys and its press were (they may share keys) */

/* one key name -> virtual key; 0 = none or unknown */
static inline int kb_parse_vk1(const char *t) {
    char b[24];
    snprintf(b, sizeof b, "%s", t);
    while (b[0] == ' ' || b[0] == '\t') memmove(b, b + 1, strlen(b));
    for (char *p = b + strlen(b); p > b && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\r' || p[-1] == '\n'); ) *--p = 0;
    if (!b[0] || !_stricmp(b, "none")) return 0;
    if (b[1] == 0) { char ch = b[0]; if (ch >= 'a' && ch <= 'z') ch -= 32; return ch; }
    if (!_stricmp(b, "LEFT")) return VK_LEFT; if (!_stricmp(b, "UP")) return VK_UP;
    if (!_stricmp(b, "RIGHT")) return VK_RIGHT; if (!_stricmp(b, "DOWN")) return VK_DOWN;
    if (!_stricmp(b, "ENTER") || !_stricmp(b, "RETURN")) return VK_RETURN; if (!_stricmp(b, "BACKSPACE")) return VK_BACK;
    if (!_stricmp(b, "SPACE")) return VK_SPACE; if (!_stricmp(b, "TAB")) return VK_TAB; if (!_stricmp(b, "ESC") || !_stricmp(b, "ESCAPE")) return VK_ESCAPE;
    if (!_stricmp(b, "SHIFT")) return VK_SHIFT; if (!_stricmp(b, "CTRL")) return VK_CONTROL; if (!_stricmp(b, "ALT")) return VK_MENU;
    if (!_strnicmp(b, "MOUSE", 5) && b[5] >= '1' && b[5] <= '5' && !b[6]) { static const int mb[5] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2}; return mb[b[5] - '1']; }
    if (!_stricmp(b, "LSHIFT")) return VK_LSHIFT; if (!_stricmp(b, "RSHIFT")) return VK_RSHIFT;
    if (!_stricmp(b, "LCTRL")) return VK_LCONTROL; if (!_stricmp(b, "RCTRL")) return VK_RCONTROL;
    if (!_stricmp(b, "LALT")) return VK_LMENU; if (!_stricmp(b, "RALT")) return VK_RMENU;
    if ((b[0] == 'F' || b[0] == 'f') && atoi(b + 1) >= 1 && atoi(b + 1) <= 12) return VK_F1 + atoi(b + 1) - 1;
    if (!_strnicmp(b, "NUM", 3) && b[3] >= '0' && b[3] <= '9') return VK_NUMPAD0 + b[3] - '0';
    if (b[0] == '0' && (b[1] == 'x' || b[1] == 'X')) return (int)strtol(b, NULL, 16) & 0xff;
    return 0;
}
static inline int kb_parse_vk(const char *t) {            /* one key, or two separated by a comma ("E, MOUSE3") */
    char b[48];
    snprintf(b, sizeof b, "%s", t);
    char *c = strchr(b, ',');
    if (!c) return kb_parse_vk1(b);
    *c = 0;
    return kb_parse_vk1(b) | kb_parse_vk1(c + 1) << 8;
}
/* one virtual key -> its name: pretty 0 = the file's spelling (MOUSE2, LSHIFT, 0x2E), 1 = for people (Right mouse, Left Shift, Delete) */
static inline void kb_vk_name(int vk, int pretty, char *o, size_t n) {
    static const struct { int vk; const char *file, *nice; } t[] = {
        {VK_LEFT, "LEFT", "Left arrow"}, {VK_UP, "UP", "Up arrow"}, {VK_RIGHT, "RIGHT", "Right arrow"}, {VK_DOWN, "DOWN", "Down arrow"},
        {VK_RETURN, "ENTER", "Enter"}, {VK_BACK, "BACKSPACE", "Backspace"}, {VK_SPACE, "SPACE", "Space"}, {VK_TAB, "TAB", "Tab"},
        {VK_ESCAPE, "ESC", "Esc"}, {VK_SHIFT, "SHIFT", "Shift"}, {VK_CONTROL, "CTRL", "Ctrl"}, {VK_MENU, "ALT", "Alt"},
        {VK_LBUTTON, "MOUSE1", "Left mouse"}, {VK_RBUTTON, "MOUSE2", "Right mouse"}, {VK_MBUTTON, "MOUSE3", "Middle mouse"},
        {VK_XBUTTON1, "MOUSE4", "Mouse back"}, {VK_XBUTTON2, "MOUSE5", "Mouse forward"},
        {VK_LSHIFT, "LSHIFT", "Left Shift"}, {VK_RSHIFT, "RSHIFT", "Right Shift"}, {VK_LCONTROL, "LCTRL", "Left Ctrl"},
        {VK_RCONTROL, "RCTRL", "Right Ctrl"}, {VK_LMENU, "LALT", "Left Alt"}, {VK_RMENU, "RALT", "Right Alt"}};
    static const struct { int vk; const char *nice; } extra[] = {
        {VK_DELETE, "Delete"}, {VK_INSERT, "Insert"}, {VK_HOME, "Home"}, {VK_END, "End"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"},
        {VK_CAPITAL, "Caps Lock"}, {VK_OEM_COMMA, ","}, {VK_OEM_PERIOD, "."}, {VK_OEM_MINUS, "-"}, {VK_OEM_PLUS, "="}, {VK_OEM_1, ";"},
        {VK_OEM_2, "/"}, {VK_OEM_3, "`"}, {VK_OEM_4, "["}, {VK_OEM_5, "\\"}, {VK_OEM_6, "]"}, {VK_OEM_7, "'"}};
    vk &= 0xff;
    if (!vk) { snprintf(o, n, pretty ? "None" : "none"); return; }
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (t[i].vk == vk) { snprintf(o, n, "%s", pretty ? t[i].nice : t[i].file); return; }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { snprintf(o, n, "%c", vk); return; }
    if (vk >= VK_F1 && vk <= VK_F12) { snprintf(o, n, "F%d", vk - VK_F1 + 1); return; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { snprintf(o, n, pretty ? "Num %d" : "NUM%d", vk - VK_NUMPAD0); return; }
    if (pretty) for (size_t i = 0; i < sizeof extra / sizeof extra[0]; i++) if (extra[i].vk == vk) { snprintf(o, n, "%s", extra[i].nice); return; }
    snprintf(o, n, pretty ? "Key 0x%02X" : "0x%02X", vk);
}
/* a binding (vk | vk2 << 8) -> "MOUSE2, ENTER" (pretty: "Right mouse / Enter") */
static inline void kb_bind_text(int v, int pretty, char *o, size_t n) {
    char a[32], b[32];
    kb_vk_name(v & 0xff, pretty, a, sizeof a);
    if (!(v >> 8 & 0xff)) { snprintf(o, n, "%s", a); return; }
    kb_vk_name(v >> 8 & 0xff, pretty, b, sizeof b);
    if (!(v & 0xff)) { snprintf(o, n, "%s", b); return; }
    snprintf(o, n, pretty ? "%s / %s" : "%s, %s", a, b);
}
/* the key being pressed now, for "press the new key" (both the F1 menu and the launcher): the left / right Shift, Ctrl,
 * Alt rather than the generic ones; down(vk) says whether a key is down. 0 = none. */
static inline int kb_pressed(int (*down)(int vk)) {
    static const int lr[6] = {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU};
    for (int k = 0; k < 6; k++) if (down(lr[k])) return lr[k];
    for (int vk = 1; vk < 0xFF; vk++) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_CANCEL || (vk >= VK_LSHIFT && vk <= VK_RMENU)) continue;
        if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS || vk == VK_F1 || vk == VK_SNAPSHOT || vk == VK_NUMLOCK || vk == VK_PACKET) continue;
        if (down(vk)) return vk;
    }
    return 0;
}
/* a new key for binding idx of b[]: a binding that had that key gets this one's old first key in its place (as the pad's
 * buttons change places), so no key does two things; this binding gets the new key alone. vk 0: unbound. [mpj] Only
 * within its group: the motion keys (KB_MOTION on) may share keys with the others. */
static inline void kb_assign(int *b, int idx, int vk) {
    int old = b[idx] & 0xff ? b[idx] & 0xff : b[idx] >> 8 & 0xff;
    for (int j = 0; j < KB_BINDS && vk; j++) {
        if (j == idx || (j >= KB_MOTION) != (idx >= KB_MOTION)) continue;
        int lo = b[j] & 0xff, hi = b[j] >> 8 & 0xff;
        if (lo == vk) lo = old == hi ? 0 : old;
        if (hi == vk) hi = old == lo ? 0 : old;
        if (!lo && hi) { lo = hi; hi = 0; }
        b[j] = lo | hi << 8;
    }
    b[idx] = vk;
}
#endif
