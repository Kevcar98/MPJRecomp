/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::time on the PC clock and time zone (NOTES > M6 design).
 * PosixTime = s64 seconds since 1970 UTC. CalendarTime = {s16 year; s8 month, day, hour, minute, second; pad} (8 bytes).
 * CalendarAdditionalInfo = {s32 dayOfWeek; s32 dayOfYear; char name[8]; bool isDst; s32 utcOffsetSeconds} (24 bytes). */
#include <windows.h>
#include <string.h>
#include <time.h>
#include "mpjrt.h"
#include "hle.h"

#define A(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(uint32_t)(v))
#define CLOCK_UNAVAILABLE 0xD474u         /* time 116-0106: network clock not available (UNVERIFIED code) */

static void ok(Ctx *c) { RET(0); }
static void none(Ctx *c) { (void)c; }
static void put(uint64_t a, const void *p, size_t n) { memcpy((void *)(uintptr_t)a, p, n); }

static void IsInitialized(Ctx *c) { c->x[0] = 1; }
static void clock_now(Ctx *c) {                    /* (PosixTime *out) */
    int64_t t = (int64_t)time(NULL);
    put(A(0), &t, 8);
    RET(0);
}
static void GetDeviceLocationName(Ctx *c) {             /* (LocationName *out): char[0x24] */
    char name[0x24] = "MPJ/Local";                       /* our marker: the PC's own time zone */
    put(A(0), name, sizeof name);
    RET(0);
}
static void LoadTimeZoneRule(Ctx *c) {                  /* (TimeZoneRule *out, const LocationName &): marker only */
    put(A(0), "MPJTZ\0\0", 8);
    RET(0);
}
static void ToCalendarTime(Ctx *c) {                    /* (CalendarTime *out, CalendarAdditionalInfo *add, const PosixTime &) */
    time_t t;
    int64_t p;
    memcpy(&p, (void *)(uintptr_t)A(2), 8);
    t = (time_t)p;
    struct tm lt;
    if (localtime_s(&lt, &t)) { RET(0xD474u); return; }
    uint8_t cal[8] = {0};
    int16_t year = (int16_t)(lt.tm_year + 1900);
    memcpy(cal, &year, 2);
    cal[2] = (uint8_t)(lt.tm_mon + 1); cal[3] = (uint8_t)lt.tm_mday;
    cal[4] = (uint8_t)lt.tm_hour; cal[5] = (uint8_t)lt.tm_min; cal[6] = (uint8_t)lt.tm_sec;
    put(A(0), cal, 8);
    if (A(1)) {
        uint8_t add[24] = {0};
        int32_t dow = lt.tm_wday, doy = lt.tm_yday, off;
        TIME_ZONE_INFORMATION tz;
        DWORD k = GetTimeZoneInformation(&tz);
        off = -(int32_t)(tz.Bias + (k == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : tz.StandardBias)) * 60;
        memcpy(add, &dow, 4); memcpy(add + 4, &doy, 4);
        memcpy(add + 8, lt.tm_isdst > 0 ? "DST" : "STD", 4);
        add[16] = lt.tm_isdst > 0;
        memcpy(add + 20, &off, 4);
        put(A(1), add, 24);
    }
    RET(0);
}
static void ToPosixTimeFromUtc(Ctx *c) {                /* PosixTime (const CalendarTime &): returned in x0 */
    const uint8_t *cal = (const uint8_t *)(uintptr_t)A(0);
    int16_t year;
    memcpy(&year, cal, 2);
    struct tm t = {0};
    t.tm_year = year - 1900; t.tm_mon = cal[2] - 1; t.tm_mday = cal[3];
    t.tm_hour = cal[4]; t.tm_min = cal[5]; t.tm_sec = cal[6];
    c->x[0] = (uint64_t)(int64_t)_mkgmtime(&t);
}
/* AsyncEnsureNetworkClockAvailabilityTask (NPLN asks for it once the network is up, MPJ_NIFM_FAKE): the task is done at
 * once. GetFinishEvent returns an nn::os::SystemEventType that is already signalled; it lives in host memory (guest
 * addresses are host addresses here), one per task object. The SDK's own GetFinishEvent returned the task's member,
 * never initialised (abort in nn::os::InitializeMultiWaitHolder from nn::async::Await). */
static struct { uint64_t task; _Alignas(16) uint8_t ev[0x100]; } g_task_ev[8];
static SRWLOCK g_task_lock = SRWLOCK_INIT;
static void task_finish_event(Ctx *c) {
    uint64_t task = A(0), a;
    AcquireSRWLockExclusive(&g_task_lock);
    int i = 0, fresh = 0;
    while (i < 8 && g_task_ev[i].task && g_task_ev[i].task != task) i++;
    if (i == 8) i = 0;
    if (g_task_ev[i].task != task) { g_task_ev[i].task = task; memset(g_task_ev[i].ev, 0, sizeof g_task_ev[i].ev); fresh = 1; }
    uint64_t ev = (uint64_t)(uintptr_t)g_task_ev[i].ev;
    ReleaseSRWLockExclusive(&g_task_lock);
    if (fresh) {
        uint32_t w, r;
        mpj_k_create_event(&w, &r);
        mpj_k_signal_event(w);
        void (*attach)(Ctx *) = mpj_lookup_global("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE", &a)
                                ? mpj_lookup_fn(a) : NULL;
        if (!attach) mpj_fatal(c, "time: nn::os::AttachReadableHandleToSystemEvent not found");
        c->x[0] = ev; c->x[1] = r; c->x[2] = 1; c->x[3] = 0;       /* managed, manual clear: stays signalled */
        attach(c);
        mpj_log("nn::time: AsyncEnsureNetworkClockAvailabilityTask::GetFinishEvent -> a signalled event (task %llx)", (unsigned long long)task);
    }
    c->x[0] = ev;
}
static void task_result(Ctx *c) { RET(mpj_net_fake() ? 0 : CLOCK_UNAVAILABLE); }

#define TM(n) "_ZN2nn4time" n
#define TASK(n) TM("39AsyncEnsureNetworkClockAvailabilityTask") n
const HleEntry hle_time_table[] = {
    {TM("10InitializeEv"), ok},
    {TM("13IsInitializedEv"), IsInitialized},
    {TM("8FinalizeEv"), ok},
    {TM("23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE"), clock_now},
    {TM("26StandardNetworkSystemClock14GetCurrentTimeEPNS0_9PosixTimeE"), clock_now},
    {TM("21GetDeviceLocationNameEPNS0_12LocationNameE"), GetDeviceLocationName},
    {TM("16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE"), LoadTimeZoneRule},
    {TM("14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE"), ToCalendarTime},
    {TM("18ToPosixTimeFromUtcERKNS0_12CalendarTimeE"), ToPosixTimeFromUtc},
    {TASK("C1Ev"), none},
    {TASK("D1Ev"), none},
    {TASK("10InitializeENS_2os14EventClearModeE"), ok},
    {TASK("9StartTaskEv"), ok},
    {TASK("9GetResultEv"), task_result},
    {TASK("14GetFinishEventEv"), task_finish_event},
    {NULL, NULL}
};
