# graphics/wt — Witch Time's NVN graphics layer

Copied from Witch Time (https://github.com/Zexyen/Witch-Time), `runtime/` at commit
`f8b24aa6fdfeaf572c127d3c3af120f79edf9ad5`, GPL-3.0 (the same lineage as B2recomp and ssbu-recomp).
Files are copied unchanged; every change made for this project is marked `[mpj]` in the file.
What these files need from Witch Time's own runtime (`hostrt.h`, generated headers) is provided by
`graphics/compat/` over this project's system layer.

Third-party code inside: `third_party/fsr3`, `third_party/ffx_api` (AMD FidelityFX, MIT — see their LICENSE.txt),
`third_party/stb_truetype.h` (public domain / MIT), font licence texts (SIL OFL 1.1).

`vk_glslang_shim.c` (same commit) is built as `wt_glslang.dll` against the Vulkan SDK's `glslang.dll` C interface.
Build units: see `graphics/CMakeLists.txt` (nvn_vk.c `#include`s the other nvn_vk_*.c files).

Changed files (`[mpj]` marks): `nvn_sdk.c` — NVNdevice model offsets of SDK 17.5.9 (NOTES 2026-11-19, M7 step 4); `nvn_stub.c` — device-info answer 0x3a and a console line for unanswered pnames (NOTES 2026-11-19, M5). `mx_translate.c` — MPJ_MX_BINDLESS_DIAG diagnostic (where bindless texture handles come from; NOTES 2026-11-19). M7 step 5: `mx_translate.c` / `mx_translate.h` (fixed-location bindless textures), `nvn_vk_draw.c` (bind_tex_unit, bindless_apply, multisample view kinds, cache version), `nvn_vk_m4.c` (multisample view kinds, cache version), `nvn_front.h` (Stage: bindless slot cache).
- `nvn_gl.c` [mpj] M9: `mpj_gfx_texture_from_nv12` added at the end (movie frames NV12 -> the game's NVN texture via the back end's WriteTexels; exported from compat.c as `mpjgfx_texture_from_nv12`).
- `nvn_vk_draw.c` [mpj] blit_tex: CopyTextureToTexture within one texture through a scratch image (was "NOT IMPLEMENTED"); the version number of the back end is unchanged (no pipeline or cache format change).
- `mx_translate.c/.h`, `nvn_vk_draw.c`, `nvn_vk_m4.c` [mpj] M7 step 6: bindless units from every unit the bound textures leave free (up to 32), handle tables (LDC c[n][Rx + off]: one unit per entry, picked by value), the zero unit (dummy) for handles without a unit, TMML (b); MX_VK_VERSION bumped in both back-end files.
- `nvn_vk_draw.c`, `nvn_vk_m4.c` [mpj]: conservative rasterisation (SetConservativeRasterEnable / Dilate) as extended-dynamic-state-3 state when the device has it (VK_EXT_conservative_rasterization), else drawn without it and logged once; MX_VK_VERSION 23 -> 24 (pipelines declare the new dynamic states).
- `nvn_vk_draw.c` [mpj]: SetRenderEnableConditional decided on the CPU at replay (as nvn_gl.c), waiting for counter reports still on the GPU (was "NOT IMPLEMENTED").
- `display.c` [mpj]: mpj.exe gets a visible window like witch-time-game.exe (tools/iterate.sh sets WT_SHOW=0 for automated runs); default window title "MPJ Recomp" (both places). Calls `mpj_frame_tick()` (system layer) in `frame_queued`: the game-frame count for frame-timed scripted input.
- `nvn_vk_draw.c` [mpj]: fence reads wait for the replay by default (WT_VK_SYNCJOB=0 = the shortcut); conditional rendering always draws by default (MPJ_COND_OCCLUSION=1 = decide by the counters); test-only draw-log / dump / pool-watch additions (DLB, DLC, DLP, WT_VK_DUMPLEVELS, size 0 = any).
- `nvn_vk_draw.c` [mpj] TEST ONLY: `DLX` draw-log line (instance parameters, first words of vertex c8 / c9 and storage buffer 2) for indexed draws; `WT_VK_F9=1`: F9 logs the next frame and saves it as f9_<frame>.bmp.
- `nvn_gl.c` [mpj] command lists: `list_collect` drops a list only when the game finalizes it (Witch Time also dropped lists unused for 120 frames; the game calls lists recorded while loading much later). `WT_LIST_AGE=<frames>` restores the age rule; a line every 1800 frames reports lists alive. Empty recordings register as valid (empty) lists. TEST ONLY: `WT_LIST_FINALIZE=0`, `WT_FRONTLOG=<frame>` (game-side FRV / FRD / FRC lines).
- `nvn_vk_draw.c` [mpj] TEST ONLY: `MPJ_SKIP_DRAW=<a>-<b>`, `DLV` bind lines, DLX index-range check (`OVER`).
- `nvn_vk_draw.c` [mpj] GPU timestamps (ReportCounter TIMESTAMP): `gpu_ts_ns` makes timestamps within a replayed frame 1 us apart (the host clock at replay made the game's dynamic resolution drop to its minimum); `MPJ_GPU_TS=host` restores the old values.
- `nvn_vk_draw.c` [mpj] `index_extent`: 1024 cached answers by hash (was 16 in turn), and a "no" kept 600 frames (nvn_stub_buffer_of walks every NVN object: 24 ms/frame in Kaboom Training). TEST ONLY: `MPJ_OPTIME=1` (render-thread time per command type, and the steps of DrawIndirect).
- `nvn_vk_draw.c` [mpj] feedback textures: when a pass starts sampling an image that is also its target and the image is already GENERAL, a GENERAL->GENERAL barrier first (a blur chain writing mip k+1 from mip k pass after pass read black: no barrier made the earlier pass's writes visible). Counter printed every 600 frames.
- `gfx_options.c` [mpj] texture_lod_bias default 0 (Witch Time: -1): Vulkan applies the sampler bias to explicit levels (textureLod) as well; the game's menu blur reads exact levels.
- `nvn_vk_draw.c` [mpj] TEST ONLY: RenderDoc in-app capture on F9 / MPJ_RDOC_FRAME (graphics/third_party/renderdoc_app.h).
