/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::account: one local user, offline (NOTES > M6 design). Layouts: Uid = 16 bytes, UserHandle = 24 bytes,
 * Nickname = 33 bytes UTF-8 (as ssbu-recomp runtime/nnfs.c uses them). */
#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include "mpjrt.h"
#include "hle.h"
#include "profile_jpeg.h"

#define A(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(uint32_t)(v))
#define NSA_UNAVAILABLE 0x1907cu          /* account 124-0200: no usable network service account (offline) */
#define NO_PROFILE_IMAGE 0xC87Cu          /* account 124-0100: UNVERIFIED code, "no profile image" */

static const uint64_t uid[2] = {0x4d504a5265636f6dull, 0x0123456789abcdefull};      /* both halves non-zero, as a real 128-bit Uid (with {1, 0} the game took no user: NOTES > save data) */

static void put(uint64_t a, const void *p, size_t n) { memcpy((void *)(uintptr_t)a, p, n); }
/* MPJ_NET_INSTANCE=n > 0 (a second copy on this PC, A' step 3): its own user. Two copies with the same Uid are one
 * player to the game: the host menu's receive handler (in the menu module) refuses a join request whose player Uid is
 * already in the room (reply 2 -> the guest leaves). Instance 0 / normal play keep the Uid above. */
static void put_uid(uint64_t a) {
    uint64_t u[2] = {uid[0], uid[1]};
    const char *e = getenv("MPJ_NET_INSTANCE");
    int inst = e ? atoi(e) : 0;
    if (inst > 0 && !getenv("MPJ_UID_SAME")) u[1] ^= (uint64_t)inst << 56;   /* MPJ_UID_SAME=1: test, every copy the same Uid (as two PCs) */
    put(a, u, 16);
}
static void put_handle(uint64_t a) { uint64_t h[3] = {1, 0, 0}; put(a, h, 24); }
static void put_bool(uint64_t a, int v) { uint8_t b = (uint8_t)v; put(a, &b, 1); }

static void ok(Ctx *c) { RET(0); }
static void none(Ctx *c) { (void)c; }

static void GetNickname(Ctx *c) { if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::GetNickname (x0 %llx x1 %llx x2 %llx)", (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]);                       /* (Nickname *out, const Uid &) */
    char name[33] = {0};
    const char *n = mpj_ini("nickname", "Player");
    size_t len = strlen(n);
    if (len > 32) { len = 32; while (len && ((unsigned char)n[len] & 0xC0) == 0x80) len--; }   /* cut between characters */
    memcpy(name, n, len);
    put(A(0), name, 33);
    RET(0);
}
/* (int *count, UserHandle *out, int max): the users the system opened for the application and pushed to it. A normal launch
 * pushes none: the user picked at start comes through TryOpenPreselectedUser. The game's account module (nn::bezel) only
 * takes its boot account on that path; with one user popped here it took none, and the save data was never mounted
 * (NOTES > save data, 2026-11-20). */
static void PopOpenUsers(Ctx *c) {
    if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::PopOpenUsers (max %d): none", (int)A(2));
    int32_t n = 0;
    put(A(0), &n, 4);
    RET(0);
}
static void ListQualifiedUsers(Ctx *c) { if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::ListQualifiedUsers (x0 %llx x1 %llx x2 %llx)", (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]);                /* (int *count, Uid *out, int max) */
    int32_t n = (int32_t)A(2) > 0;
    put(A(0), &n, 4);
    if (n) put_uid(A(1));
    RET(0);
}
static void GetUserExistence(Ctx *c) { put_bool(A(0), 1); RET(0); }          /* (bool *, const Uid &) */
static void LoadProfileImage(Ctx *c) {                  /* (size_t *size, void *buf, size_t bufsize, const Uid &) */
    /* a stand-in picture (profile_jpeg.h): with "no image" the game's account module (nn::bezel) left the user invalid and
     * never mounted the save data (NOTES > save data) */
    uint64_t n = sizeof k_profile_jpeg;
    put(A(0), &n, 8);
    if (A(1) && A(2) >= n) put(A(1), k_profile_jpeg, n);
    mpj_log_to("hle.log", "nn::account::LoadProfileImage: stand-in picture (%llu bytes, buffer %llu)", (unsigned long long)n, (unsigned long long)A(2));
    RET(0);
}
static void ShowUserSelector(Ctx *c) { put_uid(A(0)); RET(0); }              /* (Uid *out, const UserSelectionSettings &) */
static void TryOpenPreselectedUser(Ctx *c) { if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::TryOpenPreselectedUser (x0 %llx x1 %llx x2 %llx)", (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]); put_handle(A(0)); c->x[0] = 1; } /* bool (UserHandle *out) */
static void OpenUser(Ctx *c) { if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::OpenUser (x0 %llx x1 %llx x2 %llx)", (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]); put_handle(A(0)); RET(0); }                   /* (UserHandle *out, const Uid &) */
static void GetUserId(Ctx *c) { if (getenv("MPJ_WATCH")) mpj_log_to("watch.log", "  host nn::account::GetUserId (x0 %llx x1 %llx x2 %llx)", (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2]); put_uid(A(0)); RET(0); }                     /* (Uid *out, const UserHandle &) */
/* Network service account: unavailable (offline), or with MPJ_NIFM_FAKE=1 (online research, NOTES > "Online between two
 * copies") answered here: available, an id made from this PC's name, a dummy id token that is never sent anywhere. */
static uint64_t nsa_id(void) {
    char pc[64] = "pc"; DWORD n = sizeof pc; GetComputerNameA(pc, &n);
    uint64_t h = 1469598103934665603ull;
    for (const char *p = pc; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ull;
    return h | 1;
}
static void out_false_ok(Ctx *c) {                     /* IsNetworkServiceAccountAvailable(bool *, const UserHandle &) */
    put_bool(A(0), mpj_net_fake());
    if (mpj_net_fake()) mpj_log("nn::account: IsNetworkServiceAccountAvailable(%llx, %llx) -> 1 (MPJ_NIFM_FAKE)", (unsigned long long)A(0), (unsigned long long)A(1));
    RET(0);
}
static void nsa_ensure(Ctx *c) { if (mpj_net_fake()) { mpj_log("nn::account: EnsureNetworkServiceAccountAvailable -> ok (MPJ_NIFM_FAKE)"); RET(0); } else RET(NSA_UNAVAILABLE); }
static void nsa_get_id(Ctx *c) {                         /* (NetworkServiceAccountId *, const UserHandle &) */
    if (!mpj_net_fake()) { RET(NSA_UNAVAILABLE); return; }
    uint64_t id = nsa_id(); put(A(0), &id, 8);
    mpj_log("nn::account: GetNetworkServiceAccountId -> %016llx (MPJ_NIFM_FAKE, from this PC's name)", (unsigned long long)id);
    RET(0);
}
static void nsa_token(Ctx *c) {                          /* LoadNetworkServiceAccountIdTokenCache(size_t *, char *, size_t, const UserHandle &) */
    if (!mpj_net_fake()) { RET(NSA_UNAVAILABLE); return; }
    static const char tok[] = "mpj.local.token";
    uint64_t n = sizeof tok - 1; put(A(0), &n, 8);
    if (A(1) && A(2) >= n) put(A(1), tok, n);
    mpj_log("nn::account: LoadNetworkServiceAccountIdTokenCache -> dummy token (MPJ_NIFM_FAKE, buffer %llu)", (unsigned long long)A(2));
    RET(0);
}
static void async_result(Ctx *c) { if (mpj_net_fake()) mpj_log("nn::account: AsyncContext::GetResult -> 0 (MPJ_NIFM_FAKE)"); RET(mpj_net_fake() ? 0 : NSA_UNAVAILABLE); }
/* Result AsyncContext::GetSystemEvent(this, nn::os::SystemEvent *): an event that is already signalled (the request is done at
 * once). The SDK's own version calls into the account service object, which does not exist here (the MPJ_NIFM_FAKE boot
 * crash, NOTES 2026-11-25). The SystemEventType is taken to sit at the start of nn::os::SystemEvent (UNVERIFIED). */
static void async_event(Ctx *c) {
    uint64_t ev = A(1), a;
    uint32_t w, r;
    mpj_k_create_event(&w, &r);
    mpj_k_signal_event(w);
    void (*attach)(Ctx *) = mpj_lookup_global("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE", &a)
                            ? mpj_lookup_fn(a) : NULL;
    if (!attach) mpj_fatal(c, "account: nn::os::AttachReadableHandleToSystemEvent not found");
    c->x[0] = ev; c->x[1] = r; c->x[2] = 1; c->x[3] = 0;       /* managed, manual clear: stays signalled */
    attach(c);
    RET(0);                                                     /* nn::Result: the game aborts on anything else */
    mpj_log("nn::account: AsyncContext::GetSystemEvent -> a signalled event");
}
static void HasDone(Ctx *c) { put_bool(A(1), 1); RET(0); }                   /* AsyncContext::HasDone(this, bool *) */
static void returns_this(Ctx *c) { (void)c; }                                /* AsyncContext::operator=(&&): x0 = this */

#define AC(n) "_ZN2nn7account" n
const HleEntry hle_account_table[] = {
    {AC("10InitializeEv"), ok},
    {AC("11GetNicknameEPNS0_8NicknameERKNS0_3UidE"), GetNickname},
    {AC("12PopOpenUsersEPiPNS0_10UserHandleEi"), PopOpenUsers},
    {AC("18ListQualifiedUsersEPiPNS0_3UidEi"), ListQualifiedUsers},
    {AC("16GetUserExistenceEPbRKNS0_3UidE"), GetUserExistence},
    {AC("16LoadProfileImageEPmPvmRKNS0_3UidE"), LoadProfileImage},
    {AC("16ShowUserSelectorEPNS0_3UidERKNS0_21UserSelectionSettingsE"), ShowUserSelector},
    {AC("22TryOpenPreselectedUserEPNS0_10UserHandleE"), TryOpenPreselectedUser},
    {AC("8OpenUserEPNS0_10UserHandleERKNS0_3UidE"), OpenUser},
    {AC("9CloseUserERKNS0_10UserHandleE"), none},
    {AC("9GetUserIdEPNS0_3UidERKNS0_10UserHandleE"), GetUserId},
    {AC("32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE"), out_false_ok},
    {AC("36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE"), nsa_ensure},
    {AC("26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE"), nsa_get_id},
    {AC("37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE"), nsa_token},
    {AC("44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE"), ok},
    {AC("12AsyncContextC1Ev"), none},
    {AC("12AsyncContextD1Ev"), none},
    {AC("12AsyncContextaSEOS1_"), returns_this},
    {AC("12AsyncContext7HasDoneEPb"), HasDone},
    {AC("12AsyncContext9GetResultEv"), async_result},
    {AC("12AsyncContext14GetSystemEventEPNS_2os11SystemEventE"), async_event},
    {AC("12AsyncContext6CancelEv"), ok},
    {NULL, NULL}
};
