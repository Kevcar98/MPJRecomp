/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Things graphics/wt/ calls in other parts of Witch Time's runtime (its input, hitch meter, game hooks,
 * shader-archive reader, memory watch). Each answer here is "feature off"; the parts are ported when needed
 * (input: M8). Nothing here draws or decides anything. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "mpjrt.h"

/* ---------------------------------------------------------------- guest threads (Witch Time hostrt.c / os_threads.c) */
Ctx *current_guest_ctx(void) { MpjThread *t = mpj_thread_current(); return t ? &t->ctx : NULL; }
volatile LONG g_guest_frozen;                                     /* [mpj] M10 A1: set while the PC menu is open; the system layer holds guest threads (mpj_hold_flag) */
const char *guest_thread_name_of(DWORD tid) { (void)tid; return "guest"; }

/* nvn_vk_wd.c (freeze watchdog) names the lifted function a stuck thread is in from these; empty = "unknown" */
const FnEntry fn_table[1];
const int fn_table_count = 0;

/* ---------------------------------------------------------------- hitch meter (Witch Time hitch.c, WT_HITCH): off */
int g_hitch_ms;
volatile const char *g_hitch_rt;
volatile uint64_t g_hitch_rt_arg;
void hitch_init(void) {}
void hitch_pacing(int on) { (void)on; }
void hitch_wait_render(int on) { (void)on; }
void hitch_frame(long long frame, double ms, int battle) { (void)frame; (void)ms; (void)battle; }
void hitch_report(FILE *out) { (void)out; }
void hitch_set_render(void) {}

/* ---------------------------------------------------------------- Bayonetta 3 game hooks (game_shim_eh.c): none */
volatile int game_cutscene_fps, game_model_lod, game_hud_centre;
volatile int game_fsr_w, game_fsr_h, game_fsr_phases;            /* 0 = no camera jitter known */
typedef struct { volatile uint64_t dst, prev; } GameMvPair;
GameMvPair game_mv_pairs[1 << 16];

/* ---------------------------------------------------------------- input (Witch Time nnhid.c / nnpad_sdl.c): M8, M10 A1
 * The PC menu's input and controllers.ini settings come from the input layer (mpjinput.dll exports them, mpjinput.def),
 * looked up at the first call; without it each answers "nothing pressed" / the default. */
void input_frame_draws(int draws) { (void)draws; }
static FARPROC in_fn(const char *name) {
    HMODULE m = GetModuleHandleA("mpjinput.dll");
    return m ? GetProcAddress(m, name) : NULL;
}
#define FWD(ret, name, params, args, dflt)     ret name params { static ret (*f) params; static int looked;         if (!looked) { f = (ret (*) params)(void *)in_fn(#name); looked = 1; }         if (f) return f args; dflt; }
void nnhid_menu_read(uint64_t *buttons, int *lx, int *ly, int swap_ab) {
    static void (*f)(uint64_t *, int *, int *, int);
    static int looked;
    if (!looked) { f = (void (*)(uint64_t *, int *, int *, int))(void *)in_fn("nnhid_menu_read"); looked = 1; }
    if (f) { f(buttons, lx, ly, swap_ab); return; }
    if (buttons) *buttons = 0;
    if (lx) *lx = 0;
    if (ly) *ly = 0;
}
FWD(int, nnhid_menu_key, (int vk), (vk), return 0)
FWD(uint32_t, nnhid_menu_pad, (void), (), return 0)
FWD(uint32_t, nnhid_menu_pad_player, (int p), (p), return 0)      /* M10 A3: one player's controller, for that player's layout */
FWD(int, nnpad_mouse_cfg, (float *sens, int *invert), (sens, invert), { if (sens) *sens = 1.0f; if (invert) *invert = 0; return 0; })
FWD(const char *, nnpad_prompts_setting, (void), (), return "auto")
FWD(int, nnpad_prompts_set, (const char *val), (val), return 0)
FWD(const char *, nnpad_menu_swap_setting, (void), (), return "off")
FWD(int, nnpad_menu_swap_set, (const char *val), (val), return 0)
FWD(int, nnpad_menu_swapped, (void), (), return 0)
FWD(const char *, nnpad_layout_setting, (void), (), return "default")
FWD(int, nnpad_layout_set, (const char *val), (val), return 0)
FWD(int, nnpad_button_prompts, (void), (), return 1)                 /* 1 = Switch buttons */
FWD(int, nnpad_prompts_by_letter, (void), (), return 0)
FWD(int, nnpad_bind_get, (int ch, unsigned char *out), (ch, out), return 0)
FWD(int, nnpad_bind_set, (int ch, const unsigned char *b), (ch, b), return 0)
FWD(int, nnpad_kb_vk, (int idx), (idx), return 0)
/* M10 A2: the Players page */
FWD(int, nnpad_dev_list, (char (*guid)[40], char (*name)[80], int *slot, int max), (guid, name, slot, max), return 0)
FWD(const char *, nnpad_slot_setting, (int p), (p), return "auto")
FWD(int, nnpad_slot_set, (int p, const char *val), (p, val), return 0)
FWD(const char *, nnpad_kb_setting, (void), (), return "auto")
FWD(int, nnpad_kb_set, (const char *val), (val), return 0)
/* 2026-12-04: the Controls page's Input row and the Keyboard page */
FWD(const char *, nnpad_input_setting, (void), (), return "both")
FWD(int, nnpad_input_set, (const char *val), (val), return 0)
FWD(int, nnpad_kb_key_set, (int idx, int vk), (idx, vk), return 0)
FWD(int, nnpad_kb_defaults, (void), (), return 0)
FWD(int, nnpad_kb_motion_defaults, (void), (), return 0)      /* [mpj] 2026-12-04: Button bindings, Motion */
FWD(int, nnpad_motion_swing_pad, (void), (), return -1)
FWD(int, nnpad_motion_swing_pad_set, (int bit), (bit), return 0)
FWD(int, nnpad_kb_key_name, (int v, char *out, int n), (v, out, n), { if (n > 0) out[0] = 0; return 0; })
FWD(const char *, nnpad_kb_opt, (const char *key), (key), return "")
FWD(int, nnpad_kb_opt_set, (const char *key, const char *val), (key, val), return 0)
FWD(int, mpjinput_motion_set, (const char *val), (val), return 0)      /* M11: the Motion controls row (input/motion.c) */
FWD(int, mpjinput_motion_scale_set, (const char *key, const char *val), (key, val), return 0)      /* the motion sensitivity / swing rows */
/* input/hid.c asks the menu at every pad read (pcmenu.c) */
int pcmenu_gate(uint32_t id, uint64_t buttons);
__declspec(dllexport) int mpj_pcmenu_gate(uint32_t id, uint64_t buttons) {
    int r = pcmenu_gate(id, buttons);
    static volatile LONG n;
    if (getenv("WT_PCMENU_LOG")) { LONG k = InterlockedIncrement(&n); if (k <= 3 || k % 2000 == 0) mpj_log("pcmenu gate: call %ld at %.1f s: player id %u buttons 0x%llx -> %d (WT_PCMENU_OPEN=%s)", (long)k, mpj_uptime(), id, (unsigned long long)buttons, r, getenv("WT_PCMENU_OPEN") ? getenv("WT_PCMENU_OPEN") : "-"); }
    return r;
}
int options_control_type(int ch) { (void)ch; return 0; }

/* ---------------------------------------------------------------- Bayonetta 3 shader archives / memory watch */
int pkz_dump(const char *out, char **filters, int nfilters) {
    (void)out; (void)filters; (void)nfilters;
    printf("graphics: pkz_dump (Bayonetta 3's shader archives) is not part of this port\n");
    return 1;
}
void watch_find_and_arm(const float *pat, int n, int at, int which) { (void)pat; (void)n; (void)at; (void)which; }
void watch_arm_at(uint64_t addr, int len) { (void)addr; (void)len; }
