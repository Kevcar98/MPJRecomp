/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::err::ShowError (logged, the game continues) and nn::pctl (NOTES > M6 design); nn::prepo play reports (accepted and
 * dropped); nn::ngc's profanity filter
 * (NOTES > M8b design: Initialize succeeds without the ngc:u service, Finalize has nothing to close). The other nn::err functions the
 * game imports (ErrorResultVariant helpers, NplnContext) are plain data code and stay lifted. */
#include <windows.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

/* Result = module (9 bits) | description << 9: shown as the console's error code 2xxx-yyyy */
static void log_result(const char *what, uint32_t r) {
    mpj_log_to("errors.log", "%s: result 0x%x = %04u-%04u", what, r, 2000 + (r & 0x1FF), (r >> 9) & 0x1FFF);
    mpj_log("game shows an error: result 0x%x (%04u-%04u), see run/errors.log", r, 2000 + (r & 0x1FF), (r >> 9) & 0x1FFF);
}
static void ShowErrorResult(Ctx *c) { log_result("nn::err::ShowError(Result)", (uint32_t)c->x[0]); { static volatile LONG bt; if (InterlockedIncrement(&bt) <= 3) mpj_log_backtrace(c); } }
static void ShowErrorVariant(Ctx *c) {                  /* (const ErrorResultVariant &): first word holds the state */
    uint32_t w[4];
    memcpy(w, (void *)(uintptr_t)c->x[0], sizeof w);
    mpj_log_to("errors.log", "nn::err::ShowError(ErrorResultVariant): words %08x %08x %08x %08x", w[0], w[1], w[2], w[3]);
    mpj_log("game shows an error (ErrorResultVariant), see run/errors.log");
}
static void true_(Ctx *c) { c->x[0] = 1; }

static void ngc_initialize(Ctx *c) {                   /* ProfanityFilter::Initialize(void *work, size_t, bool) -> Result */
    mpj_log_to("hle.log", "nn::ngc::ProfanityFilter::Initialize: no ngc:u service, nothing is filtered");
    c->x[0] = 0;
}
static void ngc_finalize(Ctx *c) { (void)c; }
/* the checks themselves would ask ngc:u too (the game aborted on the failed Result after the name entry, NOTES
 * 2026-11-24): nothing is filtered. MaskProfanityWordsInText(this, int *outMasked, text, patterns): 0 words masked,
 * text unchanged. CheckProfanityWords(this, Bit32 *results, patterns, words, count): no word flagged. */
static void ngc_mask(Ctx *c) {
    if (c->x[1]) { int32_t z = 0; memcpy((void *)(uintptr_t)c->x[1], &z, 4); }
    c->x[0] = 0;
}
static void ngc_check(Ctx *c) {
    if (c->x[1] && c->x[4] < 0x100000) memset((void *)(uintptr_t)c->x[1], 0, (size_t)c->x[4] * 4);
    c->x[0] = 0;
}

/* nn::friends without the friend:u service (the engine's network connect job initialises it, NOTES online): no friends,
 * play history accepted and dropped, the friend applets show nothing, invitations and friend requests are refused
 * (FRIENDS_UNAVAILABLE, an UNVERIFIED friends-module code). Friend::Friend / GetAccountId stay the SDK's own (no service). */
#define FRIENDS_UNAVAILABLE ((1u << 9) | 121u)
static void friends_ok(Ctx *c) { c->x[0] = 0; }
static void friends_refused(Ctx *c) { mpj_log("nn::friends: %s refused (no friends service)", mpj_hostfn_current_name()); c->x[0] = FRIENDS_UNAVAILABLE; }
static void friends_list_empty(Ctx *c) { int32_t z = 0; if (c->x[0]) memcpy((void *)(uintptr_t)c->x[0], &z, 4); c->x[0] = 0; }   /* GetFriendList(int *count, ...) */
static void friends_history_key(Ctx *c) { if (c->x[0]) memset((void *)(uintptr_t)c->x[0], 0, 0x40); c->x[0] = 0; }   /* (PlayHistoryRegistrationKey * (0x40, UNVERIFIED size), const Uid &, bool) */

/* nn::friends::TryPopFriendInvitationNotificationInfo(Uid *, size_t *, void *, size_t) -> bool: invitations arrive through the
 * applet manager's storage channel (nn::am, not set up here: online play is out of scope) -> never one (false) */
static void friends_no_invitation(Ctx *c) {
    if (c->x[1]) { uint64_t z = 0; memcpy((void *)(uintptr_t)c->x[1], &z, 8); }
    c->x[0] = 0;
}

/* nn::prepo play reports (telemetry for Nintendo, sent through the prepo:u service): accepted and dropped. The game builds a
 * report with the plain-data PlayReport methods (lifted) and hands it over with Save / Save(Uid), the only calls of the
 * library that reach the service (owner decision 2026-11-20: API level, accept + drop). Counted in run/hle.log. */
static void prepo_save(Ctx *c) {
    static volatile LONG n;
    LONG k = InterlockedIncrement(&n);
    if (k == 1 || (k & (k - 1)) == 0) mpj_log_to("hle.log", "nn::prepo::PlayReport::Save: report %ld accepted and dropped (no telemetry)", (long)k);
    c->x[0] = 0;
}

/* nn::settings language codes without the "set" service (Pia's initialise compares languages, NOTES online): the
 * Language enum -> its LanguageCode (char[8]), SwitchBrew's table (UNVERIFIED against this SDK beyond index 11). */
static const char *const k_lang[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW",
                                     "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
static void lang_code(uint8_t out[8], uint32_t lang) {
    memset(out, 0, 8);
    if (lang < sizeof k_lang / sizeof *k_lang) memcpy(out, k_lang[lang], strlen(k_lang[lang]));
}
static void settings_make_language_code(Ctx *c) {       /* detail::MakeLanguageCode(LanguageCode *, Language) */
    uint8_t code[8]; lang_code(code, (uint32_t)c->x[1]);
    if (c->x[0]) memcpy((void *)(uintptr_t)c->x[0], code, 8);
}
static void settings_language_eq(Ctx *c) {              /* operator==(const Language &, const LanguageCode &) -> bool */
    uint32_t lang = 0; uint8_t code[8], other[8] = {0};
    if (c->x[0]) memcpy(&lang, (void *)(uintptr_t)c->x[0], 4);
    if (c->x[1]) memcpy(other, (void *)(uintptr_t)c->x[1], 8);
    lang_code(code, lang);
    c->x[0] = memcmp(code, other, 8) == 0;
}

const HleEntry hle_misc_table[] = {
    {"_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE", settings_language_eq},
    {"_ZN2nn8settings6detail16MakeLanguageCodeEPNS0_12LanguageCodeENS0_8LanguageE", settings_make_language_code},
    {"_ZN2nn5prepo10PlayReport4SaveEv", prepo_save},
    {"_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE", prepo_save},
    {"_ZN2nn7friends10InitializeEv", friends_ok},
    {"_ZN2nn7friends13GetFriendListEPiPNS0_6FriendERKNS_7account3UidEiiRKNS0_12FriendFilterE", friends_list_empty},
    {"_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEiiRKNS0_12FriendFilterE", friends_list_empty},
    {"_ZN2nn7friends14AddPlayHistoryERKNS_7account3UidERKNS0_26PlayHistoryRegistrationKeyERKNS0_15InAppScreenNameESA_", friends_ok},
    {"_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb", friends_history_key},
    {"_ZN2nn7friends14ShowFriendListERKNS_7account3UidE", friends_ok},
    {"_ZN2nn7friends18ShowUserDetailInfoERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", friends_ok},
    {"_ZN2nn7friends19ShowBlockedUserListERKNS_7account3UidE", friends_ok},
    {"_ZN2nn7friends29ShowReceivedFriendRequestListERKNS_7account3UidE", friends_ok},
    {"_ZN2nn7friends33ShowMethodsOfSendingFriendRequestERKNS_7account3UidE", friends_ok},
    {"_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", friends_refused},
    {"_ZN2nn7friends23StartFacedFriendRequestERKNS_7account3UidE", friends_refused},
    {"_ZN2nn7friends25StartSendingFriendRequestERKNS_7account3UidERKNS1_23NetworkServiceAccountIdERKNS0_15InAppScreenNameESA_", friends_refused},
    {"_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", friends_refused},
    {"_ZN2nn7friends38TryPopFriendInvitationNotificationInfoEPNS_7account3UidEPmPvm", friends_no_invitation},
    {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb", ngc_initialize},
    {"_ZN2nn3ngc15ProfanityFilter8FinalizeEv", ngc_finalize},
    {"_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", ngc_initialize},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", ngc_mask},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", ngc_check},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", ngc_check},
    {"_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", ngc_check},
    {"_ZN2nn3err9ShowErrorENS_6ResultE", ShowErrorResult},
    {"_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", ShowErrorVariant},
    {"_ZN2nn4pctl28IsFreeCommunicationAvailableEv", true_},
    {NULL, NULL}
};
