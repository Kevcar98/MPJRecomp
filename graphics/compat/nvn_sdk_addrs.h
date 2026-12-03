/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] Offsets inside OUR sdk (SDK 17.5.9) that graphics/wt/nvn_sdk.c needs. Witch Time generates them from the player's
 * sdk with a tool; here graphics/compat/nvn_sdk_mpj.c finds them at start-up. 0 = not found yet: nvn_sdk.c then stops
 * with a report (its structure layouts are those of NVN 13.3.2 and must be checked for 17.5.9 first). */
#ifndef NVN_SDK_ADDRS_H
#define NVN_SDK_ADDRS_H
extern unsigned long long mpj_sdka[15];
#define SDKA_chip_descriptor                      mpj_sdka[0]
#define SDKA_format_count                         mpj_sdka[1]
#define SDKA_format_table                         mpj_sdka[2]
#define SDKA_nvnTextureBuilderGetRawStorageClass  mpj_sdka[3]
#define SDKA_nvnTextureBuilderGetSparseTileLayout mpj_sdka[4]
#define SDKA_nvnTextureBuilderGetStorageAlignment mpj_sdka[5]
#define SDKA_nvnTextureBuilderGetStorageClass     mpj_sdka[6]
#define SDKA_nvnTextureBuilderGetStorageSize      mpj_sdka[7]
#define SDKA_nvnTextureGetRawStorageClass         mpj_sdka[8]
#define SDKA_nvnTextureGetSparseTileLayout        mpj_sdka[9]
#define SDKA_nvnTextureGetStorageClass            mpj_sdka[10]
#define SDKA_nvnTextureGetStorageSize             mpj_sdka[11]
#define SDKA_texture_layout                       mpj_sdka[12]
#define SDKA_vt_hal_gm200                         mpj_sdka[13]
#define SDKA_vt_nvgpu_device                      mpj_sdka[14]
#endif
