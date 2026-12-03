/* SPDX-License-Identifier: GPL-3.0-or-later
 * IPC services known to sm: (one registration per service file). */
#include "ipc.h"

void mpj_srv_audio_register(void);
void mpj_srv_ro_register(void);

void mpj_services_register(void) {
    mpj_srv_audio_register();
    mpj_srv_ro_register();
}
