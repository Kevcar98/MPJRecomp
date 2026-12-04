/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host handlers for nn:: functions, registered by symbol name. A handler replaces the lifted SDK function for
 *   - PLT calls from other modules (dispatch.c, mpj_host_import),
 *   - calls through a function pointer to the provider's address (call_indirect),
 *   - direct calls inside the SDK: the lifter emits mpj_override(c, addr) for every name in
 *     system/hle/overrides.txt (emit copies it to <work>/gen/overrides.txt; checked at start).
 * NOTES > M4 design: handlers are added where the lifted SDK reaches the kernel or a system service. */
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

/* ---------------------------------------------------------------- handlers */

/* nn::lm::Initialize(): connect to the log manager service. No service here: guest log output is captured
 * at svcOutputDebugString / nn::diag instead. */
static void h_lm_Initialize(Ctx *c) {
    mpj_log_to("hle.log", "nn::lm::Initialize: no log service (skipped)");
    c->x[0] = 0;
}

/* Service initialisers run by nninitInitializeSdkModule: no service exists, so they are skipped (logged). */
#define SKIP(fn, what) static void fn(Ctx *c) { mpj_log_to("hle.log", "%s: no service (skipped)", what); c->x[0] = 0; }
SKIP(h_aoc_Initialize, "nn::aoc::Initialize")
SKIP(h_err_InitializeContextWriterApi, "nn::err::InitializeContextWriterApi")
SKIP(h_fs_InitializeForApplication, "nn::fs::InitializeForApplication")
SKIP(h_pctl_Initialize, "nn::pctl::Initialize")
SKIP(h_nntimeStartup, "nntimeStartup")

/* bool nn::fs::detail::IsEnabledAccessLog(unsigned int): fs access logging is off. */
static void h_fs_IsEnabledAccessLog(Ctx *c) { c->x[0] = 0; }

/* void nn::crypto::GenerateCryptographicallyRandomBytes(void *buf, size_t size): csrng service -> host RNG. */
static void h_crypto_GenerateCryptographicallyRandomBytes(Ctx *c) {
    uint8_t *p = (uint8_t *)(uintptr_t)c->x[0];
    uint64_t n = c->x[1];
    while (n) {
        ULONG k = n > 0x10000000 ? 0x10000000 : (ULONG)n;
        if (BCryptGenRandom(NULL, p, k, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
            mpj_fatal(c, "BCryptGenRandom failed");
        p += k; n -= k;
    }
}

/* ---------------------------------------------------------------- table */
void mpj_fiber_dispatch(Ctx *c);     /* fiber.c */
static const HleEntry core_table[] = {
    {"_ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_", mpj_fiber_dispatch},
    {"_ZN2nn2lm10InitializeEv", h_lm_Initialize},
    {"_ZN2nn3aoc10InitializeEv", h_aoc_Initialize},
    {"_ZN2nn3err26InitializeContextWriterApiEv", h_err_InitializeContextWriterApi},
    {"_ZN2nn2fs24InitializeForApplicationEv", h_fs_InitializeForApplication},
    {"_ZN2nn4pctl10InitializeEv", h_pctl_Initialize},
    {"nntimeStartup", h_nntimeStartup},
    {"_ZN2nn2fs6detail18IsEnabledAccessLogEj", h_fs_IsEnabledAccessLog},
    {"_ZN2nn6crypto36GenerateCryptographicallyRandomBytesEPvm", h_crypto_GenerateCryptographicallyRandomBytes},
    {NULL, NULL}
};

static const HleEntry *const tables[] = {core_table, hle_fs_table, hle_account_table, hle_time_table, hle_oe_table,
                                         hle_misc_table, hle_net_table, hle_codec_table, hle_ro_table, hle_pl_table, hle_eh_table,
                                         hle_movie_table, hle_diag_table, hle_watch_table, hle_swkbd_table, hle_ldn_table, hle_nettrace_table, hle_libc_table, NULL};

/* ---------------------------------------------------------------- handlers registered at run time */
static HleEntry dyn_names[4096];
static int n_dyn_names;

void mpj_hle_register(const char *name, HleFn fn) {
    for (int i = 0; i < n_dyn_names; i++)
        if (!strcmp(dyn_names[i].name, name)) { dyn_names[i].fn = fn; return; }
    if (n_dyn_names >= (int)(sizeof dyn_names / sizeof dyn_names[0])) mpj_fatal(NULL, "hle: too many registered handlers");
    dyn_names[n_dyn_names++] = (HleEntry){name, fn};
}

typedef struct { const char *name; HleFn fn; volatile long long calls; } HostFn;
static HostFn hostfns[MPJ_HOSTFN_MAX];
static volatile long n_hostfns;
static SRWLOCK hostfn_lock = SRWLOCK_INIT;
static _Thread_local const char *cur_name;
static _Thread_local volatile long long *cur_calls;

uint64_t mpj_hostfn_address(const char *name, HleFn fn) {
    AcquireSRWLockExclusive(&hostfn_lock);
    long n = n_hostfns, i;
    for (i = 0; i < n; i++)
        if (hostfns[i].fn == fn && !strcmp(hostfns[i].name, name)) break;
    if (i == n) {
        if (n >= MPJ_HOSTFN_MAX) mpj_fatal(NULL, "hle: more than %d host function addresses", MPJ_HOSTFN_MAX);
        hostfns[n].name = _strdup(name);
        hostfns[n].fn = fn;
        InterlockedExchange(&n_hostfns, n + 1);          /* publish after the entry is written */
    }
    ReleaseSRWLockExclusive(&hostfn_lock);
    return MPJ_HOSTFN_BASE + (uint64_t)i * 16;
}

const char *mpj_hostfn_current_name(void) { return cur_name ? cur_name : "?"; }
const char *mpj_hle_name_get(void) { return cur_name; }              /* eh/nnunwind.c: restored after a longjmp */
void mpj_hle_name_set(const char *name) { cur_name = name; cur_calls = NULL; }
unsigned long long mpj_hostfn_current_calls(void) { return cur_calls ? (unsigned long long)*cur_calls : 0; }
int mpj_hostfn_count(void) { return (int)n_hostfns; }
const char *mpj_hostfn_info(int i, unsigned long long *calls) {
    if (i < 0 || i >= n_hostfns) return NULL;
    if (calls) *calls = (unsigned long long)hostfns[i].calls;
    return hostfns[i].name;
}

/* call_indirect to a host-function address */
static void hostfn_call(Ctx *c, uint64_t addr) {
    uint64_t i = (addr - MPJ_HOSTFN_BASE) / 16;
    if ((addr & 15) || i >= (uint64_t)n_hostfns)
        mpj_fatal(c, "indirect call to 0x%llx: no host function there", (unsigned long long)addr);
    HostFn *h = &hostfns[i];
    InterlockedIncrement64(&h->calls);
    const char *pn = cur_name, *pi = c->in_import;
    volatile long long *pc = cur_calls;
    cur_name = h->name; cur_calls = &h->calls; c->in_import = h->name;
    h->fn(c);
    cur_name = pn; cur_calls = pc; c->in_import = pi;
}

/* name handlers called through imports or bound addresses: also visible to mpj_hostfn_current_name */
void mpj_hle_enter(Ctx *c, const char *name, HleFn fn) {
    const char *pn = cur_name;
    volatile long long *pc = cur_calls;
    cur_name = name; cur_calls = NULL;
    fn(c);
    cur_name = pn; cur_calls = pc;
}

/* ---------------------------------------------------------------- keys of the game's own functions and data
 * The handlers name none of the game's own functions or data: they use keys (translation/lifter/hlekeys.py) that the
 * lifter resolves in the player's copy into <work>/gen/hle_keys.txt ("key <tab> main+0x<off> <tab> name"). */
typedef struct { char key[64]; uint64_t off; int has_off; char name[512]; } KeyRow;
static KeyRow *key_rows;
static int n_key_rows;
static INIT_ONCE keys_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK keys_load(PINIT_ONCE o, PVOID p, PVOID *x) {
    char path[MAX_PATH], line[1024];
    snprintf(path, sizeof path, "%s\\gen\\hle_keys.txt", mpj_work_dir);
    FILE *f = fopen(path, "r");
    if (!f) { mpj_log("hle: %s missing (run translation.lifter emit)", path); return TRUE; }
    int cap = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        char k[64], where[64], name[512];
        if (sscanf(line, "%63s %63s %511s", k, where, name) != 3) continue;
        if (n_key_rows == cap) { cap = cap ? cap * 2 : 256; key_rows = realloc(key_rows, cap * sizeof *key_rows); }
        KeyRow *r = &key_rows[n_key_rows++];
        memset(r, 0, sizeof *r);
        snprintf(r->key, sizeof r->key, "%s", k);
        r->has_off = !strncmp(where, "main+0x", 7);
        if (r->has_off) r->off = strtoull(where + 7, NULL, 16);
        if (strcmp(name, "-")) snprintf(r->name, sizeof r->name, "%s", name);
    }
    fclose(f);
    mpj_log("hle: %d keys of the game's own functions and data", n_key_rows);
    return TRUE;
}

static const KeyRow *key_row(const char *k) {
    InitOnceExecuteOnce(&keys_once, keys_load, NULL, NULL);
    for (int i = 0; i < n_key_rows; i++)
        if (!strcmp(key_rows[i].key, k)) return &key_rows[i];
    return NULL;
}

static int is_key(const char *s) { return s && (s[0] == 'h' || s[0] == 'f' || s[0] == 'd') && s[1] == ':'; }

uint64_t mpj_key(const char *k) {
    const KeyRow *r = key_row(k);
    MpjModule *m = mpj_module_named("main");
    if (!r || !r->has_off || !m) mpj_fatal(NULL, "hle: key %s is not in gen/hle_keys.txt (rebuild: translation.lifter emit)", k);
    return m->im->base + r->off;
}

const char *mpj_key_name(const char *k) {
    const KeyRow *r = key_row(k);
    return r && r->name[0] ? r->name : NULL;
}

/* the h: key of a symbol name (FNV-1a 64, as hlekeys.name_key) */
static void name_key(const char *name, char out[24]) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = (h ^ *p) * 0x100000001b3ull;
    snprintf(out, 24, "h:%016llx", (unsigned long long)h);
}

void mpj_name_key(const char *name, char out[24]) { name_key(name, out); }

HleFn mpj_hle_find(const char *name) {
    for (int i = 0; i < n_dyn_names; i++)
        if (!strcmp(dyn_names[i].name, name)) return dyn_names[i].fn;
    for (const HleEntry *const *t = tables; *t; t++)
        for (const HleEntry *e = *t; e->name; e++)
            if (!strcmp(e->name, name)) return e->fn;
    if (!is_key(name)) {                                 /* a handler of the game's own function, listed by its key */
        char k[24];
        name_key(name, k);
        return mpj_hle_find(k);
    }
    return NULL;
}

/* ---------------------------------------------------------------- mpj.ini (work folder) */
static const char ini_default[] =
    "; mpj.ini - settings the recompiled game reads through the system layer\n"
    "; docked: 1 = TV mode (console operation mode, boost performance), 0 = handheld\n"
    "docked = 1\n"
    "; language: as the Switch names it, e.g. en-US, en-GB, ja, fr, de, it, es, es-419, nl, pt, ru, ko, zh-Hans, zh-Hant\n"
    "language = en-US\n"
    "; nickname: the local user's name (UTF-8, up to 32 bytes)\n"
    "nickname = Player\n"
    "; display_version: what nn::oe::GetDisplayVersion reports\n"
    "display_version = 2.2.0\n";

typedef struct { char key[64], value[256]; } IniPair;
static IniPair ini[64];
static int ini_n;
static INIT_ONCE ini_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK ini_load(PINIT_ONCE o, PVOID p, PVOID *x) {
    char path[MAX_PATH], line[512];
    snprintf(path, sizeof path, "%s\\mpj.ini", mpj_work_dir);
    FILE *f = fopen(path, "r");
    if (!f) {
        f = fopen(path, "w");
        if (f) { fputs(ini_default, f); fclose(f); mpj_log("created %s with defaults", path); }
        f = fopen(path, "r");
    }
    while (f && ini_n < 64 && fgets(line, sizeof line, f)) {
        char *s = line, *eq;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == ';' || *s == '#' || !(eq = strchr(s, '='))) continue;
        char *k = s, *ke = eq, *v = eq + 1;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        while (*v == ' ' || *v == '\t') v++;
        size_t vl = strcspn(v, "\r\n");
        while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
        snprintf(ini[ini_n].key, sizeof ini[ini_n].key, "%.*s", (int)(ke - k), k);
        snprintf(ini[ini_n].value, sizeof ini[ini_n].value, "%.*s", (int)vl, v);
        ini_n++;
    }
    if (f) fclose(f);
    return TRUE;
}

const char *mpj_ini(const char *key, const char *fallback) {
    InitOnceExecuteOnce(&ini_once, ini_load, NULL, NULL);
    for (int i = 0; i < ini_n; i++)
        if (!_stricmp(ini[i].key, key)) return ini[i].value;
    return fallback;
}

/* M10 A2 (the PC menu): one key of mpj.ini written (the line replaced, or added at the end; comments and other keys kept)
 * and the value the game reads from now on. Most keys are read once at start: the menu says "applies at the next start". */
int mpj_ini_set(const char *key, const char *value) {
    InitOnceExecuteOnce(&ini_once, ini_load, NULL, NULL);
    char path[MAX_PATH], tmp[MAX_PATH + 8], line[512];
    snprintf(path, sizeof path, "%s\\mpj.ini", mpj_work_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
    if (!out) { if (in) fclose(in); return 0; }
    int done = 0;
    size_t kn = strlen(key);
    while (in && fgets(line, sizeof line, in)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!done && !_strnicmp(s, key, kn) && (s[kn] == ' ' || s[kn] == '\t' || s[kn] == '=')) { fprintf(out, "%s = %s\n", key, value); done = 1; }
        else fputs(line, out);
    }
    if (in) fclose(in);
    if (!done) fprintf(out, "%s = %s\n", key, value);
    int ok = !fclose(out) && MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
    if (!ok) { DeleteFileA(tmp); return 0; }
    int i;
    for (i = 0; i < ini_n && _stricmp(ini[i].key, key); i++) {}
    if (i == ini_n && ini_n < 64) ini_n++;
    if (i < ini_n) { snprintf(ini[i].key, sizeof ini[i].key, "%s", key); snprintf(ini[i].value, sizeof ini[i].value, "%s", value); }
    mpj_log("mpj.ini: %s = %s", key, value);
    return 1;
}

typedef struct { uint64_t addr; HleFn fn; const char *name; } AddrEntry;
static AddrEntry *by_addr;
static int n_by_addr;

static int cmp(const void *a, const void *b) {
    uint64_t x = ((const AddrEntry *)a)->addr, y = ((const AddrEntry *)b)->addr;
    return x < y ? -1 : x > y;
}

/* Every name in <work>/gen/overrides.txt must have a handler: the lifted code calls mpj_override for them. */
static int check_override_list(void) {
    char p[512];
    snprintf(p, sizeof p, "%s\\gen\\overrides.txt", mpj_work_dir);
    FILE *f = fopen(p, "r");
    if (!f) { mpj_log("hle: %s missing (run translation.lifter emit)", p); return -1; }
    char line[512];
    int bad = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char name[512], *l = line;
        while (*l == ' ' || *l == '	') l++;
        if (*l == '@') { l = strchr(l, ' '); if (!l) continue; }      /* "@<module> <name>": that module only (lifter) */
        if (sscanf(l, "%511s", name) != 1) continue;
        n++;
        if (!mpj_hle_find(name)) { mpj_log("hle: %s is in overrides.txt but has no handler in hle.c", name); bad++; }
    }
    fclose(f);
    mpj_log("hle: %d overridden SDK functions, all with handlers: %s", n, bad ? "NO" : "yes");
    return bad ? -1 : 0;
}

/* "<module>+0x<off>": an unnamed function of a module loaded at boot, by address (overrides.txt; tied to this game build) */
int mpj_hle_addr_of_label(const char *name, uint64_t *a) {
    if (is_key(name)) {                                  /* a key (hlekeys.py): f: / d: in main; h: by its name */
        const KeyRow *r = key_row(name);
        if (name[0] != 'h' || (r && r->has_off)) { *a = mpj_key(name); return 1; }
        const char *s = mpj_key_name(name);
        return s && mpj_lookup_global(s, a);
    }
    const char *plus = strstr(name, "+0x");
    if (!plus || plus == name || plus - name >= 32) return 0;
    char mod[32];
    memcpy(mod, name, (size_t)(plus - name)); mod[plus - name] = 0;
    MpjModule *m = mpj_module_named(mod);
    if (!m) return 0;
    *a = m->im->base + strtoull(plus + 3, NULL, 16);
    return 1;
}
static void bind_one(const HleEntry *e) {
    uint64_t a;
    const char *sym = e->name;
    if (sym[0] == 'h' && sym[1] == ':' && !(sym = mpj_key_name(e->name))) {
        mpj_log("hle: handler %s: this copy of the game defines no such symbol", e->name);
        return;
    }
    if (mpj_hle_addr_of_label(e->name, &a) || mpj_lookup_global(sym, &a)) by_addr[n_by_addr++] = (AddrEntry){a, mpj_hle_find(e->name), e->name};
    else mpj_log("hle: handler %s: no module defines this symbol", e->name);
}

int mpj_hle_bind_addresses(void) {
    int n = n_dyn_names;
    for (const HleEntry *const *t = tables; *t; t++)
        for (const HleEntry *e = *t; e->name; e++) n++;
    by_addr = calloc(n ? n : 1, sizeof *by_addr);
    for (int i = 0; i < n_dyn_names; i++) bind_one(&dyn_names[i]);
    for (const HleEntry *const *t = tables; *t; t++)
        for (const HleEntry *e = *t; e->name; e++) bind_one(e);
    qsort(by_addr, n_by_addr, sizeof *by_addr, cmp);
    mpj_log("hle: %d host handlers, %d bound to guest addresses", n, n_by_addr);
    return check_override_list();
}

static const AddrEntry *entry_at(uint64_t addr) {
    int lo = 0, hi = n_by_addr - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (by_addr[mid].addr == addr) return &by_addr[mid];
        if (by_addr[mid].addr < addr) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

HleFn mpj_hle_at(uint64_t addr) {
    const AddrEntry *e = entry_at(addr);
    return e ? e->fn : NULL;
}

/* call_indirect: host function address or bound handler; 0 = neither */
int mpj_hle_call_at(Ctx *c, uint64_t addr) {
    if (addr - MPJ_HOSTFN_BASE < (uint64_t)MPJ_HOSTFN_MAX * 16) { hostfn_call(c, addr); return 1; }
    const AddrEntry *e = entry_at(addr);
    if (!e) return 0;
    const char *pi = c->in_import;
    c->in_import = e->name;
    mpj_hle_enter(c, e->name, e->fn);
    c->in_import = pi;
    return 1;
}

void mpj_override(Ctx *c, uint64_t addr) {
    const AddrEntry *e = entry_at(addr);
    if (!e) mpj_fatal(c, "lifted code calls an overridden function at 0x%llx with no handler", (unsigned long long)addr);
    static volatile long seen[256];
    long i = e - by_addr;
    if (i < 256 && !seen[i]) { seen[i] = 1; mpj_log_to("imports.log", "host    (direct call) %s", e->name); }
    const char *prev = c->in_import;
    c->in_import = e->name;
    mpj_hle_enter(c, e->name, e->fn);
    c->in_import = prev;
}
