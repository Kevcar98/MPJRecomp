/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of input/hid.c with a test pad (no hardware, no SDL): the handlers as the game calls them.
 * Run: mpj_hid_test.exe (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"
#include "nnpad.h"

__declspec(dllimport) int mpj_hid_fake;
__declspec(dllimport) NnPadState mpj_hid_fake_state;
__declspec(dllimport) HleFn mpj_input_handler(const char *name);

static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static Ctx c;
static uint64_t call(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    HleFn f = mpj_input_handler(name);
    if (!f) { printf("FAIL: no handler %s\n", name); failures++; return 0; }
    memset(&c, 0, sizeof c);
    c.x[0] = a0; c.x[1] = a1; c.x[2] = a2; c.x[3] = a3;
    f(&c);
    return c.x[0];
}
#define U(p) ((uint64_t)(uintptr_t)(p))
#define H(n) "_ZN2nn3hid" n

int main(void) {
    char tmp[MAX_PATH], work[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_hid_test_%lu", tmp, GetCurrentProcessId());
    CreateDirectoryA(work, NULL);
    mpj_log_open(work);
    mpj_work_dir = work;
    mpj_hid_fake = 1;
    uint32_t no1 = 0, no2 = 1, no5 = 4, handheld = 0x20;

    call(H("14InitializeNpadEv"), 0, 0, 0, 0);
    CHECK((uint32_t)call(H("15GetNpadStyleSetERKj"), U(&no1), 0, 0, 0) == 1, "player 1: style FullKey (Pro Controller)");
    CHECK((uint32_t)call(H("15GetNpadStyleSetERKj"), U(&no2), 0, 0, 0) == 0, "player 2: nothing connected");

    /* npad state: A held, left stick fully right */
    mpj_hid_fake_state.buttons = 1u << 0;
    mpj_hid_fake_state.lx = 32767;
    uint8_t st[0x28], st2[0x28];
    call(H("12GetNpadStateEPNS0_16NpadFullKeyStateERKj"), U(st), U(&no1), 0, 0);
    call(H("12GetNpadStateEPNS0_16NpadFullKeyStateERKj"), U(st2), U(&no1), 0, 0);
    uint64_t s1, s2, b; int32_t lx; uint32_t attr;
    memcpy(&s1, st, 8); memcpy(&s2, st2, 8); memcpy(&b, st + 8, 8); memcpy(&lx, st + 0x10, 4); memcpy(&attr, st + 0x20, 4);
    CHECK(s2 > s1, "sampling number increases");
    CHECK((b & 1) && (b & (1u << 18)), "A held, stick-right bit set");
    CHECK(lx == 32767 && (attr & 1), "stick x and attribute connected");
    call(H("12GetNpadStateEPNS0_17NpadHandheldStateERKj"), U(st), U(&handheld), 0, 0);
    memcpy(&b, st + 8, 8);
    CHECK(b & 1, "handheld state answers player 1's pad");
    call(H("12GetNpadStateEPNS0_16NpadFullKeyStateERKj"), U(st), U(&no2), 0, 0);
    memcpy(&b, st + 8, 8); memcpy(&attr, st + 0x20, 4);
    CHECK(b == 0 && attr == 0, "player 2: empty state, not connected");

    uint32_t col[2][2];
    CHECK(call(H("22GetNpadControllerColorEPNS0_19NpadControllerColorES2_RKj"), U(col[0]), U(col[1]), U(&no1), 0) == 0 &&
          col[0][0] == 0xFF2D2D2Du && col[0][1] == 0xFFE6E6E6u, "Pro Controller colours");
    CHECK(call(H("22GetNpadControllerColorEPNS0_19NpadControllerColorES2_RKj"), U(col[0]), U(col[1]), U(&no5), 0) != 0,
          "colour of an unconnected player = error");

    call(H("18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE"), 1, 0, 0, 0);
    CHECK(call(H("18GetNpadJoyHoldTypeEv"), 0, 0, 0, 0) == 1, "hold type remembered");
    call(H("30SetNpadJoyAssignmentModeSingleERKj"), U(&no1), 0, 0, 0);
    CHECK(call(H("20GetNpadJoyAssignmentERKj"), U(&no1), 0, 0, 0) == 1, "single assignment remembered");

    /* six-axis */
    uint32_t sh[4] = {0};
    CHECK(call(H("23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"),
               U(sh), 4, U(&no1), 1) == 1 && (sh[0] & 0xFF) == 3, "one six-axis handle for a Pro Controller");
    CHECK(call(H("23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"),
               U(sh), 4, U(&no1), 1u << 2) == 2, "two handles for dual Joy-Con");
    call(H("18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE"), U(sh), 0, 0, 0);
    uint8_t six[0x60];
    CHECK(call(H("22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE"), U(six), 1, U(sh), 0) == 1,
          "one six-axis record");
    float az, d0, d4, d8; uint32_t sattr;
    memcpy(&az, six + 0x18, 4); memcpy(&d0, six + 0x34, 4); memcpy(&d4, six + 0x44, 4); memcpy(&d8, six + 0x54, 4); memcpy(&sattr, six + 0x58, 4);
    CHECK(az == -1.0f && d0 == 1.0f && d4 == 1.0f && d8 == 1.0f && sattr == 1, "record at rest: gravity -z, identity, connected");
    CHECK(call(H("21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE"), U(sh), 0, 0, 0) == 1, "at rest");

    /* vibration */
    uint32_t vh[2];
    CHECK(call(H("25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"),
               U(vh), 2, U(&no1), 1) == 2, "two vibration devices (left / right motor)");
    float v[4] = {0.5f, 160.0f, 0.25f, 320.0f}, got[4];
    call(H("18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"), U(&vh[1]), U(v), 0, 0);
    call(H("6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE"), U(got), U(&vh[1]), 0, 0);
    CHECK(got[0] == 0.5f && got[2] == 0.25f, "actual vibration value = what was sent");
    uint32_t info[2];
    CHECK(call(H("6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"), U(info), U(&vh[1]), 0, 0) == 0 &&
          info[0] == 1 && info[1] == 2, "device info: actuator, right");

    /* touch, applet, IR camera */
    static uint8_t touch[0x290];
    CHECK(call(H("20GetTouchScreenStatesILm16EEEiPNS0_16TouchScreenStateIXT_EEEi"), U(touch), 1, 0, 0) == 1 &&
          *(uint32_t *)(touch + 8) == 0, "touch: one state, no touches (docked)");
    uint32_t res[2] = {9, 9};
    CHECK(call(H("21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"), U(res), U(st), 0, 0) == 0 &&
          res[0] == 1 && res[1] == 0, "controller applet: 1 player, player 1");
    uint32_t ir = (uint32_t)call("_ZN2nn8irsensor17GetIrCameraHandleERKj", U(&no1), 0, 0, 0);
    CHECK(call("_ZN2nn8irsensor17GetIrCameraStatusERKNS0_14IrCameraHandleE", U(&ir), 0, 0, 0) == 2, "IR camera: unconnected");

    /* M10 A3: button layouts per player (controllers.ini bind_buttons, bind_buttons_p1..p8), on a file of the A2 kind
     * (no per-player keys yet): a new key goes under the existing [general], not into a second [general] */
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\controllers.ini", work);
    FILE *f = fopen(ini, "wb");
    fputs("[general]\r\nbind_buttons = game\r\ninput = both\r\n\r\n[players]\r\nplayer1 = auto\r\n", f);
    fclose(f);
    SetEnvironmentVariableA("WT_CONFIG", ini);
    _putenv_s("WT_CONFIG", ini);
    unsigned char lay[16], got16[16];
    for (int i = 0; i < 16; i++) lay[i] = (unsigned char)i;
    lay[0] = 1; lay[1] = 0;                                 /* A and B changed places */
    CHECK(nnpad_bind_get(0, got16) == 0 && nnpad_bind_get(2, got16) == 0, "per player: none set (every button its own, player 2 as everyone)");
    CHECK(nnpad_bind_set(2, lay) == 1, "player 2's own layout written");
    CHECK(nnpad_bind_get(2, got16) == 1 && got16[0] == 1 && got16[1] == 0 && got16[2] == 2, "player 2's layout read back");
    CHECK(nnpad_bind_get(1, got16) == 0 && nnpad_bind_get(0, got16) == 0, "player 1 and every player unchanged");
    CHECK(nnpad_bind_get(9, got16) == 0 && nnpad_bind_set(-1, lay) == 0, "channel out of range refused");
    size_t n = 0;
    char text[4096] = {0};
    f = fopen(ini, "rb"); if (f) { n = fread(text, 1, sizeof text - 1, f); fclose(f); }
    text[n] = 0;
    int generals = 0;
    for (char *p = text; (p = strstr(p, "[general]")) != NULL; p++) generals++;
    CHECK(strstr(text, "bind_buttons_p2 = B A X Y STICK_L") != NULL && generals == 1 && strstr(text, "[general]\r\nbind_buttons_p2") != NULL,
          "file: bind_buttons_p2 under the one [general]");
    CHECK(nnpad_bind_set(2, NULL) == 1 && nnpad_bind_get(2, got16) == 0, "player 2 back to as everyone");
    f = fopen(ini, "rb"); if (f) { n = fread(text, 1, sizeof text - 1, f); fclose(f); }
    text[n] = 0;
    CHECK(strstr(text, "bind_buttons_p2 = all") != NULL, "file: bind_buttons_p2 = all");
    CHECK(nnpad_bind_set(0, lay) == 1 && nnpad_bind_get(0, got16) == 1 && nnpad_bind_get(2, got16) == 0, "every player's layout set, player 2 still follows it");

    printf("hid_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
