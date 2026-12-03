/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::oe (applet / operation environment) from mpj.ini (NOTES > M6 design).
 * OperationMode: 0 Handheld, 1 Console. PerformanceMode: 0 Normal, 1 Boost. FocusState: 1 InFocus.
 * LanguageCode: char[8] returned by value in x0. DisplayVersion: char[16]. */
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define A(n) (c->x[n])

static int docked(void) { return atoi(mpj_ini("docked", "1")) != 0; }
static void none(Ctx *c) { (void)c; }
static void ok(Ctx *c) { c->x[0] = 0; }

static void GetOperationMode(Ctx *c) { c->x[0] = docked() ? 1 : 0; }
static void GetPerformanceMode(Ctx *c) { c->x[0] = docked() ? 1 : 0; }
static void GetCurrentFocusState(Ctx *c) { c->x[0] = 1; }
static void GetDesiredLanguage(Ctx *c) {
    char code[8] = {0};
    strncpy(code, mpj_ini("language", "en-US"), 7);
    uint64_t v;
    memcpy(&v, code, 8);
    c->x[0] = v;
}
static void GetDisplayVersion(Ctx *c) {                 /* (DisplayVersion *out) */
    char v[16] = {0};
    strncpy(v, mpj_ini("display_version", "2.2.0"), 15);
    memcpy((void *)(uintptr_t)A(0), v, 16);
}
/* TimeSpan (nanoseconds) since start: ticks run at 19.2 MHz, so ns = ticks * 625 / 12 */
static void GetProgramTotalActiveTime(Ctx *c) {
    static uint64_t start;
    if (!start) start = mpj_ticks();
    c->x[0] = (uint64_t)((unsigned __int128)(mpj_ticks() - start) * 625 / 12);
}
static void TryPopNotificationMessage(Ctx *c) { c->x[0] = 0; }   /* bool (u32 *): no message */

#define OE(n) "_ZN2nn2oe" n
const HleEntry hle_oe_table[] = {
    {OE("10InitializeEv"), ok},
    {OE("15SetCpuBoostModeENS0_12CpuBoostModeE"), none},
    {OE("16GetOperationModeEv"), GetOperationMode},
    {OE("18GetPerformanceModeEv"), GetPerformanceMode},
    {OE("20GetCurrentFocusStateEv"), GetCurrentFocusState},
    {OE("18GetDesiredLanguageEv"), GetDesiredLanguage},
    {OE("17GetDisplayVersionEPNS0_14DisplayVersionE"), GetDisplayVersion},
    {OE("25GetProgramTotalActiveTimeEv"), GetProgramTotalActiveTime},
    {OE("25TryPopNotificationMessageEPj"), TryPopNotificationMessage},
    {OE("20SetFocusHandlingModeENS0_17FocusHandlingModeE"), none},
    {OE("27SetPerformanceConfigurationENS0_15PerformanceModeEi"), none},
    {OE("28SetResumeNotificationEnabledEb"), none},
    {OE("42SetOperationModeChangedNotificationEnabledEb"), none},
    {OE("44SetPerformanceModeChangedNotificationEnabledEb"), none},
    {OE("31EnterExitRequestHandlingSectionEv"), none},
    {OE("31LeaveExitRequestHandlingSectionEv"), none},
    {NULL, NULL}
};
