/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::hid and nn::irsensor for the game at the API level (NOTES > M8 design, option A). Devices come from Witch Time's
 * SDL3 layer (wt/nnpad_sdl.c, unchanged: every pad SDL sees, controllers.ini, hot-plug, rumble) plus the keyboard
 * (bindings from controllers.ini, read while the game window has the focus). Every controller is a Pro Controller
 * (style FullKey) for players 1..8, or the first other style the game supports (pad_style: single Joy-Con in the
 * motion-control minigames); the other styles' states answer from the same pad. The motion sensor is the pad's own,
 * or a virtual Joy-Con's (input/motion.c, M11).
 * Facts followed from Witch Time's nnhid.c (GPL-3.0, read in its sdk): npad state layout (0x28), six-axis state
 * layout (0x60) and the record of a sensor at rest, touch state size (0x290), Pro Controller colours.
 * Handled here: the nn::hid functions main imports that reach the hid service or its shared memory, and the
 * nn::hid::detail vibration functions the SDK's own vibration classes (lifted) end in (system/hle/overrides.txt).
 * Pure user-side code stays lifted (VibrationMixer / Node / Player / Writer / Target, ParseVibrationFile,
 * ControllerSupportArg::SetDefault, irsensor default configs and MakeRect). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "mpjrt.h"
#include "hle.h"
#include "nnpad.h"
#include "motion.h"
const char *mpj_ini(const char *key, const char *fallback);      /* system layer: mpj.ini */

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define A3 (c->x[3])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define P(a) ((void *)(uintptr_t)(a))
static uint32_t g32(uint64_t a) { uint32_t v; memcpy(&v, P(a), 4); return v; }
static void p32(uint64_t a, uint32_t v) { memcpy(P(a), &v, 4); }
static void p64(uint64_t a, uint64_t v) { memcpy(P(a), &v, 8); }

enum { BTN_A, BTN_B, BTN_X, BTN_Y, BTN_STICK_L, BTN_STICK_R, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_PLUS, BTN_MINUS,
       BTN_LEFT, BTN_UP, BTN_RIGHT, BTN_DOWN, BTN_SL_LEFT, BTN_SL_UP, BTN_SL_RIGHT, BTN_SL_DOWN };
#define STYLE_FULLKEY  (1u << 0)
#define STYLE_HANDHELD (1u << 1)
#define STYLE_JOYDUAL  (1u << 2)
#define STYLE_JOYLEFT  (1u << 3)
#define STYLE_JOYRIGHT (1u << 4)
#define STICK_MAX 32767
#define NPAD_HANDHELD 0x20u

/* ---------------------------------------------------------------- devices */
static int g_sdl;                                  /* nnpad_init succeeded */
static volatile LONG64 g_sampling;
static uint32_t g_supported_styles = STYLE_FULLKEY, g_hold_type, g_handheld_mode;
static uint8_t g_assign_single[8];
static uint32_t g_style_ev_w[9];                   /* BindNpadStyleSetUpdateEvent: writable ends, per npad (8 = handheld) */
static int g_last_present[8];
__declspec(dllexport) int mpj_hid_fake;            /* tests (input/tests/hid_test.c): player 1 = this state, nothing else */
__declspec(dllexport) NnPadState mpj_hid_fake_state;

static int idx_of(uint32_t id) { return id < 8 ? (int)id : id == NPAD_HANDHELD ? 8 : -1; }

static int window_focused(void) {
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    GetWindowThreadProcessId(fg, &pid);
    return fg && pid == GetCurrentProcessId();
}
/* a [keyboard] binding down: either of its two keys (vk | vk2 << 8). 2026-12-04: before, the packed value went to
 * GetAsyncKeyState as it was, so a binding with two keys (A = MOUSE2, ENTER) never counted. */
static int kb_down(int v) {
    int a = v & 0xff, b = v >> 8 & 0xff;
    return (a && (GetAsyncKeyState(a) & 0x8000)) || (b && (GetAsyncKeyState(b) & 0x8000));
}

/* Two copies of the game on one PC (MPJ_NET_INSTANCE set, online local route) would both read the same controller:
 * then the pads count only in the copy whose window has the focus, like the keyboard always does (click or Alt+Tab to
 * the copy to control). MPJ_PADS_ALWAYS=1 turns this off, and so does MPJ_PAD_ONLY=<GUID> (each copy its own pad,
 * input/wt/nnpad_sdl.c); a single copy is unchanged. */
static int pads_live(void) {
    static int gate = -1;
    if (gate < 0) gate = getenv("MPJ_NET_INSTANCE") != NULL && getenv("MPJ_PADS_ALWAYS") == NULL && getenv("MPJ_PAD_ONLY") == NULL;
    return !gate || window_focused();
}

static void poll_devices(void) {
    if (g_sdl) nnpad_poll(0);
    for (int i = 0; i < 8; i++) {                   /* hot-plug: signal the bound style-set update events */
        int now = (mpj_hid_fake && i == 0) || (g_sdl && nnpad_present(i)) || (g_sdl && nnpad_keyboard_player() == i);
        if (now != g_last_present[i]) { g_last_present[i] = now; if (g_style_ev_w[i]) mpj_k_signal_event(g_style_ev_w[i]); }
    }
}

static int connected(int i) {
    if (i < 0 || i > 7) return 0;
    if (mpj_hid_fake) return i == 0;
    return g_last_present[i] || i == 0;             /* player 1 always: the keyboard if nothing else */
}

/* Scripted input for automated runs (2026-11-20): MPJ_INPUT_SEQ = comma-separated "start[-end[/every]]:BUTTONS[:hold]", times in
 * seconds since input started, BUTTONS joined by '+' (A B X Y LS RS L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN), hold in seconds
 * (default 0.2). "235-275/3:L+R" = L+R pressed every 3 s from 235 s to 275 s. Player 1, added to what the pad / keyboard give;
 * every press is logged to hid.log. MPJ_INPUT_FRAMES=1: all times are in game frames (queued for the window, counted by the
 * system layer) instead of seconds, default hold 12 frames: the same input then lands on the same game frame in every run.
 * MPJ_INPUT_SEQ=@<file>: the sequence is read from that file (M11 sweep: longer than an environment variable may be).
 * MPJ_INPUT_FILE: live commands, see live_poll. */
typedef struct { double t0, t1, every, hold; uint64_t buttons; double k_seen, since; } SeqItem;   /* k_seen / since: see seq_buttons */
#define SEQ_MAX 4096                                 /* M11 sweep: ~13 items per minigame x 112 */
static SeqItem g_seq[SEQ_MAX];
static int g_nseq = -1;
static LARGE_INTEGER g_seq_start, g_seq_freq;
static int g_seq_frames;                             /* MPJ_INPUT_FRAMES=1: times in game frames */
static uint64_t seq_button(const char *n, size_t len) {
    /* 16..23: the sticks pushed all the way (left stick left / up / right / down, then the right stick's), M11 fake motion tests */
    static const char *const names[24] = {"A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LEFT", "UP", "RIGHT", "DOWN",
                                          "LSL", "LSU", "LSR", "LSD", "RSL", "RSU", "RSR", "RSD"};
    for (int b = 0; b < 24; b++) if (strlen(names[b]) == len && !_strnicmp(names[b], n, len)) return 1ull << b;
    return 0;
}
/* "start[-end[/every]]:BUTTONS[:hold]" items separated by ',' (and white space) -> out[], times + offset; -> count */
static int seq_parse(const char *e, SeqItem *out, int max, double offset, const char *what) {
    int n = 0;
    while (e && *e && n < max) {
        while (*e == ' ' || *e == '\r' || *e == '\n' || *e == '\t') e++;
        if (!*e) break;
        SeqItem it = {0, 0, 0, g_seq_frames ? 12.0 : 0.2, 0, -1, 0};
        char *end;
        it.t0 = strtod(e, &end); it.t1 = it.t0;
        if (*end == '-') { it.t1 = strtod(end + 1, &end); if (*end == '/') it.every = strtod(end + 1, &end); }
        if (*end != ':') break;
        const char *b = end + 1;
        while (*b && *b != ':' && *b != ',') {
            size_t k = strcspn(b, "+:,\r\n");
            it.buttons |= seq_button(b, k);
            b += k; if (*b == '+') b++;
            if (*b == '\r' || *b == '\n') break;
        }
        if (*b == ':') it.hold = strtod(b + 1, (char **)&b);
        it.t0 += offset; it.t1 += offset;
        out[n++] = it;
        mpj_log_to("hid.log", "scripted input (%s): %.1f..%.1f every %.1f: buttons 0x%llx for %.2f (%s)", what, it.t0, it.t1, it.every, (unsigned long long)it.buttons, it.hold, g_seq_frames ? "frames" : "s");
        e = strchr(b, ','); if (e) e++;
    }
    return n;
}
static void seq_load(void) {
    g_nseq = 0;
    QueryPerformanceFrequency(&g_seq_freq); QueryPerformanceCounter(&g_seq_start);
    { const char *f = getenv("MPJ_INPUT_FRAMES"); g_seq_frames = f && atoi(f) != 0; }
    const char *e = getenv("MPJ_INPUT_SEQ");
    static char *from_file;
    if (e && e[0] == '@') {                           /* @<file>: the sequence is in that file */
        FILE *f = fopen(e + 1, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            from_file = calloc(1, (size_t)n + 1);
            if (from_file && fread(from_file, 1, (size_t)n, f) == (size_t)n) e = from_file; else e = NULL;
            fclose(f);
        } else e = NULL;
        mpj_log_to("hid.log", "scripted input: from file %s%s", getenv("MPJ_INPUT_SEQ") + 1, e ? "" : " (cannot read it)");
    }
    g_nseq = seq_parse(e, g_seq, SEQ_MAX, 0, "boot");
}

/* Live scripted input (M11 sweep, 2026-11-28): MPJ_INPUT_FILE=<file> (with MPJ_INPUT_FRAMES=1). A tool writes a command
 * there: first line "<id>", then items as in MPJ_INPUT_SEQ with times in frames from the moment the game reads it
 * ("0:DOWN,30:DOWN,60:A"). A new id replaces the previous command. The game answers in <file>.ack, one line
 * "<id> <done> <game frame>": done = 1 once every press of that command was given to the game. Read at the pad polls of
 * player 1 (every 10th), so a game that does not poll (a load) neither reads nor answers - the tool sees the frame stand. */
#define LIVE_MAX 256
static SeqItem g_live[LIVE_MAX];
static int g_nlive;
static long g_live_id = -1;
static void live_poll(double t) {
    static const char *path = (const char *)-1;
    static unsigned n;
    static char ack[MAX_PATH + 8];
    static int last_done = -1; static double last_ack = -1e9;
    if (path == (const char *)-1) { path = getenv("MPJ_INPUT_FILE"); if (path) snprintf(ack, sizeof ack, "%s.ack", path); }
    if (!path) return;
    static FILETIME seen;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    /* opened only when its time stamp changed: opening it at every 10th poll cost up to 120 ms at times (M11) */
    if (n++ % 10 == 0 && GetFileAttributesExA(path, GetFileExInfoStandard, &fa) &&
        CompareFileTime(&fa.ftLastWriteTime, &seen) != 0) {
        seen = fa.ftLastWriteTime;
        FILE *f = fopen(path, "rb");
        if (f) {
            char buf[16384];
            size_t k = fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
            buf[k] = 0;
            char *body;
            long id = strtol(buf, &body, 10);
            if (body != buf && id != g_live_id) {
                g_live_id = id;
                g_nlive = seq_parse(body, g_live, LIVE_MAX, t, "live");
                mpj_log_to("hid.log", "scripted input: live command %ld, %d items, at frame %.0f", id, g_nlive, t);
                last_done = -1;
            }
        }
    }
    int done = g_live_id >= 0;
    for (int i = 0; i < g_nlive; i++) {
        const SeqItem *it = &g_live[i];
        double last_k = it->every > 0 ? floor((it->t1 - it->t0) / it->every) : 0;
        if (it->k_seen < last_k || t - it->since < it->hold) { done = 0; break; }
    }
    if (done != last_done || t - last_ack >= 30) {
        char tmp[MAX_PATH + 16];
        snprintf(tmp, sizeof tmp, "%s.tmp", ack);
        FILE *f = fopen(tmp, "w");
        if (f) {
            fprintf(f, "%ld %d %.0f\n", g_live_id, done, t);
            fclose(f);
            MoveFileExA(tmp, ack, MOVEFILE_REPLACE_EXISTING);
        }
        last_done = done; last_ack = t;
    }
}

/* A press is held for `hold` from the first poll that sees it, not from its start: the game may not poll the pad for
 * a while (a menu transition, a load), and a press that fell into that gap was lost (M11 sweep, 2026-11-27). */
static uint64_t seq_eval(SeqItem *items, int count, double t) {
    uint64_t b = 0;
    for (int i = 0; i < count; i++) {
        SeqItem *it = &items[i];
        if (t < it->t0) continue;
        double k = it->every > 0 ? floor((t - it->t0) / it->every) : 0;
        if (it->t0 + k * it->every > it->t1) k = it->every > 0 ? floor((it->t1 - it->t0) / it->every) : 0;   /* the last one */
        if (k > it->k_seen) {
            double start = it->t0 + k * it->every;
            if (t - start >= it->hold)                           /* its window had passed: delivered late */
                mpj_log_to("hid.log", "scripted input: press of 0x%llx due at %.0f delivered at %.0f (no poll in between)",
                           (unsigned long long)it->buttons, start, t);
            it->k_seen = k; it->since = t;
        }
        if (it->k_seen >= 0 && t - it->since < it->hold) b |= it->buttons;
    }
    return b;
}
static uint64_t seq_buttons(void) {
    if (g_nseq < 0) seq_load();
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double t = g_seq_frames ? (double)mpj_frame_count() : (double)(now.QuadPart - g_seq_start.QuadPart) / (double)g_seq_freq.QuadPart;
    if (g_seq_frames) {
        LARGE_INTEGER a0, a1, fq; QueryPerformanceCounter(&a0);
        live_poll(t);
        QueryPerformanceCounter(&a1); QueryPerformanceFrequency(&fq);
        double ms = (double)(a1.QuadPart - a0.QuadPart) * 1000.0 / (double)fq.QuadPart;
        if (ms > 3.0) mpj_log_to("hid.log", "scripted input: live command file work took %.1f ms (frame %.0f)", ms, t);   /* M11: is it the sweep's own cost? */
    }
    if (!g_nseq && !g_nlive) return 0;
    uint64_t b = seq_eval(g_seq, g_nseq, t) | seq_eval(g_live, g_nlive, t);
    static uint64_t last;
    if (b != last) { mpj_log_to("hid.log", "scripted input at %.2f %s (game frame %lld): buttons 0x%llx", t, g_seq_frames ? "frames" : "s", (long long)mpj_frame_count(), (unsigned long long)b); last = b; }
    return b;
}

/* the state of player i: pad + keyboard */
static void read_player(int i, uint64_t *buttons, int st[4], int *wired) {
    *buttons = 0; memset(st, 0, 4 * sizeof *st); *wired = 1;
    if (mpj_hid_fake) {
        if (i != 0) return;
        *buttons = mpj_hid_fake_state.buttons;
        st[0] = mpj_hid_fake_state.lx; st[1] = mpj_hid_fake_state.ly; st[2] = mpj_hid_fake_state.rx; st[3] = mpj_hid_fake_state.ry;
        return;
    }
    NnPadState ps;
    if (g_sdl && pads_live() && nnpad_get(i, &ps)) {
        uint64_t pb = ps.buttons;
        unsigned char r[16];
        if ((i < 8 && nnpad_bind_get(1 + i, r)) || nnpad_bind_get(0, r)) {      /* M10 A2/A3: the PC menu's button layout (controllers.ini bind_buttons_pN, else bind_buttons): Switch button b = pad button r[b] */
            uint64_t m = 0;
            for (int b = 0; b < 16; b++) if (r[b] < 16 && (pb >> r[b] & 1)) m |= 1ull << b;
            pb = (pb & ~0xFFFFull) | m;
        }
        *buttons |= pb; st[0] = ps.lx; st[1] = ps.ly; st[2] = ps.rx; st[3] = ps.ry; *wired = ps.wired;
    }
    if (i == 0) {
        uint64_t sq = seq_buttons();
        *buttons |= sq;
        for (int k = 0; k < 2; k++) {                   /* scripted stick directions (LSL.., RSL..) */
            uint64_t d = sq >> (16 + 4 * k) & 0xF;
            if (d) { st[2 * k] = (int)((d >> 2 & 1) - (d & 1)) * STICK_MAX; st[2 * k + 1] = (int)((d >> 1 & 1) - (d >> 3 & 1)) * STICK_MAX; }
        }
    }
    int kbp = g_sdl ? nnpad_keyboard_player() : 0;
    if (i == kbp && window_focused()) {
        for (int b = 0; b < 16; b++) if (kb_down(nnpad_kb_vk(b))) *buttons |= 1ull << b;
        int k[8];
        for (int d = 0; d < 8; d++) k[d] = kb_down(nnpad_kb_vk(16 + d));
        int lx = (k[2] - k[0]) * STICK_MAX, ly = (k[1] - k[3]) * STICK_MAX, rx = (k[6] - k[4]) * STICK_MAX, ry = (k[5] - k[7]) * STICK_MAX;
        if (lx && ly) { lx = lx * 23170 / STICK_MAX; ly = ly * 23170 / STICK_MAX; }   /* a diagonal as long as a straight push */
        if (rx && ry) { rx = rx * 23170 / STICK_MAX; ry = ry * 23170 / STICK_MAX; }
        if (lx || ly) { st[0] = lx; st[1] = ly; }
        if (rx || ry) { st[2] = rx; st[3] = ry; }
    }
}

/* ---------------------------------------------------------------- the PC menu (M10 A1; graphics/wt/pcmenu.c in mpjgfx.dll)
 * It reads player 1 and the keyboard through these (exported, mpjinput.def), and at every pad state the game reads it is
 * asked first (pcmenu_gate): F1 or Plus + Minus opens it; while it is open, and until the buttons that closed it are let go,
 * the game gets an idle pad. */
void nnhid_menu_read(uint64_t *buttons, int *lx, int *ly, int swap_ab) {
    uint64_t b = 0; int st[4] = {0}, wired;
    poll_devices();
    read_player(0, &b, st, &wired);
    if (swap_ab) b = (b & ~3ull) | (b & 1) << 1 | (b >> 1 & 1);
    if (buttons) *buttons = b;
    if (lx) *lx = st[0];
    if (ly) *ly = st[1];
}
int nnhid_menu_key(int vk) { return window_focused() && (GetAsyncKeyState(vk) & 0x8000) != 0; }
uint32_t nnhid_menu_pad_player(int p) {            /* M10 A3: player p's controller only (a button to bind for that player) */
    NnPadState ps;
    if (g_sdl && p >= 0 && p < 8 && nnpad_get(p, &ps)) return (uint32_t)(ps.buttons & 0xFFFF);
    return 0;
}
uint32_t nnhid_menu_pad(void) { return nnhid_menu_pad_player(0); }      /* player 1's controller (the layout for every player) */
static int menu_gate(uint32_t id, uint64_t buttons) {
    static int (*gate)(uint32_t, uint64_t);
    static int looked;
    if (!looked) { HMODULE g = GetModuleHandleA("mpjgfx.dll"); gate = g ? (int (*)(uint32_t, uint64_t))(void *)GetProcAddress(g, "mpj_pcmenu_gate") : NULL; looked = 1;
                  mpj_log_to("hid.log", "PC menu: %s (first pad read at %.1f s)", gate ? "F1 or Plus + Minus opens it" : "not found in mpjgfx.dll", mpj_uptime()); }
    return gate ? gate(id, buttons) : 0;
}

/* NpadState (every style): +0 sampling number, +8 buttons, +0x10 lx, ly, rx, ry, +0x20 attributes (bit 0 connected,
 * bit 1 wired) */
static uint32_t pad_style(void);
/* ---------------------------------------------------------------- M11 fake motion (input/motion.c)
 * Player i's virtual Joy-Con is used when mpj.ini motion = fake, or = auto (the default) and the pad has no motion
 * sensor (the keyboard, most Xbox pads). Its tilt comes from one stick (mpj.ini motion_tilt = right_stick, the default,
 * or left_stick) and its swing from one button (motion_swing, a Switch button name, default RS: the right stick's
 * press). The PC menu's Motion controls row sets motion at once. */
static int motion_fake_on(int i) {
    int m = motion_mode();
    if (m == MOTION_FAKE) return 1;
    if (m == MOTION_REAL) return 0;
    NnPadState ps;
    return !(g_sdl && i >= 0 && i < 8 && nnpad_get(i, &ps) && ps.has_motion);
}
/* [mpj] 2026-12-04: the virtual Joy-Con's own bindings (the PC menu's Button bindings, Motion). Tilt: the keyboard's
 * motion keys while one is held (controllers.ini [keyboard] MOTION_LEFT/UP/RIGHT/DOWN), else the Tilt with stick (mpj.ini
 * motion_tilt, set at once through mpjinput_motion_scale_set -> hid_motion_key_set). Swing: the keyboard's MOTION_SWING or
 * the controller's swing button ([general] motion_swing_pad, a button as the pad reports it, before the button layout);
 * a scripted run (WT_SEQ, MPJ_HID fake): its RS, as before. These replaced mpj.ini motion_swing (a Switch button). */
static volatile LONG g_tilt_left = -1;
static int motion_tilt_left(void) {                 /* 1: the left stick tilts */
    if (g_tilt_left < 0) InterlockedExchange(&g_tilt_left, !_stricmp(mpj_ini("motion_tilt", "right_stick"), "left_stick"));
    return g_tilt_left;
}
int hid_motion_key_set(const char *key, const char *val) {
    if (!strcmp(key, "motion_tilt")) { InterlockedExchange(&g_tilt_left, !_stricmp(val, "left_stick")); return 1; }
    return 0;
}
static int motion_kb(int i) { return g_sdl && i == nnpad_keyboard_player() && window_focused(); }
/* player i's tilt (-1..1, right and forward) and swing, from what read_player gave (b, st) */
static void motion_input(int i, uint64_t b, const int st[4], float *tx, float *ty, int *swing) {
    int k = motion_tilt_left() ? 0 : 2;
    *tx = st[k] / (float)STICK_MAX; *ty = st[k + 1] / (float)STICK_MAX;
    *swing = (mpj_hid_fake || g_nseq > 0) && (b >> BTN_STICK_R & 1);
    if (mpj_hid_fake) return;
    NnPadState ps;
    int pb = g_sdl ? nnpad_motion_swing_pad() : -1;
    if (pb >= 0 && pads_live() && nnpad_get(i, &ps) && (ps.buttons >> pb & 1)) *swing = 1;
    if (!motion_kb(i)) return;
    int d[4];
    for (int j = 0; j < 4; j++) d[j] = kb_down(nnpad_kb_vk(KB_MOTION + j));
    if (d[0] || d[1] || d[2] || d[3]) {
        float x = (float)(d[2] - d[0]), y = (float)(d[1] - d[3]);
        if (x && y) { x *= 0.70710678f; y *= 0.70710678f; }      /* a diagonal as long as a straight push */
        *tx = x; *ty = y;
    }
    if (kb_down(nnpad_kb_vk(KB_MOTION + 4))) *swing = 1;
}
/* the Switch buttons the swing presses too (a single right Joy-Con with the virtual one on: kept from the game, as the
 * old swing button was): the controller's swing button as the layout makes it, the keys that share the swing key */
static uint64_t motion_swing_switch(int i) {
    uint64_t m = 0;
    int pb = g_sdl ? nnpad_motion_swing_pad() : -1;
    if (mpj_hid_fake || g_nseq > 0) m |= 1ull << BTN_STICK_R;
    if (pb >= 0) {
        unsigned char r[16];
        if ((i < 8 && nnpad_bind_get(1 + i, r)) || nnpad_bind_get(0, r)) { for (int b = 0; b < 16; b++) if (r[b] == pb) m |= 1ull << b; }
        else m |= 1ull << pb;
    }
    if (motion_kb(i)) {
        int s = nnpad_kb_vk(KB_MOTION + 4), s1 = s & 0xff, s2 = s >> 8 & 0xff;
        for (int b = 0; b < 16; b++) {
            int v = nnpad_kb_vk(b), v1 = v & 0xff, v2 = v >> 8 & 0xff;
            if ((v1 && (v1 == s1 || v1 == s2)) || (v2 && (v2 == s1 || v2 == s2))) m |= 1ull << b;
        }
    }
    return m;
}
static void fill_state(uint64_t out, uint32_t id) {
    memset(P(out), 0, 0x28);
    p64(out, (uint64_t)InterlockedIncrement64(&g_sampling));
    int i = idx_of(id);
    if (i == 8) i = 0;                              /* handheld: player 1's pad */
    if (!connected(i)) return;
    poll_devices();
    uint64_t b; int st[4], wired;
    read_player(i, &b, st, &wired);
    if (!mpj_hid_fake && menu_gate(id == NPAD_HANDHELD ? 0 : id, b)) { b = 0; memset(st, 0, sizeof st); }      /* the PC menu has the pads */
    if (pad_style() == STYLE_JOYRIGHT) {
        /* a single right Joy-Con has one stick, reported as the right stick, and no D-pad: the game reads only that
         * stick there (the motion-control minigames' menus), so the left stick, or else the D-pad, drives it. With the
         * virtual Joy-Con on, the tilt stick and the swing button only move it (motion_fake_on), never the stick. */
        int fake = motion_fake_on(i), tl = motion_tilt_left();
        if (fake || (!st[2] && !st[3])) {
            int sx = fake && !tl ? st[0] : fake ? st[2] : st[0], sy = fake && !tl ? st[1] : fake ? st[3] : st[1];
            st[2] = sx; st[3] = sy;
            if (!st[2] && !st[3]) {
                st[2] = (b >> BTN_RIGHT & 1) ? STICK_MAX : (b >> BTN_LEFT & 1) ? -STICK_MAX : 0;
                st[3] = (b >> BTN_UP & 1) ? STICK_MAX : (b >> BTN_DOWN & 1) ? -STICK_MAX : 0;
            }
        }
        if (fake) b &= ~motion_swing_switch(i);
        if (g_hold_type == 1) {
            /* held sideways (hold type horizontal, rail up): the Joy-Con is turned a quarter clockwise, so the player's
             * down is the stick's +x and right its +y (UNVERIFIED on a console; Tilt-a-Golf's pause menu did not move
             * without it) */
            int ux = st[2], uy = st[3];
            st[2] = -uy; st[3] = ux;
            /* the face buttons turn with it: the player's right (A) is the Joy-Con's X, bottom (B) its A, top (X) its
             * Y, left (Y) its B */
            uint64_t f = b & 0xF;
            b = (b & ~0xFull) | (f >> 0 & 1) << 2 | (f >> 1 & 1) << 0 | (f >> 2 & 1) << 3 | (f >> 3 & 1) << 1;
        }
    }
    if (st[0] < -STICK_MAX / 2) b |= 1ull << BTN_SL_LEFT;
    if (st[0] > STICK_MAX / 2) b |= 1ull << BTN_SL_RIGHT;
    if (st[1] > STICK_MAX / 2) b |= 1ull << BTN_SL_UP;
    if (st[1] < -STICK_MAX / 2) b |= 1ull << BTN_SL_DOWN;
    if (st[2] < -STICK_MAX / 2) b |= 1ull << (BTN_SL_LEFT + 4);
    if (st[3] > STICK_MAX / 2) b |= 1ull << (BTN_SL_UP + 4);
    if (st[2] > STICK_MAX / 2) b |= 1ull << (BTN_SL_RIGHT + 4);
    if (st[3] < -STICK_MAX / 2) b |= 1ull << (BTN_SL_DOWN + 4);
    {   /* MPJ_PADLOG=1: what each player's pad gives the game, at each change of the buttons (stick directions included): 400 lines at most (hid.log) */
        static uint64_t last[9]; static volatile LONG lines; static int on = -1;
        if (on < 0) on = getenv("MPJ_PADLOG") != NULL;
        if (on && i >= 0 && i < 9 && b != last[i] && lines < 400) {
            last[i] = b; InterlockedIncrement(&lines);
            mpj_log_to("hid.log", "pad of npad id 0x%x at %.2f s: buttons 0x%llx, sticks L %d %d R %d %d", id, mpj_uptime(), (unsigned long long)b, st[0], st[1], st[2], st[3]);
        }
    }
    p64(out + 8, b);
    for (int k = 0; k < 4; k++) p32(out + 0x10 + 4 * k, (uint32_t)st[k]);
    {   /* NpadAttribute: bit 0 connected, 1 wired, 2 / 3 left Joy-Con connected / wired, 4 / 5 right Joy-Con connected /
         * wired. A single Joy-Con style needs its side's bits: without them Tilt-a-Golf showed the "Joy-Con" icon on the
         * player's course and never gave them a ball (M11) */
        uint32_t s = pad_style(), a = 1u | (wired ? 2u : 0u);
        if (s & (STYLE_JOYLEFT | STYLE_JOYDUAL | STYLE_HANDHELD)) a |= 4u | (wired ? 8u : 0u);
        if (s & (STYLE_JOYRIGHT | STYLE_JOYDUAL | STYLE_HANDHELD)) a |= 16u | (wired ? 32u : 0u);
        p32(out + 0x20, a);
    }
}

static void setup(void) {
    static volatile LONG done;
    if (InterlockedExchange(&done, 1)) return;
    if (!mpj_hid_fake) g_sdl = nnpad_init();
    mpj_log("hid: %s", g_sdl ? "SDL3 pads + keyboard (controllers.ini)" : mpj_hid_fake ? "test pad" : "SDL3 could not start: keyboard only");
    poll_devices();
}

/* ---------------------------------------------------------------- npad */
static void h_InitializeNpad(Ctx *c) { (void)c; setup(); }
static void h_SetSupportedNpadStyleSet(Ctx *c) {
    if (g_supported_styles == (uint32_t)A0) return;
    uint32_t before = pad_style();
    g_supported_styles = (uint32_t)A0;
    uint32_t now = pad_style();
    mpj_log_to("hid.log", "game: supported styles 0x%x (pads now report style 0x%x)", (unsigned)A0, (unsigned)now);
    if (now != before)                              /* the pads "change": signal the bound style-set update events */
        for (int i = 0; i < 9; i++) if (g_style_ev_w[i]) mpj_k_signal_event(g_style_ev_w[i]);
}
static void h_GetSupportedNpadStyleSet(Ctx *c) { RET(g_supported_styles); }
static void h_SetSupportedNpadIdType(Ctx *c) { (void)c; }
/* the style every connected pad reports: the first of FullKey (Pro Controller), JoyDual, JoyRight, JoyLeft, Handheld
 * that the game currently supports. The motion-control minigames set the supported styles to Handheld + single Joy-Con
 * only (0x1a) and keep calling ShowControllerSupport until every pad is one of those (M11 sweep, entries 14-16), so a
 * pad becomes a single right Joy-Con there and a Pro Controller again afterwards. MPJ_HID_STYLE=fullkey / joydual /
 * joyright / joyleft / handheld forces one style (TEST ONLY). */
static uint32_t pad_style(void) {
    static uint32_t forced = ~0u;
    if (forced == ~0u) {
        const char *e = getenv("MPJ_HID_STYLE");
        forced = !e ? 0 : !_stricmp(e, "fullkey") ? STYLE_FULLKEY : !_stricmp(e, "joydual") ? STYLE_JOYDUAL :
                 !_stricmp(e, "handheld") ? STYLE_HANDHELD : !_stricmp(e, "joyleft") ? STYLE_JOYLEFT :
                 !_stricmp(e, "joyright") ? STYLE_JOYRIGHT : 0;
        if (e) mpj_log_to("hid.log", "MPJ_HID_STYLE=%s: pads report style 0x%x", e, (unsigned)forced);
    }
    if (forced) return forced;
    static const uint32_t order[5] = {STYLE_FULLKEY, STYLE_JOYDUAL, STYLE_JOYRIGHT, STYLE_JOYLEFT, STYLE_HANDHELD};
    for (int k = 0; k < 5; k++)
        if (g_supported_styles & order[k]) return order[k];
    return STYLE_FULLKEY;
}
static void h_GetNpadStyleSet(Ctx *c) {                   /* (const NpadIdType &) */
    setup();
    poll_devices();
    int i = idx_of(g32(A0));
    RET(i >= 0 && i < 8 && connected(i) ? pad_style() : 0);
}
static void h_GetNpadState(Ctx *c) { setup(); fill_state(A0, g32(A1)); }   /* (XxxState *, const NpadIdType &) */
/* which state kind the game reads for each npad: logged once per kind and id (hid.log) */
static void state_kind(Ctx *c, int kind) {
    static volatile LONG seen[5][9];
    static const char *const names[5] = {"FullKey", "JoyDual", "JoyLeft", "Handheld", "JoyRight"};
    uint32_t id = g32(A1); int i = idx_of(id);
    if (i >= 0 && i < 9 && !InterlockedExchange(&seen[kind][i], 1))
        mpj_log_to("hid.log", "game reads Npad%sState for npad id 0x%x at %.1f s (hold type %u, single %d)", names[kind], id, mpj_uptime(), g_hold_type, i < 8 ? g_assign_single[i] : 0);
    h_GetNpadState(c);
}
static void h_StateFullKey(Ctx *c) { state_kind(c, 0); }
static void h_StateJoyDual(Ctx *c) { state_kind(c, 1); }
static void h_StateJoyLeft(Ctx *c) { state_kind(c, 2); }
static void h_StateHandheld(Ctx *c) { state_kind(c, 3); }
static void h_StateJoyRight(Ctx *c) { state_kind(c, 4); }
static void h_GetNpadControllerColor(Ctx *c) {            /* (color *left/main, color *right/sub, const NpadIdType &) -> Result */
    int i = idx_of(g32(A2));
    if (i < 0 || !connected(i == 8 ? 0 : i)) { RET(0x25CCA); return; }   /* hid 604: no controller (UNVERIFIED code) */
    /* Pro Controller: body 2D2D2D, buttons E6E6E6 (RGBA bytes) */
    if (A0) { p32(A0, 0xFF2D2D2Du); p32(A0 + 4, 0xFFE6E6E6u); }
    if (A1) { p32(A1, 0xFF2D2D2Du); p32(A1 + 4, 0xFFE6E6E6u); }
    RET(0);
}
static void h_GetNpadJoyAssignment(Ctx *c) { int i = idx_of(g32(A0)); RET(i >= 0 && i < 8 ? g_assign_single[i] : 0); }
static void h_SetNpadJoyAssignmentModeDual(Ctx *c) { int i = idx_of(g32(A0)); if (i >= 0 && i < 8) g_assign_single[i] = 0; }
static void h_SetNpadJoyAssignmentModeSingle(Ctx *c) { int i = idx_of(g32(A0)); if (i >= 0 && i < 8) { if (!g_assign_single[i]) mpj_log_to("hid.log", "game: npad id 0x%x single Joy-Con", g32(A0)); g_assign_single[i] = 1; } }
static void h_GetNpadJoyHoldType(Ctx *c) { RET(g_hold_type); }
static void h_SetNpadJoyHoldType(Ctx *c) { if (g_hold_type != (uint32_t)A0) mpj_log_to("hid.log", "game: Joy-Con hold type %u", (unsigned)A0); g_hold_type = (uint32_t)A0; }
static void h_GetNpadHandheldActivationMode(Ctx *c) { RET(g_handheld_mode); }
static void h_SetNpadHandheldActivationMode(Ctx *c) { g_handheld_mode = (uint32_t)A0; }

/* BindNpadStyleSetUpdateEvent(const NpadIdType &, SystemEventType *, EventClearMode): a kernel event, attached to the
 * game's SystemEventType by the SDK's own nn::os (lifted), signalled here when a pad comes or goes */
static void h_BindNpadStyleSetUpdateEvent(Ctx *c) {
    int i = idx_of(g32(A0));
    uint64_t ev = A1, mode = A2;
    uint32_t w, r;
    mpj_k_create_event(&w, &r);
    if (i >= 0) g_style_ev_w[i] = w;
    uint64_t a;
    void (*attach)(Ctx *) = mpj_lookup_global("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE", &a)
                            ? mpj_lookup_fn(a) : NULL;
    if (!attach) mpj_fatal(c, "hid: nn::os::AttachReadableHandleToSystemEvent not found");
    c->x[0] = ev; c->x[1] = r; c->x[2] = 1; c->x[3] = mode;
    attach(c);
    mpj_k_signal_event(w);                          /* the current style is "new" for the first wait */
}

/* ---------------------------------------------------------------- controller applet */
static void h_ShowControllerSupport(Ctx *c) {            /* (ControllerSupportResultInfo *{int players; NpadIdType id}, const Arg &) */
    setup(); poll_devices();
    int n = 0;
    for (int i = 0; i < 8; i++) n += connected(i);
    if (A0) { p32(A0, (uint32_t)(n ? n : 1)); p32(A0 + 4, 0); }
    mpj_log_to("hid.log", "ShowControllerSupport: %d controller(s), no applet shown", n ? n : 1);
    RET(0);
}

/* ShowControllerStrapGuide() -> Result: the "how to attach the strap" applet (boot module); none here, success */
static void h_ShowControllerStrapGuide(Ctx *c) { mpj_log_to("hid.log", "ShowControllerStrapGuide: no applet shown"); RET(0); }

/* ---------------------------------------------------------------- touch screen (docked: none) */
static void h_InitializeTouchScreen(Ctx *c) { (void)c; }
static void h_GetTouchScreenStates(Ctx *c) {             /* (TouchScreenState<16> *out, int count) -> int written */
    if (A0 && (int)A1 > 0) { memset(P(A0), 0, 0x290); p64(A0, (uint64_t)InterlockedIncrement64(&g_sampling)); }
    RET((int)A1 > 0 ? 1 : 0);
}

/* ---------------------------------------------------------------- six-axis: handle = kind | npad << 8 | device << 16 */
static int g_six_started[9];
static uint32_t six_kind(uint32_t style) {
    return style & STYLE_FULLKEY ? 3 : style & STYLE_HANDHELD ? 4 : style & STYLE_JOYDUAL ? 5 : style & STYLE_JOYLEFT ? 6 : 7;
}
static void h_GetSixAxisSensorHandles(Ctx *c) {          /* (handles *, int count, const NpadIdType &, NpadStyleSet) -> int */
    uint32_t id = g32(A2), style = (uint32_t)A3, kind = six_kind(style);
    int n = kind == 5 ? 2 : 1, max = (int)A1;
    if (n > max) n = max;
    for (int k = 0; k < n; k++) p32(A0 + 4u * k, kind | (id & 0xFF) << 8 | (uint32_t)k << 16);
    RET(n);
}
static void h_StartSixAxisSensor(Ctx *c) { int i = idx_of((g32(A0) >> 8) & 0xFF); if (i >= 0) g_six_started[i] = 1; }
static void h_StopSixAxisSensor(Ctx *c) { int i = idx_of((g32(A0) >> 8) & 0xFF); if (i >= 0) g_six_started[i] = 0; }
static void h_IsSixAxisSensorAtRest(Ctx *c) {
    int i = idx_of((g32(A0) >> 8) & 0xFF);
    NnPadState ps;
    if (i == 8) i = 0;
    if (i >= 0 && i < 8 && motion_fake_on(i)) { RET(!motion_fake_moving(i)); return; }
    int moving = i >= 0 && i < 8 && g_sdl && nnpad_get(i, &ps) && ps.has_motion &&
                 (ps.gyro[0] * ps.gyro[0] + ps.gyro[1] * ps.gyro[1] + ps.gyro[2] * ps.gyro[2]) > 0.0004f;
    RET(!moving);
}
/* SixAxisSensorState (0x60): +0 delta time ns, +8 sampling number, +0x10 acceleration (G), +0x1c angular velocity
 * (revolutions/s), +0x28 angle, +0x34 direction (3x3), +0x58 attributes (1 connected). At rest: acceleration (0,0,-1),
 * identity direction (Witch Time nnhid.c; sign convention NOT VERIFIED on a console). */
static void h_GetSixAxisSensorStates(Ctx *c) {           /* (SixAxisSensorState *out, int count, const handle &) -> int */
    uint64_t o = A0;
    int max = (int)A1;
    int i = idx_of((g32(A2) >> 8) & 0xFF);
    if (max <= 0 || i < 0) { RET(0); return; }
    if (i == 8) i = 0;
    memset(P(o), 0, 0x60);
    p64(o, 5000000);
    p64(o + 8, (uint64_t)InterlockedIncrement64(&g_sampling));
    p32(o + 0x58, connected(i) ? 1 : 0);
    if (connected(i) && motion_fake_on(i)) {        /* M11: the virtual Joy-Con */
        uint64_t b; int st[4], wired;
        read_player(i, &b, st, &wired);
        if (!mpj_hid_fake && menu_gate(i, b)) { b = 0; memset(st, 0, sizeof st); }      /* the PC menu has the pads */
        float acc[3], gyr[3], ang[3], dir[9], tx, ty;
        int swing;
        motion_input(i, b, st, &tx, &ty, &swing);
        motion_fake(i, tx, ty, swing, g_hold_type, acc, gyr, ang, dir);
        memcpy(P(o + 0x10), acc, 12); memcpy(P(o + 0x1c), gyr, 12); memcpy(P(o + 0x28), ang, 12); memcpy(P(o + 0x34), dir, 36);
        {   /* MPJ_SIXLOG=1: what the game is given, twice a second (hid.log) */
            static int on = -1; static double next;
            if (on < 0) on = getenv("MPJ_SIXLOG") != NULL;
            if (on && mpj_uptime() >= next) {
                next = mpj_uptime() + 0.5;
                mpj_log_to("hid.log", "six-axis (fake) npad %d hold %u: tilt %.2f %.2f swing %d | accel %.2f %.2f %.2f gyro %.2f %.2f %.2f angle %.2f %.2f %.2f",
                           i, g_hold_type, tx, ty, swing,
                           acc[0], acc[1], acc[2], gyr[0], gyr[1], gyr[2], ang[0], ang[1], ang[2]);
            }
        }
        RET(1);
        return;
    }
    float f;
    NnPadState ps;
    if (g_sdl && connected(i) && nnpad_get(i, &ps) && ps.has_motion) {
        float g[3], s = (float)motion_sensitivity();      /* the PC menu's Motion sensitivity: how fast the turns count */
        for (int k = 0; k < 3; k++) g[k] = ps.gyro[k] * s;
        memcpy(P(o + 0x10), ps.accel, 12); memcpy(P(o + 0x1c), g, 12);
    }
    else { f = -1.0f; memcpy(P(o + 0x18), &f, 4); }
    f = 1.0f;
    memcpy(P(o + 0x34), &f, 4); memcpy(P(o + 0x44), &f, 4); memcpy(P(o + 0x54), &f, 4);
    RET(1);
}

/* ---------------------------------------------------------------- vibration: handle = type | npad << 8 | device << 16 */
static float g_vib_amp[8][2][2];                         /* [player][device][low, high] */
static void rumble(uint32_t handle, const float v[4]) {   /* VibrationValue {ampLow, freqLow, ampHigh, freqHigh} */
    int i = idx_of((handle >> 8) & 0xFF), dev = (handle >> 16) & 1;
    if (i == 8) i = 0;
    if (i < 0 || i > 7) return;
    g_vib_amp[i][dev][0] = v[0]; g_vib_amp[i][dev][1] = v[2];
    float lo = g_vib_amp[i][0][0] > g_vib_amp[i][1][0] ? g_vib_amp[i][0][0] : g_vib_amp[i][1][0];
    float hi = g_vib_amp[i][0][1] > g_vib_amp[i][1][1] ? g_vib_amp[i][0][1] : g_vib_amp[i][1][1];
    if (g_sdl) nnpad_rumble(i, lo > 1 ? 1 : lo, hi > 1 ? 1 : hi);
}
static void h_GetVibrationDeviceHandles(Ctx *c) {         /* (handles *, int count, const NpadIdType &, NpadStyleSet) -> int */
    uint32_t id = g32(A2);
    int n = (int)A1 < 2 ? (int)A1 : 2;
    for (int k = 0; k < n; k++) p32(A0 + 4u * k, 3 | (id & 0xFF) << 8 | (uint32_t)k << 16);
    RET(n > 0 ? n : 0);
}
static void h_InitializeVibrationDevice(Ctx *c) { setup(); RET(0); }   /* the detail:: forms return a Result: 0 */
static void h_SendVibrationValue(Ctx *c) { float v[4]; memcpy(v, P(A1), 16); rumble(g32(A0), v); RET(0); }
static void h_SendVibrationValues(Ctx *c) {               /* (const handle *, const VibrationValue *, int count) */
    for (int k = 0; k < (int)A2; k++) { float v[4]; memcpy(v, P(A1 + 16u * k), 16); rumble(g32(A0 + 4u * k), v); }
    RET(0);
}
static void h_FlushEnqueued(Ctx *c) { RET(0); }
static void h_GetActualVibrationValue(Ctx *c) {           /* (VibrationValue *out, const handle &) */
    uint32_t h = g32(A1);
    int i = idx_of((h >> 8) & 0xFF), dev = (h >> 16) & 1;
    if (i == 8) i = 0;
    float v[4] = {0, 160.0f, 0, 320.0f};
    if (i >= 0 && i < 8) { v[0] = g_vib_amp[i][dev][0]; v[2] = g_vib_amp[i][dev][1]; }
    memcpy(P(A0), v, 16);
    RET(0);
}
static void h_IsVibrationDeviceMounted(Ctx *c) { if (A0) *(uint8_t *)P(A0) = 1; RET(0); }   /* (bool *, handle &) -> Result */
static void h_GetVibrationDeviceInfo(Ctx *c) {            /* (VibrationDeviceInfo *{type, position}, handle &) -> Result */
    uint32_t h = g32(A1);
    p32(A0, 1);                                           /* linear resonant actuator */
    p32(A0 + 4, ((h >> 16) & 1) ? 2 : 1);                 /* position: 1 left, 2 right */
    RET(0);
}
static void h_IsVibrationPermitted(Ctx *c) { if (A0) *(uint8_t *)P(A0) = 1; RET(0); }
static void h_nothing(Ctx *c) { RET(0); }               /* Result-returning ones (permit sessions) get success; harmless for void ones */

/* ---------------------------------------------------------------- irsensor: no IR camera on this PC */
#define IR_STATUS_UNCONNECTED 2u
static void ir_handle(Ctx *c) { RET(g32(A0) & 0xFF); }    /* GetIrCameraHandle(const NpadIdType &) */
static void ir_status(Ctx *c) { (void)c; RET(IR_STATUS_UNCONNECTED); }
static void ir_ok(Ctx *c) { RET(0); }
static void ir_states(Ctx *c) { if (A1) p32(A1, 0); RET(0); }   /* Get*States(out, int *count, ...): none */
static void ir_image(Ctx *c) { (void)c; RET(0); }

#define H(n) "_ZN2nn3hid" n
#define HD(n) "_ZN2nn3hid6detail" n
#define IR(n) "_ZN2nn8irsensor" n
static const HleEntry hid_table[] = {
    {H("14InitializeNpadEv"), h_InitializeNpad},
    {H("24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"), h_SetSupportedNpadStyleSet},
    {H("24GetSupportedNpadStyleSetEv"), h_GetSupportedNpadStyleSet},
    {H("22SetSupportedNpadIdTypeEPKjm"), h_SetSupportedNpadIdType},
    {H("15GetNpadStyleSetERKj"), h_GetNpadStyleSet},
    {H("12GetNpadStateEPNS0_16NpadFullKeyStateERKj"), h_StateFullKey},
    {H("12GetNpadStateEPNS0_16NpadJoyDualStateERKj"), h_StateJoyDual},
    {H("12GetNpadStateEPNS0_16NpadJoyLeftStateERKj"), h_StateJoyLeft},
    {H("12GetNpadStateEPNS0_17NpadHandheldStateERKj"), h_StateHandheld},
    {H("12GetNpadStateEPNS0_17NpadJoyRightStateERKj"), h_StateJoyRight},
    {H("22GetNpadControllerColorEPNS0_19NpadControllerColorES2_RKj"), h_GetNpadControllerColor},
    {H("20GetNpadJoyAssignmentERKj"), h_GetNpadJoyAssignment},
    {H("28SetNpadJoyAssignmentModeDualERKj"), h_SetNpadJoyAssignmentModeDual},
    {H("30SetNpadJoyAssignmentModeSingleERKj"), h_SetNpadJoyAssignmentModeSingle},
    {H("18GetNpadJoyHoldTypeEv"), h_GetNpadJoyHoldType},
    {H("18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE"), h_SetNpadJoyHoldType},
    {H("29GetNpadHandheldActivationModeEv"), h_GetNpadHandheldActivationMode},
    {H("29SetNpadHandheldActivationModeENS0_26NpadHandheldActivationModeE"), h_SetNpadHandheldActivationMode},
    {H("27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE"), h_BindNpadStyleSetUpdateEvent},
    {H("21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"), h_ShowControllerSupport},
    {H("24ShowControllerStrapGuideEv"), h_ShowControllerStrapGuide},
    {H("21InitializeTouchScreenEv"), h_InitializeTouchScreen},
    {H("20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi"), h_GetTouchScreenStates},
    {H("23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"), h_GetSixAxisSensorHandles},
    {H("18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE"), h_StartSixAxisSensor},
    {H("17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE"), h_StopSixAxisSensor},
    {H("21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE"), h_IsSixAxisSensorAtRest},
    {H("22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE"), h_GetSixAxisSensorStates},
    {H("25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"), h_GetVibrationDeviceHandles},
    {H("25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"), h_InitializeVibrationDevice},
    {H("18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"), h_SendVibrationValue},
    {HD("18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"), h_SendVibrationValue},
    {HD("19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi"), h_SendVibrationValues},
    {HD("21EnqueueVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"), h_SendVibrationValue},
    {HD("28FlushEnqueuedVibrationValuesEv"), h_FlushEnqueued},
    {HD("23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE"), h_GetActualVibrationValue},
    {HD("25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"), h_InitializeVibrationDevice},
    {HD("24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE"), h_IsVibrationDeviceMounted},
    {HD("22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"), h_GetVibrationDeviceInfo},
    {HD("20IsVibrationPermittedEPb"), h_IsVibrationPermitted},
    {HD("15PermitVibrationEb"), h_nothing},
    {HD("27BeginPermitVibrationSessionEv"), h_nothing},
    {HD("25EndPermitVibrationSessionEv"), h_nothing},
    {IR("17GetIrCameraHandleERKj"), ir_handle},
    {IR("10InitializeERKNS0_14IrCameraHandleE"), h_nothing},
    {IR("8FinalizeERKNS0_14IrCameraHandleE"), h_nothing},
    {IR("17GetIrCameraStatusERKNS0_14IrCameraHandleE"), ir_status},
    {IR("15RunHandAnalysisERKNS0_14IrCameraHandleERKNS0_18HandAnalysisConfigE"), ir_ok},
    {IR("18RunMomentProcessorERKNS0_14IrCameraHandleERKNS0_21MomentProcessorConfigE"), ir_ok},
    {IR("22RunClusteringProcessorERKNS0_14IrCameraHandleERKNS0_25ClusteringProcessorConfigE"), ir_ok},
    {IR("25RunImageTransferProcessorERKNS0_14IrCameraHandleERKNS0_28ImageTransferProcessorConfigEPvm"), ir_ok},
    {IR("25RunImageTransferProcessorERKNS0_14IrCameraHandleERKNS0_30ImageTransferProcessorExConfigEPvm"), ir_ok},
    {IR("23StopImageProcessorAsyncERKNS0_14IrCameraHandleE"), h_nothing},
    {IR("24GetMomentProcessorStatesEPNS0_20MomentProcessorStateEPiiRKNS0_14IrCameraHandleE"), ir_states},
    {IR("28GetClusteringProcessorStatesEPNS0_24ClusteringProcessorStateEPiiRKNS0_14IrCameraHandleE"), ir_states},
    {IR("25GetHandAnalysisImageStateEPNS0_22HandAnalysisImageStateEPiilRKNS0_14IrCameraHandleE"), ir_states},
    {IR("30GetHandAnalysisSilhouetteStateEPNS0_27HandAnalysisSilhouetteStateEPiilRKNS0_14IrCameraHandleE"), ir_states},
    {IR("30GetImageTransferProcessorStateEPNS0_27ImageTransferProcessorStateEPvmRKNS0_14IrCameraHandleE"), ir_image},
    {NULL, NULL}
};

/* ---------------------------------------------------------------- entry from the system layer (boot.c) */
__declspec(dllexport) int mpjinput_init(void) {
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\config\\controllers.ini", mpj_work_dir);
    if (!getenv("WT_CONFIG")) _putenv_s("WT_CONFIG", ini);          /* nnpad_sdl.c's controllers.ini, in the work folder */
    int n = 0;
    for (const HleEntry *e = hid_table; e->name; e++, n++) mpj_hle_register(e->name, e->fn);
    mpj_log("input: %d nn::hid / nn::irsensor handlers registered (controllers.ini: %s)", n, getenv("WT_CONFIG"));
    return 0;
}

/* tests (input/tests/hid_test.c): the handler of a name */
__declspec(dllexport) HleFn mpj_input_handler(const char *name) {
    for (const HleEntry *e = hid_table; e->name; e++) if (!strcmp(e->name, name)) return e->fn;
    return NULL;
}
