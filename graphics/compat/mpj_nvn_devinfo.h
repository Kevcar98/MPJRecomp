/* SPDX-License-Identifier: GPL-3.0-or-later
 * [mpj] nvnDeviceGetInteger's fixed answers, read from the player's sdk at start (nvn_devinfo.c). */
#ifndef MPJ_NVN_DEVINFO_H
#define MPJ_NVN_DEVINFO_H
#include <stdint.h>
#define NVN_DEVINFO_MAX 256
extern int mpj_nvn_devinfo_sdk[NVN_DEVINFO_MAX];  /* -1 = the sdk reads its live device for this pname */
extern int mpj_nvn_devinfo_count;                 /* 0 until read (or when the sdk's switch was not recognised) */
int mpj_nvn_devinfo_read(uint64_t get_integer);   /* guest address of nvnDeviceGetInteger; 0 = read */
#endif
