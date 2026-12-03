# input/wt — Witch Time's controller layer

Copied unchanged from Witch Time (https://github.com/Zexyen/Witch-Time), `runtime/` at commit
`f8b24aa6fdfeaf572c127d3c3af120f79edf9ad5`, GPL-3.0: `nnpad_sdl.c` (every pad SDL3 sees, `controllers.ini`, hot-plug,
rumble, keyboard bindings), `nnpad.h`, `rebind.h`. Changes for this project are marked `[mpj]` in the source:
the PC menu's button layout (`bind_buttons`, `bind_buttons_pN`), and `MPJ_PAD_ONLY=<GUID>` (two copies of the game on
one PC: this copy uses only that pad, as player 1).
`input/hid.c` (written here) answers nn::hid / nn::irsensor on top of it, following facts documented in Witch Time's
`nnhid.c` (state layouts, the six-axis record at rest, Pro Controller colours).
