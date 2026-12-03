/* M11 performance pass: the SDK's C library string / memory functions, on the host.
 * The game's copies (sdk, musl-style AArch64 code) run as translated code a byte or a word at a time; the hitch profiler
 * found strlen / memcmp / memcpy / memset among the busiest functions in long frames (NOTES 2026-11-30). Guest pointers
 * are host pointers, so the host's own (vectorised) functions do the same work. Listed in system/hle/overrides.txt;
 * only the sdk defines these (checked over all 143 modules). wcslen is left out: wchar_t is 4 bytes on the console. */
#include <windows.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define PV(a) ((void *)(uintptr_t)(a))
#define PC(a) ((const char *)(uintptr_t)(a))

/* memcpy on overlapping ranges is undefined in C; the guest's copy may have tolerated it, memmove always does */
static void h_memcpy(Ctx *c)  { if (A2) memmove(PV(A0), PV(A1), (size_t)A2); }                       /* returns dst: x0 kept */
static void h_memmove(Ctx *c) { if (A2) memmove(PV(A0), PV(A1), (size_t)A2); }
static void h_memset(Ctx *c)  { if (A2) memset(PV(A0), (int)(A1 & 0xff), (size_t)A2); }
static void h_memcmp(Ctx *c)  { int r = A2 ? memcmp(PV(A0), PV(A1), (size_t)A2) : 0; A0 = (uint64_t)(int64_t)r; }
static void h_memchr(Ctx *c)  { const void *p = A2 ? memchr(PV(A0), (int)(A1 & 0xff), (size_t)A2) : NULL; A0 = (uint64_t)(uintptr_t)p; }
static void h_strlen(Ctx *c)  { A0 = (uint64_t)strlen(PC(A0)); }
static void h_strnlen(Ctx *c) { A0 = (uint64_t)strnlen(PC(A0), (size_t)A1); }
static void h_strcmp(Ctx *c)  { A0 = (uint64_t)(int64_t)strcmp(PC(A0), PC(A1)); }
static void h_strncmp(Ctx *c) { A0 = (uint64_t)(int64_t)(A2 ? strncmp(PC(A0), PC(A1), (size_t)A2) : 0); }
static void h_strchr(Ctx *c)  { A0 = (uint64_t)(uintptr_t)strchr(PC(A0), (int)(A1 & 0xff)); }
static void h_strcpy(Ctx *c)  { strcpy((char *)PV(A0), PC(A1)); }                                    /* returns dst */
static void h_strncpy(Ctx *c) { if (A2) strncpy((char *)PV(A0), PC(A1), (size_t)A2); }             /* returns dst */

const HleEntry hle_libc_table[] = {
    {"memcpy", h_memcpy}, {"memmove", h_memmove}, {"memset", h_memset}, {"memcmp", h_memcmp}, {"bcmp", h_memcmp},
    {"memchr", h_memchr}, {"strlen", h_strlen}, {"strnlen", h_strnlen}, {"strcmp", h_strcmp}, {"strncmp", h_strncmp},
    {"strchr", h_strchr}, {"strcpy", h_strcpy}, {"strncpy", h_strncpy},
    {NULL, NULL}
};
