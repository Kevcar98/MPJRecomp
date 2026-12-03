/* [mpj] The PC menu's rows (F1): keys, labels, help, values. Moved out of pcmenu.c unchanged so the game launcher
 * (builder/mpj_recomp.c: its Settings page, before the game starts) shows the same rows with the same values; one list,
 * the two never differ. Which file a row's key is in: see the A_* comment below (graphics.ini unless said). */
#ifndef PCMENU_ROWS_H
#define PCMENU_ROWS_H

/* A_PROMPTS, A_MENU_SWAP, A_LAYOUT: keys of controllers.ini. A_PAGE: a row that opens the Controls page; from A_CHAR on its rows */
/* [mpj] M10 A2: A_INI a key of mpj.ini (applies at the next start), A_VOLUME mpj.ini's volume (at once, mpjaudio.dll), A_TEXT
 * mpj.ini's nickname (typed), A_SLOT a player's controller ([players] of controllers.ini; the values are the devices
 * connected now), A_KBPLAYER the keyboard's player ([keyboard] player, at the next start). A row's page: 0 the first, 1
 * Controls, 2 Players; an A_PAGE row opens the page in its slot. */
enum { A_LIVE, A_CUT, A_MODEL, A_VSYNC, A_WINDOW, A_SIZE, A_SCALE, A_RESTART, A_HUD, A_PROMPTS, A_MENU_SWAP, A_LAYOUT, A_PAGE, A_CHAR, A_PRESET, A_BIND,
       A_INI, A_VOLUME, A_TEXT, A_SLOT, A_KBPLAYER, A_MOTION };      /* [mpj] M11: A_MOTION mpj.ini's motion (at once, mpjinput.dll) */
#define ROW_VALUES 16
typedef struct {
    const char *key, *label, *help, *env, *dflt;           /* dflt: the reader's value when the key is not in the file */
    int apply, optional;
    const char *val[ROW_VALUES], *name[ROW_VALUES];
    int slot;                                              /* A_BIND: the Switch button this row moves; A_PAGE: the page; A_SLOT: the player */
    int page;                                              /* [mpj] 0 the first page, 1 Controls, 2 Players */
} Row;
#define BIND(key, label, slot) {key, label, "A, then press the button that should do this (it changes places with the one that had it). Left / right go through them.", NULL, NULL, A_BIND, 0, {0}, {0}, slot, 1}
#define SLOT(p, n) {"player" n, "Player " n, "Which controller is this player. Automatic: the next one that connects. Nobody: no controller.", NULL, "auto", A_SLOT, 0, {0}, {0}, p, 2}

static const Row k_rows[] = {      /* [mpj] M10 A2: the rows of this game (Witch Time's Bayonetta 3 rows removed) */
    {"window", "Display mode", "Windowed: a window of the size below. Borderless and fullscreen cover the monitor the window is on.", NULL, "windowed", A_WINDOW, 0,
     {"windowed", "borderless", "fullscreen"}, {"Windowed", "Borderless", "Fullscreen"}},
    {"size", "Window size", "The window's size in windowed mode. The game is drawn at the internal resolution and shown at this size.", "WT_WINDOW", NULL, A_SIZE, 0,
     {"1280x720", "1600x900", "1920x1080", "2560x1440", "3840x2160"}, {"1280 \xC3\x97 720", "1600 \xC3\x97 900", "1920 \xC3\x97 1080", "2560 \xC3\x97 1440", "3840 \xC3\x97 2160"}},
    {"vsync", "Vertical sync", "Auto: locked to a 60 / 120 / 240 Hz display, else the program's own 60 Hz clock. Off: no waiting, tearing allowed. On: the swapchain's FIFO.", "WT_VK_PRESENT", "auto", A_VSYNC, 0,
     {"auto", "display", "clock", "off", "on", "mailbox"}, {"Auto", "Display", "Clock", "Off", "On", "Mailbox"}},
    {"resolution_scale", "Internal resolution", "The size the game renders at (900p is its own). Applies when this panel closes. The first time away from 900p the game may stop for a while as its shaders are prepared.", "WT_VK_SCALE", "1.0", A_SCALE, 0,
     {"0.4", "0.5", "0.6", "0.75", "0.8", "1.0", "1.2", "1.6", "2.0", "2.4", "3.0"},
     {"360p", "450p", "540p", "675p", "720p", "900p", "1080p", "1440p", "1800p", "2160p", "2700p"}},
    {"upscaler", "Upscaling", "Experimental: FSR 3.1, DLSS or FSR 4. Native AA smooths jagged edges, shimmer and fading objects over frames. Quality to Ultra Performance draw the scene smaller and upscale it (above 900p). DLAA, DLSS and FSR 4 need your own DLLs beside witch-time.exe (NVIDIA: nvngx_dlss.dll; AMD: amd_fidelityfx_loader_vk.dll and amd_fidelityfx_upscaler_vk.dll), else FSR 3.1 runs. Applies when this panel closes.", "WT_UPSCALER", "off", A_SCALE, 0,
     {"off", "fsr3", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra_performance", "dlaa", "dlss_quality", "dlss_balanced", "dlss_performance", "dlss_ultra_performance",
      "fsr4", "fsr4_quality", "fsr4_balanced", "fsr4_performance", "fsr4_ultra_performance"},
     {"Off", "FSR 3 Native AA", "FSR 3 Quality", "FSR 3 Balanced", "FSR 3 Performance", "FSR 3 Ultra Performance", "DLAA", "DLSS Quality", "DLSS Balanced", "DLSS Performance", "DLSS Ultra Performance",
      "FSR 4 Native AA", "FSR 4 Quality", "FSR 4 Balanced", "FSR 4 Performance", "FSR 4 Ultra Performance"}},      /* [witchtime] issue 190: the DLSS values need an NVIDIA RTX GPU and the player's nvngx_dlss.dll; else FSR runs */
    {"sharpness", "Sharpness", "Sharpens the picture after the upscaler (FSR 3, DLSS or FSR 4 alike). Needs Upscaling on. High values can show bright outlines and more noise.", "WT_SHARPNESS", "0", A_LIVE, 0,
     {"0", "20", "40", "60", "80", "100"}, {"Off", "20 %", "40 %", "60 %", "80 %", "100 %"}},      /* [witchtime] issue 119 (nvn_vk_fsr.c fsr_run) */
    {"frame_generation", "Frame generation", "Experimental, Windows. A generated picture between every two frames: twice the frame rate on screen, about half a frame more delay. Needs Upscaling on, a 120 Hz display (or vsync off) and your own DLLs beside witch-time.exe (AMD: amd_fidelityfx_framegeneration_vk.dll; NVIDIA: nvngx_dlssg.dll).", "WT_FRAMEGEN", "off", A_LIVE, 0,
     {"off", "on"}, {"Off", "On"}},      /* [witchtime] issue 119 (nvn_vk_fg.c) */
    {"frame_generator", "Frame generation: type", "Whose frame generation makes the pictures. FSR: AMD's amd_fidelityfx_loader_vk.dll and amd_fidelityfx_framegeneration_vk.dll. DLSS: NVIDIA's nvngx_dlss.dll and nvngx_dlssg.dll (RTX 40 or newer). Copy them beside witch-time.exe.", NULL, "fsr", A_LIVE, 0,
     {"fsr", "dlss"}, {"FSR", "DLSS"}},
    {"hdr", "HDR", "Auto: HDR output while the desktop's HDR is on for this monitor. The scene's lights go above white, up to HDR peak; menus and the HUD stay at white.", NULL, "auto", A_LIVE, 0,
     {"auto", "off", "on"}, {"Auto", "Off", "On"}},
    {"hdr_paper_white", "HDR white", "How bright the game's white is with HDR on. Auto: the desktop's brightness of SDR programs.", NULL, "auto", A_LIVE, 0,
     {"auto", "100", "150", "200", "250", "300", "400"}, {"Auto", "100 nits", "150 nits", "200 nits", "250 nits", "300 nits", "400 nits"}},
    {"hdr_peak", "HDR peak", "How bright the scene's brightest parts get with HDR on: your monitor's peak brightness. Auto: what the desktop says (Linux), 1000 on Windows.", NULL, "auto", A_LIVE, 0,
     {"auto", "400", "600", "800", "1000", "1500", "2000", "4000"}, {"Auto", "400 nits", "600 nits", "800 nits", "1000 nits", "1500 nits", "2000 nits", "4000 nits"}},
    {"aspect", "Picture fit", "Keep shape: the picture keeps its shape, with black bars on a window of another shape. Stretch: it fills the window.", NULL, "keep", A_LIVE, 0,
     {"keep", "stretch"}, {"Keep shape", "Stretch"}},
    {"volume", "Volume", "The game's sound, music and voices. Applies at once.", NULL, "100", A_VOLUME, 0,
     {"0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100"}, {"Off", "10 %", "20 %", "30 %", "40 %", "50 %", "60 %", "70 %", "80 %", "90 %", "100 %"}},
    {"nickname", "Player name", "Your name in the game (as the console's user name). A, then type it with the keyboard (letters, digits, space; up to 10), Enter keeps it, Esc leaves it. Applies at the next start.", NULL, "Player", A_TEXT, 0,
     {0}, {0}},
    {"docked", "Console mode", "TV: the game runs as on a docked Switch. Handheld: as in handheld mode (its own layouts and performance). Applies at the next start.", NULL, "1", A_INI, 0,
     {"1", "0"}, {"TV", "Handheld"}},
    {"language", "Language", "The game's language, as the console's system language. Applies at the next start.", NULL, "en-US", A_INI, 0,
     {"en-US", "en-GB", "fr", "de", "it", "es", "es-419", "nl", "pt", "ru", "ja", "ko", "zh-Hans", "zh-Hant"},
     {"English (US)", "English (UK)", "French", "German", "Italian", "Spanish", "Spanish (Latin America)", "Dutch", "Portuguese", "Russian", "Japanese", "Korean", "Chinese (Simplified)", "Chinese (Traditional)"}},
    {"controls", "Controls", "Which button of your controllers does what: every Switch button can be moved to another one.", NULL, "open", A_PAGE, 0,
     {"open"}, {"Open"}, 1},
    {"players", "Players", "Which controller, or the keyboard, is player 1, 2, 3 ...", NULL, "open", A_PAGE, 0,
     {"open"}, {"Open"}, 2},
    /* page 1: Controls */
    {"layout", "Face buttons", "Position: the right button acts as A, as on a Switch. Printed letter: the button marked A (Cross as A on PlayStation pads).", NULL, "auto", A_LAYOUT, 0,
     {"auto", "positional", "labels"}, {"Auto", "Position", "Printed letter"}, 0, 1},
    {"motion", "Emulate motion", "For the minigames played by tilting or swinging a Joy-Con. The right stick tilts and pressing it swings (keyboard: I J K L, and V or the middle mouse button). Auto: emulated unless your controller has a motion sensor of its own. Always: emulated, also on a controller with a sensor. Off: only the controller's sensor. Applies at once.", NULL, "auto", A_MOTION, 0,
     {"auto", "fake", "real"}, {"Auto", "Always", "Off"}, 0, 1},      /* [mpj] M11 (input/motion.c) */
    {"bind_for", "Edit for", "Whose buttons the rows below show and change: every player's layout, or one player's own (that player's controller, from the Players page).", NULL, "all", A_CHAR, 0,
     {"all", "1", "2", "3", "4", "5", "6", "7", "8"}, {"All players", "Player 1", "Player 2", "Player 3", "Player 4", "Player 5", "Player 6", "Player 7", "Player 8"}, 0, 1},      /* [mpj] M10 A3 (Witch Time's character row) */
    {"bind_preset", "Layout", "All players: Default = every button does what it says, Custom = as set below. One player: as all players, or Custom = their own, set below (pressing a button listens to their controller only). The keyboard keeps its keys in controllers.ini.", NULL, "game", A_PRESET, 0,
     {"game", "custom"}, {"Default", "Custom"}, 0, 1},
    BIND("bind_a", "A", 0), BIND("bind_b", "B", 1), BIND("bind_x", "X", 2), BIND("bind_y", "Y", 3),
    BIND("bind_l", "L", 6), BIND("bind_r", "R", 7), BIND("bind_zl", "ZL", 8), BIND("bind_zr", "ZR", 9),
    BIND("bind_plus", "Plus", 10), BIND("bind_minus", "Minus", 11), BIND("bind_ls", "Left stick press", 4), BIND("bind_rs", "Right stick press", 5),
    BIND("bind_left", "D-pad left", 12), BIND("bind_up", "D-pad up", 13), BIND("bind_right", "D-pad right", 14), BIND("bind_down", "D-pad down", 15),
    /* page 2: Players */
    SLOT(0, "1"), SLOT(1, "2"), SLOT(2, "3"), SLOT(3, "4"), SLOT(4, "5"), SLOT(5, "6"), SLOT(6, "7"), SLOT(7, "8"),
    {"kb_player", "Keyboard", "Which player the keyboard is (together with that player's controller). Applies at the next start.", NULL, "auto", A_KBPLAYER, 0,
     {"auto", "none", "1", "2", "3", "4", "5", "6", "7", "8"}, {"Player 1 (auto)", "Nobody", "Player 1", "Player 2", "Player 3", "Player 4", "Player 5", "Player 6", "Player 7", "Player 8"}, 0, 2},
};
#define NROW ((int)(sizeof k_rows / sizeof k_rows[0]))

#endif
