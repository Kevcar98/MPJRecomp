/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::ldn (the console's local wireless play), M10 C2 step 4: a logging stand-in, no network yet.
 * The SDK would talk to the ldn:u service, which is not set up here. These handlers replace the SDK's ldn API
 * (overrides.txt) and log every call with its arguments and the structures the game passes (run/ldn.log), so the
 * real implementation (C2 steps 1-3) is built from what the game does. Without MPJ_NIFM_FAKE they behave like a console
 * whose wireless works but that is alone (nobody joins, a scan finds nothing, Connect fails); with it, the "ldn link"
 * below carries the network between copies of the recomp over UDP (A-prime step 3).
 *
 * Layouts (SwitchBrew "LDN services"; UNVERIFIED against the game):
 *   NetworkInfo 0x480: NetworkId 0x0 (IntentId 0x10 {u64 LocalCommunicationId, u16 -, u16 SceneId, u32 -},
 *     SessionId 0x10), Common 0x20 (Bssid 6, Ssid 0x22 {u8 len, char[33]} at +6, s16 Channel +0x28, s8 LinkLevel +0x2A,
 *     u8 NetworkType +0x2B), Ldn 0x50 (ServerRandom 0x10, u16 SecurityMode +0x10, u8 AcceptPolicy +0x12, u8 Version +0x13,
 *     u8 NodeCountMax +0x16, u8 NodeCount +0x17, NodeInfo[8] +0x18, u16 AdvertiseDataSize +0x21A, AdvertiseData 0x180 +0x21C)
 *   NodeInfo 0x40: u32 Ipv4Address, Mac 6 +4, u8 NodeId +0xA, u8 IsConnected +0xB, UserName 0x21 +0xC, u16 LocalCommunicationVersion +0x2E
 *   NetworkConfig 0x20: IntentId 0x10, u16 Channel +0x10, u8 NodeCountMax +0x12, u16 LocalCommunicationVersion +0x14
 *   SecurityConfig 0x44: u16 SecurityMode, u16 PassphraseSize, Passphrase 0x40 (never logged, only its size)
 *   SecurityParameter 0x20: ServerRandom 0x10, SessionId 0x10;  UserConfig 0x30: UserName 0x21
 *   ScanFilter 0x60: NetworkId 0x20, u32 NetworkType +0x20, Bssid +0x24, Ssid +0x2A, u32 Flag +0x5C;  AddressEntry 0xC
 *   State: 0 None, 1 Initialized, 2 AccessPoint, 3 AccessPointCreated, 4 Station, 5 StationConnected, 6 Error */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define A(n) (c->x[n])
#define P(a) ((uint8_t *)(uintptr_t)(a))
#define RES_INVALID_STATE 0x40CBu          /* ldn 203-32 (UNVERIFIED code) */
#define RES_CONNECT_FAILED 0x10CCBu        /* ldn 203-134 (UNVERIFIED code): nobody to connect to */
#define LOG(...) mpj_log_to("ldn.log", __VA_ARGS__)

enum { ST_NONE, ST_INIT, ST_AP, ST_AP_CREATED, ST_STATION, ST_STATION_CONNECTED, ST_ERROR };
static const char *const st_name[] = {"None", "Initialized", "AccessPoint", "AccessPointCreated", "Station", "StationConnected", "Error"};

static SRWLOCK g_lock = SRWLOCK_INIT;
static int g_state;
static uint32_t g_ev_w;                     /* the state change event (writable end), 0 = none attached */
static uint8_t g_net[0x480];                /* the network this console created */
static uint8_t g_adv[0x180]; static uint16_t g_adv_n;
static const uint32_t MY_MASK = 0xFFFF0000u;  /* 169.254.0.0 / 16; the host is 169.254.0.1, stations get .2 .. */
int mpj_net_fake(void);

static void lock(void) { AcquireSRWLockExclusive(&g_lock); }
static void unlock(void) { ReleaseSRWLockExclusive(&g_lock); }

static void hex(const char *what, const uint8_t *p, size_t n) {
    char line[16 * 3 + 1];
    LOG("  %s (%zu bytes):", what, n);
    for (size_t o = 0; o < n; o += 16) {
        size_t k = n - o < 16 ? n - o : 16, j = 0;
        for (size_t i = 0; i < k; i++) j += (size_t)snprintf(line + j, sizeof line - j, "%02x ", p[o + i]);
        LOG("    +%03zx %s", o, line);
    }
}
static void name(char *out, const uint8_t *p, size_t n) {   /* a NUL-terminated name from guest memory, printable only */
    size_t i = 0;
    for (; i + 1 < n && p[i]; i++) out[i] = p[i] >= 0x20 && p[i] < 0x7F ? (char)p[i] : '?';
    out[i] = 0;
}
static void log_intent(const char *what, const uint8_t *p) {
    uint64_t id; uint16_t scene; memcpy(&id, p, 8); memcpy(&scene, p + 0xA, 2);
    LOG("  %s: local communication id 0x%016llx, scene %u", what, (unsigned long long)id, scene);
}
static void log_netcfg(const uint8_t *p) {
    uint16_t ch, ver; memcpy(&ch, p + 0x10, 2); memcpy(&ver, p + 0x14, 2);
    log_intent("NetworkConfig intent", p);
    LOG("  NetworkConfig: channel %u, node count max %u, local communication version %u", ch, p[0x12], ver);
    hex("NetworkConfig", p, 0x20);
}
static void log_seccfg(const uint8_t *p) {
    uint16_t mode, n; memcpy(&mode, p, 2); memcpy(&n, p + 2, 2);
    LOG("  SecurityConfig: security mode %u, passphrase size %u (passphrase not logged)", mode, n);
}
static void log_user(const uint8_t *p) {
    char s[0x22]; name(s, p, 0x21);
    LOG("  UserConfig: user name \"%s\"", s);
}
static void log_netinfo(const char *what, const uint8_t *p) {
    char ssid[0x22]; name(ssid, p + 0x20 + 7, 0x21);
    uint16_t adv; memcpy(&adv, p + 0x50 + 0x21A, 2);
    log_intent(what, p);
    LOG("  %s: ssid \"%s\", nodes %u of %u, advertise data %u bytes", what, ssid, p[0x50 + 0x17], p[0x50 + 0x16], adv);
    hex(what, p, 0x68);
}

static void set_state(int s) {
    if (s != g_state) { LOG("state %s -> %s", st_name[g_state], st_name[s]); g_state = s; if (g_ev_w) mpj_k_signal_event(g_ev_w); }
}
static void enter(Ctx *c, const char *fn) {
    LOG("%s at %.1f s (state %s; x0 0x%llx x1 0x%llx x2 0x%llx x3 0x%llx x4 0x%llx x5 0x%llx)", fn, mpj_uptime(), st_name[g_state],
        (unsigned long long)A(0), (unsigned long long)A(1), (unsigned long long)A(2), (unsigned long long)A(3),
        (unsigned long long)A(4), (unsigned long long)A(5));
}
static void ret(Ctx *c, uint32_t r) { if (r) LOG("  -> 0x%x", r); c->x[0] = r; }
/* the calls below expect this state, else ResultInvalidState */
static int need(Ctx *c, int s) { if (g_state == s) return 1; LOG("  wrong state (needs %s)", st_name[s]); ret(c, RES_INVALID_STATE); return 0; }

/* ---------------------------------------------------------------- ldn link (A' step 3, MPJ_NIFM_FAKE only)
 * The ldn network carried over UDP between copies of the recomp (NOTES > "A' step 3 design"). Each copy has a control
 * socket on UDP 47100 + MPJ_NET_INSTANCE. Messages start with "MPJL" and a type byte:
 *   1 PROBE   (scanner -> anyone)            -
 *   2 OFFER   (host -> scanner)              u8 host instance, NetworkInfo 0x480
 *   3 JOIN    (station -> host)              u8 instance, MAC 6, UserConfig name 0x20, u16 local communication version
 *   4 WELCOME (host -> station)              u8 node id, u32 address, then as 5
 *   5 UPDATE  (host -> every member)         NetworkInfo 0x480, u8 n, n x {u32 ldn address, u32 real IPv4 (net order), u8 instance}
 *   6 LEAVE   (station -> host)              u32 address
 * Each copy has its own MAC 02:4d:50:4a:00:<instance+1>. Pia's game port is moved by 10 x instance on the real socket
 * (hle_net.c), so two copies can run on one PC; the node table gives the real address and instance of every node. */
#define LINK_PORT 47100
#define LINK_MAX_INST 8
typedef struct { int used; uint32_t ldn, real; uint8_t inst; uint16_t chara; } LinkNode;
static SOCKET g_link = INVALID_SOCKET;
static int g_inst = -1;
static uint32_t g_my_ip = 0xA9FE0001u;                 /* host order */
static LinkNode g_nodes[8];                            /* by node id */
static uint32_t g_host_real; static uint8_t g_host_inst; /* station: where the host is */
static struct { uint8_t net[0x480]; uint32_t real; uint8_t inst; uint16_t chara[8]; uint16_t room; } g_offers[8]; static int g_noffers;
/* this copy's player character (bex PlayerInfo +0x48, set by hle_nettrace at session set-up call). A station sends it at
 * the end of JOIN; the host sends every node's (8 x u16 by node id, 0xffff = unknown) after the NetworkInfo in OFFER,
 * so a guest's room list shows everybody in the room with their characters (an older copy sends less: unknown) */
static uint16_t g_local_chara = 0xffff;
void mpj_ldn_set_local_chara(uint16_t v) { g_local_chara = v; }
/* [mpj] 2026-12-05: the room size the host's game asked for (4 or 8 players), sent after the characters in OFFER: the
 * nn::ldn network itself always has 8 nodes, so without it a guest could not tell a 4-player room from an 8-player
 * one (owner: a 4-player room listed as 2/8; the guest's party sync then waited for 8 and the game gave up). 0 = an
 * older host that does not send it. */
static uint16_t g_room_size;
void mpj_ldn_set_room_size(uint16_t v) { g_room_size = v; }
uint16_t mpj_ldn_offer_room(const uint8_t *net) {
    for (int i = 0; i < g_noffers; i++) if (!memcmp(g_offers[i].net + 0x10, net + 0x10, 0x10)) return g_offers[i].room;
    return 0;
}
int mpj_ldn_offer_charas(const uint8_t *net, uint16_t out[8]) {  /* the offer whose network has net's session id (+0x10) */
    for (int k = 0; k < 8; k++) out[k] = 0xffff;
    for (int i = 0; i < g_noffers; i++) if (!memcmp(g_offers[i].net + 0x10, net + 0x10, 0x10)) { memcpy(out, g_offers[i].chara, 16); return 1; }
    return 0;
}
/* [mpj] 2026-12-05: 1 while this copy is in a room with others over the ldn link (hosting with a member, or joined).
 * The PC menu (mpjgfx.dll) then does not hold the game: a held copy stops answering and the others drop it (owner:
 * the friend opened F1 and the owner was put out of the room). */
int mpj_ldn_in_room(void) {
    if (g_state == ST_STATION_CONNECTED) return 1;
    if (g_state == ST_AP_CREATED) for (int i = 1; i < 8; i++) if (g_nodes[i].used) return 1;
    return 0;
}
static volatile LONG g_welcomed;
#define LLOG(...) LOG(__VA_ARGS__)

/* [mpj] 2026-12-05, 8-player online step 2+3 (NOTES "STEP 1 RESULT"): the 8-player mode's shared sync data. In real
 * online play the NPLN server holds it; here every copy keeps a table (player id, key) -> bytes, a write is stored and
 * sent (link message 7) straight to every other node of the network, and a read answers from the table. */
#define SYNC_MAX 512
#define SYNC_KEY 32
#define SYNC_DATA 256
static struct { uint32_t player; char key[SYNC_KEY]; uint16_t n; uint8_t d[SYNC_DATA]; } g_sync[SYNC_MAX];
static int g_nsync;
static SRWLOCK g_sync_lock = SRWLOCK_INIT;
static volatile LONG g_sync_rx, g_sync_tx;
static void sync_store(uint32_t player, const char *key, const uint8_t *d, size_t n) {
    if (n > SYNC_DATA) n = SYNC_DATA;
    AcquireSRWLockExclusive(&g_sync_lock);
    int i = 0;
    for (; i < g_nsync; i++) if (g_sync[i].player == player && !strcmp(g_sync[i].key, key)) break;
    if (i == g_nsync) {
        if (g_nsync >= SYNC_MAX) { ReleaseSRWLockExclusive(&g_sync_lock); return; }
        g_nsync++; g_sync[i].player = player; snprintf(g_sync[i].key, SYNC_KEY, "%s", key);
        LOG("sync: new entry player %u key \"%s\" size %zu (entries %d)", player, key, n, g_nsync);
    }
    g_sync[i].n = (uint16_t)n; memcpy(g_sync[i].d, d, n);
    ReleaseSRWLockExclusive(&g_sync_lock);
}
static void sync_take(const uint8_t *p, int len) {          /* message 7: u32 player, u8 key length, key, u16 size, data */
    if (len < 4 + 1 + 2) return;
    uint32_t player; memcpy(&player, p, 4);
    int kl = p[4];
    if (kl <= 0 || kl >= SYNC_KEY || 5 + kl + 2 > len) return;
    char key[SYNC_KEY]; memcpy(key, p + 5, kl); key[kl] = 0;
    uint16_t n; memcpy(&n, p + 5 + kl, 2);
    if (n > SYNC_DATA || 5 + kl + 2 + n > len) return;
    sync_store(player, key, p + 5 + kl + 2, n);
    InterlockedIncrement(&g_sync_rx);
}
int mpj_ldn_sync_get(uint32_t player, const char *key, uint8_t *out, size_t n) {   /* 1 = there, copied (up to n) */
    int r = 0;
    AcquireSRWLockShared(&g_sync_lock);
    for (int i = 0; i < g_nsync; i++) if (g_sync[i].player == player && !strcmp(g_sync[i].key, key)) {
        memcpy(out, g_sync[i].d, g_sync[i].n < n ? g_sync[i].n : n); r = 1; break;
    }
    ReleaseSRWLockShared(&g_sync_lock);
    return r;
}
void mpj_ldn_sync_clear(void) {
    AcquireSRWLockExclusive(&g_sync_lock);
    LOG("sync: table cleared (%d entries; so far %ld sent, %ld received)", g_nsync, g_sync_tx, g_sync_rx);
    g_nsync = 0;
    ReleaseSRWLockExclusive(&g_sync_lock);
}

static int inst(void) { if (g_inst < 0) { const char *e = getenv("MPJ_NET_INSTANCE"); g_inst = e ? atoi(e) : 0; if (g_inst < 0 || g_inst >= LINK_MAX_INST) g_inst = 0; } return g_inst; }
/* this PC, 1..254: MPJ_LDN_PC, else from the computer name. Two PCs both run instance 0, and Pia makes its station ids
 * from the MAC: the MAC must differ between PCs (A' step 4), not only between the copies on one PC. */
static int pc_id(void) {
    static int id = -1;
    if (id < 0) {
        const char *e = getenv("MPJ_LDN_PC");
        if (e && atoi(e) >= 1 && atoi(e) <= 254) id = atoi(e);
        else {
            char nm[MAX_COMPUTERNAME_LENGTH + 1] = ""; DWORD n = sizeof nm;
            GetComputerNameA(nm, &n);
            uint32_t h = 2166136261u;
            for (const char *q = nm; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
            id = (int)(h % 254u) + 1;
        }
    }
    return id;
}
static void my_mac(uint8_t *m) { static const uint8_t base[6] = {0x02, 0x4d, 0x50, 0x4a, 0x00, 0x01}; memcpy(m, base, 6); m[4] = (uint8_t)pc_id(); m[5] = (uint8_t)(1 + inst()); }
static void link_send(uint32_t real_net, uint16_t port, const uint8_t *b, int n) {
    if (g_link == INVALID_SOCKET) return;
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = real_net;
    sendto(g_link, (const char *)b, n, 0, (struct sockaddr *)&a, sizeof a);
}
static int link_hdr(uint8_t *b, uint8_t type) { memcpy(b, "MPJL", 4); b[4] = type; return 5; }
static int put_update(uint8_t *b, int k) {                  /* NetworkInfo + node table after a 5-byte header (or more) */
    memcpy(b + k, g_net, 0x480); k += 0x480;
    int n = 0, at = k++;
    for (int i = 0; i < 8; i++) if (g_nodes[i].used) { memcpy(b + k, &g_nodes[i].ldn, 4); memcpy(b + k + 4, &g_nodes[i].real, 4); b[k + 8] = g_nodes[i].inst; k += 9; n++; }
    b[at] = (uint8_t)n;
    return k;
}
static void take_update(const uint8_t *p, int len) {
    if (len < 0x481) return;
    memcpy(g_net, p, 0x480);
    int n = p[0x480], k = 0x481;
    memset(g_nodes, 0, sizeof g_nodes);
    for (int i = 0; i < n && k + 9 <= len && i < 8; i++, k += 9) {
        g_nodes[i].used = 1; memcpy(&g_nodes[i].ldn, p + k, 4); memcpy(&g_nodes[i].real, p + k + 4, 4); g_nodes[i].inst = p[k + 8];
        if (g_nodes[i].real == 0) { g_nodes[i].real = g_host_real; }  /* the host lists itself with 0: where its messages came from */
        /* a node the host reached over loopback runs on the host's PC: for us it is at the host's address (its own port
         * by instance). Without this a third player on another PC sent that node's traffic to its own loopback and the
         * guests never saw each other (2026-11-27, two copies on one PC + a second PC) */
        if ((ntohl(g_nodes[i].real) >> 24) == 127) g_nodes[i].real = g_host_real;
    }
}
static void broadcast_update(void) {                       /* host: the current network to every member */
    static uint8_t b[0x600];
    int k = put_update(b, link_hdr(b, 5));
    for (int i = 1; i < 8; i++) if (g_nodes[i].used) link_send(g_nodes[i].real, (uint16_t)(LINK_PORT + g_nodes[i].inst), b, k);
}
static DWORD WINAPI link_thread(LPVOID unused) {
    static uint8_t b[0x800], o[0x800];
    for (;;) {
        struct sockaddr_in from; int fl = sizeof from;
        int n = recvfrom(g_link, (char *)b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        if (n < 5 || memcmp(b, "MPJL", 4)) { if (n < 0 && WSAGetLastError() != WSAECONNRESET && WSAGetLastError() != WSAEMSGSIZE) Sleep(50); continue; }
        uint8_t t = b[4]; uint16_t fport = ntohs(from.sin_port);
        lock();
        if (t == 1 && g_state == ST_AP_CREATED) {                                  /* PROBE */
            int k = link_hdr(o, 2); o[k++] = (uint8_t)inst(); memcpy(o + k, g_net, 0x480); k += 0x480;
            g_nodes[0].chara = g_local_chara;
            for (int i = 0; i < 8; i++) { uint16_t ch = g_nodes[i].used ? g_nodes[i].chara : 0xffff; memcpy(o + k, &ch, 2); k += 2; }
            memcpy(o + k, &g_room_size, 2); k += 2;                                 /* [mpj] the room size (newer copies) */
            link_send(from.sin_addr.s_addr, fport, o, k);
        } else if (t == 2 && n >= 6 + 0x480 && g_noffers < 8) {                    /* OFFER */
            int dup = 0;
            for (int i = 0; i < g_noffers; i++) if (!memcmp(g_offers[i].net + 0x10, b + 6 + 0x10, 0x10)) dup = 1;
            if (!dup) {
                memcpy(g_offers[g_noffers].net, b + 6, 0x480); g_offers[g_noffers].real = from.sin_addr.s_addr; g_offers[g_noffers].inst = b[5];
                for (int i = 0; i < 8; i++) {
                    g_offers[g_noffers].chara[i] = 0xffff;
                    if (n >= 6 + 0x480 + 2 * (i + 1)) memcpy(&g_offers[g_noffers].chara[i], b + 6 + 0x480 + 2 * i, 2);
                }
                g_offers[g_noffers].room = 0;
                if (n >= 6 + 0x480 + 16 + 2) memcpy(&g_offers[g_noffers].room, b + 6 + 0x480 + 16, 2);
                g_noffers++;
            }
        } else if (t == 3 && n >= 5 + 1 + 6 + 0x20 + 2 && g_state == ST_AP_CREATED) {  /* JOIN */
            uint8_t *ldn = g_net + 0x50;
            int id = -1;
            for (int i = 1; i < 8 && i < ldn[0x16]; i++) if (g_nodes[i].used && g_nodes[i].real == from.sin_addr.s_addr && g_nodes[i].inst == b[5]) id = i;
            for (int i = 1; id < 0 && i < 8 && i < ldn[0x16]; i++) if (!g_nodes[i].used) id = i;
            if (id < 0) { LLOG("link: JOIN from instance %u refused: network full", b[5]); unlock(); continue; }
            uint32_t ip = 0xA9FE0001u + (uint32_t)id;
            uint8_t *node = ldn + 0x18 + 0x40 * id;
            memset(node, 0, 0x40);
            memcpy(node, &ip, 4); memcpy(node + 4, b + 6, 6); node[0xA] = (uint8_t)id; node[0xB] = 1;
            memcpy(node + 0xC, b + 12, 0x20); memcpy(node + 0x2E, b + 12 + 0x20, 2);
            if (!g_nodes[id].used) ldn[0x17]++;
            g_nodes[id].used = 1; g_nodes[id].ldn = ip; g_nodes[id].real = from.sin_addr.s_addr; g_nodes[id].inst = b[5];
            g_nodes[id].chara = 0xffff;
            if (n >= 5 + 1 + 6 + 0x20 + 2 + 2) memcpy(&g_nodes[id].chara, b + 5 + 1 + 6 + 0x20 + 2, 2);
            char nm[0x22]; name(nm, b + 12, 0x21);
            LLOG("link: JOIN from instance %u (%s:%u) \"%s\" -> node %d, 169.254.0.%d; nodes now %u", b[5], inet_ntoa(from.sin_addr), fport, nm, id, id + 1, ldn[0x17]);
            int k = link_hdr(o, 4); o[k++] = (uint8_t)id; memcpy(o + k, &ip, 4); k += 4;
            k = put_update(o, k);
            link_send(from.sin_addr.s_addr, fport, o, k);
            broadcast_update();
            if (g_ev_w) mpj_k_signal_event(g_ev_w);
        } else if (t == 4 && n >= 10 + 0x481 && g_state == ST_STATION) {           /* WELCOME */
            memcpy(&g_my_ip, b + 6, 4);
            g_host_real = from.sin_addr.s_addr;
            take_update(b + 10, n - 10);
            LLOG("link: WELCOME: node %u, address 169.254.0.%u, nodes %u", b[5], (g_my_ip & 0xFF), g_net[0x50 + 0x17]);
            InterlockedExchange(&g_welcomed, 1);
        } else if (t == 5 && n >= 5 + 0x481 && g_state == ST_STATION_CONNECTED) {  /* UPDATE */
            uint8_t before = g_net[0x50 + 0x17];
            take_update(b + 5, n - 5);
            if (g_net[0x50 + 0x17] != before) { LLOG("link: UPDATE: nodes %u -> %u", before, g_net[0x50 + 0x17]); if (g_ev_w) mpj_k_signal_event(g_ev_w); }
        } else if (t == 7 && (g_state == ST_AP_CREATED || g_state == ST_STATION_CONNECTED)) {  /* SYNC data */
            sync_take(b + 5, n - 5);
        } else if (t == 6 && n >= 9 && g_state == ST_AP_CREATED) {                 /* LEAVE */
            uint32_t ip; memcpy(&ip, b + 5, 4);
            int id = (int)(ip - 0xA9FE0001u);
            if (id > 0 && id < 8 && g_nodes[id].used) {
                g_nodes[id].used = 0; memset(g_net + 0x50 + 0x18 + 0x40 * id, 0, 0x40); g_net[0x50 + 0x17]--;
                LLOG("link: LEAVE: node %d", id); broadcast_update(); if (g_ev_w) mpj_k_signal_event(g_ev_w);
            }
        }
        unlock();
    }
    return 0;
}
static void link_start(void) {                             /* at Initialize, once */
    if (g_link != INVALID_SOCKET || !mpj_net_fake()) return;
    WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w)) return;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    BOOL on = TRUE; setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on);
    BOOL off = FALSE; DWORD got = 0; WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &got, NULL, NULL);
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)(LINK_PORT + inst())); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { LLOG("link: bind of UDP %d failed (%d): no ldn link", LINK_PORT + inst(), WSAGetLastError()); closesocket(s); return; }
    g_link = s;
    CreateThread(NULL, 0, link_thread, NULL, 0, NULL);
    LLOG("link: instance %d, control socket UDP %d, MAC 02:4d:50:4a:%02x:%02x", inst(), LINK_PORT + inst(), pc_id(), 1 + inst());
}
/* the subnet broadcast address of every network adapter that is up (home LAN, ZeroTier, Radmin, ...). Windows sends
 * 255.255.255.255 out of one adapter only (the best route), so with a VPN or a virtual LAN next to the home network a
 * search could miss the other PC; a directed broadcast (192.168.1.255) goes out of its own adapter. Point-to-point
 * adapters (prefix /31, /32: e.g. a VPN tunnel) are skipped. Logged once. */
static int adapter_broadcasts(uint32_t *out, int max) {
    static int logged;
    ULONG sz = 16384; IP_ADAPTER_ADDRESSES *aa = NULL; int n = 0;
    for (int tries = 0; tries < 3; tries++) {
        aa = (IP_ADAPTER_ADDRESSES *)malloc(sz);
        if (!aa) return 0;
        ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, aa, &sz);
        if (r == ERROR_SUCCESS) break;
        free(aa); aa = NULL;
        if (r != ERROR_BUFFER_OVERFLOW) return 0;
    }
    if (!aa) return 0;
    for (IP_ADAPTER_ADDRESSES *a = aa; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            unsigned pl = u->OnLinkPrefixLength;
            if (pl == 0 || pl >= 31) continue;
            uint32_t ip = ntohl(((struct sockaddr_in *)u->Address.lpSockaddr)->sin_addr.s_addr);
            if ((ip >> 16) == 0xA9FE) continue;                                /* 169.254: no DHCP, nobody there */
            uint32_t bc = htonl(ip | (0xFFFFFFFFu >> pl));
            int dup = 0;
            for (int i = 0; i < n; i++) if (out[i] == bc) dup = 1;
            if (dup || n >= max) continue;
            out[n++] = bc;
            if (!logged) {
                struct in_addr ia; ia.s_addr = bc;
                char an[128]; WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, an, sizeof an, NULL, NULL);
                LLOG("link: search broadcast on \"%s\": %s", an, inet_ntoa(ia));
            }
        }
    }
    free(aa);
    logged = 1;
    return n;
}

/* the probe targets: this PC's other instances, the LAN broadcast and every adapter's subnet broadcast (every instance
 * port: another PC runs instance 0 too), MPJ_LDN_PEERS (comma-separated IPv4 addresses: for virtual LANs such as
 * ZeroTier / Radmin, where a broadcast may not reach the other PC). MPJ_LDN_PEERS_ONLY=1 (test aid): MPJ_LDN_PEERS alone. */
static void link_probe(void) {
    uint8_t b[8]; int k = link_hdr(b, 1);
    int peers_only = getenv("MPJ_LDN_PEERS_ONLY") != NULL;
    uint32_t bcs[16]; int nbc = peers_only ? 0 : adapter_broadcasts(bcs, 16);
    for (int i = 0; i < LINK_MAX_INST && !peers_only; i++) {
        if (i != inst()) link_send(htonl(INADDR_LOOPBACK), (uint16_t)(LINK_PORT + i), b, k);
        link_send(htonl(INADDR_BROADCAST), (uint16_t)(LINK_PORT + i), b, k);
        for (int j = 0; j < nbc; j++) link_send(bcs[j], (uint16_t)(LINK_PORT + i), b, k);
    }
    const char *e = getenv("MPJ_LDN_PEERS");
    while (e && *e) {
        char ip[64]; int n = 0;
        while (*e && *e != ',' && n < 63) ip[n++] = *e++;
        ip[n] = 0; if (*e == ',') e++;
        uint32_t a = inet_addr(ip);
        if (a != INADDR_NONE) for (int i = 0; i < LINK_MAX_INST; i++) link_send(a, (uint16_t)(LINK_PORT + i), b, k);
    }
}

/* routing for the socket layer (hle_net.c): 1 when the ldn address is another node of this network */
int mpj_ldn_inst(void) { return inst(); }
uint32_t mpj_ldn_my_ip(void) { return g_my_ip; }
/* [mpj] 2026-12-05: a seed every copy in the room computes alike: FNV-1a of the network's SessionId (the host makes
 * it, the stations get it in WELCOME / UPDATE), a round and a call number */
uint32_t mpj_ldn_shared_seed(uint32_t round, uint32_t n) {
    uint32_t h = 2166136261u;
    lock();
    for (int i = 0; i < 0x10; i++) h = (h ^ g_net[0x10 + i]) * 16777619u;
    unlock();
    for (int i = 0; i < 4; i++) h = (h ^ ((round >> (8 * i)) & 0xFF)) * 16777619u;
    for (int i = 0; i < 4; i++) h = (h ^ ((n >> (8 * i)) & 0xFF)) * 16777619u;
    return h ? h : 1;
}
void mpj_ldn_sync_set(uint32_t player, const char *key, const uint8_t *d, size_t n) {  /* store + send to the others */
    if (n > SYNC_DATA) n = SYNC_DATA;
    sync_store(player, key, d, n);
    size_t kl = strlen(key);
    if (!kl || kl >= SYNC_KEY) return;
    uint8_t b[5 + 4 + 1 + SYNC_KEY + 2 + SYNC_DATA];
    int k = link_hdr(b, 7);
    memcpy(b + k, &player, 4); k += 4; b[k++] = (uint8_t)kl; memcpy(b + k, key, kl); k += (int)kl;
    uint16_t n16 = (uint16_t)n; memcpy(b + k, &n16, 2); k += 2; memcpy(b + k, d, n); k += (int)n;
    lock();
    if (g_state == ST_AP_CREATED || g_state == ST_STATION_CONNECTED)
        for (int i = 0; i < 8; i++) if (g_nodes[i].used && g_nodes[i].ldn != g_my_ip) {
            link_send(g_nodes[i].real, (uint16_t)(LINK_PORT + g_nodes[i].inst), b, k);
            InterlockedIncrement(&g_sync_tx);
        }
    unlock();
}
int mpj_ldn_route_to(uint32_t ldn, uint32_t *real_net, int *node_inst) {
    int r = 0;
    lock();
    for (int i = 0; i < 8; i++) if (g_nodes[i].used && g_nodes[i].ldn == ldn && ldn != g_my_ip) { *real_net = g_nodes[i].real; *node_inst = g_nodes[i].inst; r = 1; }
    unlock();
    return r;
}
int mpj_ldn_broadcast_targets(uint32_t *real_net, int *node_inst, int max) {   /* every other node */
    int n = 0;
    lock();
    for (int i = 0; i < 8 && n < max; i++) if (g_nodes[i].used && g_nodes[i].ldn != g_my_ip) { real_net[n] = g_nodes[i].real; node_inst[n] = g_nodes[i].inst; n++; }
    unlock();
    return n;
}
/* a datagram from (real, port): the sending node's ldn address and the game port it used; 1 when found */
int mpj_ldn_route_from(uint32_t real_net, uint16_t port, uint32_t *ldn, uint16_t *gport) {
    int r = 0, cand = 0;
    lock();
    for (int i = 0; i < 8; i++) if (g_nodes[i].used && g_nodes[i].real == real_net && g_nodes[i].ldn != g_my_ip) cand++;
    for (int i = 0; i < 8 && !r; i++) {
        if (!g_nodes[i].used || g_nodes[i].real != real_net || g_nodes[i].ldn == g_my_ip) continue;
        int gp = (int)port - 10 * g_nodes[i].inst;
        if (cand == 1 || gp == 12345) { *ldn = g_nodes[i].ldn; *gport = (uint16_t)(gp > 0 ? gp : port); r = 1; }
    }
    unlock();
    return r;
}

/* ---------------------------------------------------------------- set up */
static void h_Initialize(Ctx *c) { lock(); enter(c, "Initialize"); link_start(); if (g_state == ST_NONE) set_state(ST_INIT); ret(c, 0); unlock(); }
static void h_Finalize(Ctx *c) { lock(); enter(c, "Finalize"); set_state(ST_NONE); ret(c, 0); unlock(); }
static void h_GetState(Ctx *c) {
    lock();
    static int last = -1;
    if (g_state != last) { LOG("GetState at %.1f s -> %s", mpj_uptime(), st_name[g_state]); last = g_state; }   /* polled: logged on change */
    c->x[0] = (uint64_t)g_state;
    unlock();
}
/* AttachStateChangeEvent(SystemEventType *): a kernel event attached to the game's event by the SDK's own nn::os */
static void h_AttachStateChangeEvent(Ctx *c) {
    lock();
    enter(c, "AttachStateChangeEvent");
    uint64_t ev = A(0), a;
    uint32_t w, r;
    mpj_k_create_event(&w, &r);
    g_ev_w = w;
    void (*attach)(Ctx *) = mpj_lookup_global("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE", &a)
                            ? mpj_lookup_fn(a) : NULL;
    unlock();
    if (!attach) mpj_fatal(c, "ldn: nn::os::AttachReadableHandleToSystemEvent not found");
    c->x[0] = ev; c->x[1] = r; c->x[2] = 1; c->x[3] = 1;       /* managed, auto clear */
    attach(c);
}
static void h_GetDisconnectReason(Ctx *c) { lock(); enter(c, "GetDisconnectReason"); c->x[0] = 0; unlock(); }

/* ---------------------------------------------------------------- access point (host) */
static void h_OpenAccessPoint(Ctx *c) { lock(); enter(c, "OpenAccessPoint"); if (need(c, ST_INIT)) { set_state(ST_AP); ret(c, 0); } unlock(); }
static void h_CloseAccessPoint(Ctx *c) { lock(); enter(c, "CloseAccessPoint"); if (g_state == ST_AP || g_state == ST_AP_CREATED) set_state(ST_INIT); ret(c, 0); unlock(); }
static void create(Ctx *c, const uint8_t *cfg, const uint8_t *sec, const uint8_t *user, const uint8_t *secparam) {
    log_netcfg(cfg); log_seccfg(sec); log_user(user);
    if (secparam) hex("SecurityParameter", secparam, 0x20);
    if (!need(c, ST_AP)) return;
    memset(g_net, 0, sizeof g_net);
    memcpy(g_net, cfg, 0x10);                                             /* IntentId */
    if (secparam) memcpy(g_net + 0x10, secparam + 0x10, 0x10);            /* SessionId */
    else for (int i = 0; i < 0x10; i++) g_net[0x10 + i] = (uint8_t)(GetTickCount64() >> (i % 8) ^ (i * 37));
    uint8_t mac[6]; my_mac(mac);                                          /* locally administered, one per instance */
    memcpy(g_net + 0x20, mac, 6);
    g_net[0x26] = 0x20; for (int i = 0; i < 0x20; i++) g_net[0x27 + i] = "0123456789abcdef"[(g_net[0x10 + i / 2] >> (i % 2 ? 0 : 4)) & 15];
    uint16_t ch; memcpy(&ch, cfg + 0x10, 2); if (!ch) ch = 6; memcpy(g_net + 0x48, &ch, 2);
    g_net[0x4A] = 3; g_net[0x4B] = 2;                                     /* link level, network type ldn */
    uint8_t *ldn = g_net + 0x50;
    if (secparam) memcpy(ldn, secparam, 0x10);
    memcpy(ldn + 0x10, sec, 2);                                           /* security mode */
    ldn[0x13] = 3; ldn[0x16] = cfg[0x12]; ldn[0x17] = 1;
    uint8_t *node = ldn + 0x18;
    g_my_ip = 0xA9FE0001u;
    memcpy(node, &g_my_ip, 4); memcpy(node + 4, mac, 6); node[0xA] = 0; node[0xB] = 1;
    memset(g_nodes, 0, sizeof g_nodes);
    g_nodes[0].used = 1; g_nodes[0].ldn = g_my_ip; g_nodes[0].real = 0; g_nodes[0].inst = (uint8_t)inst();
    memcpy(node + 0xC, user, 0x20); memcpy(node + 0x2E, cfg + 0x14, 2);
    memcpy(ldn + 0x21A, &g_adv_n, 2); memcpy(ldn + 0x21C, g_adv, g_adv_n);
    set_state(ST_AP_CREATED);
    ret(c, 0);
}
static void h_CreateNetwork(Ctx *c) {                     /* (const NetworkConfig &, const SecurityConfig &, const UserConfig &) */
    lock(); enter(c, "CreateNetwork"); create(c, P(A(0)), P(A(1)), P(A(2)), NULL); unlock();
}
static void h_CreateNetworkPrivate(Ctx *c) {              /* (NetworkConfig &, SecurityConfig &, SecurityParameter &, UserConfig &, int n, const AddressEntry *) */
    lock(); enter(c, "CreateNetworkPrivate");
    int n = (int)A(4);
    if (n > 0 && A(5)) hex("AddressEntry list", P(A(5)), (size_t)(n < 8 ? n : 8) * 0xC);
    create(c, P(A(0)), P(A(1)), P(A(3)), P(A(2)));
    unlock();
}
static void h_DestroyNetwork(Ctx *c) { lock(); enter(c, "DestroyNetwork"); if (g_state == ST_AP_CREATED) set_state(ST_AP); ret(c, 0); unlock(); }
static void h_SetAdvertiseData(Ctx *c) {                  /* (const void *, size_t) */
    lock(); enter(c, "SetAdvertiseData");
    size_t n = (size_t)A(1); if (n > sizeof g_adv) n = sizeof g_adv;
    if (A(0) && n) { memcpy(g_adv, P(A(0)), n); hex("advertise data", g_adv, n); }
    g_adv_n = (uint16_t)n;
    if (g_state == ST_AP_CREATED) { memcpy(g_net + 0x50 + 0x21A, &g_adv_n, 2); memset(g_net + 0x50 + 0x21C, 0, 0x180); memcpy(g_net + 0x50 + 0x21C, g_adv, n); }
    ret(c, 0); unlock();
}
static void h_SetStationAcceptPolicy(Ctx *c) { lock(); enter(c, "SetStationAcceptPolicy"); LOG("  policy %u", (unsigned)A(0)); g_net[0x50 + 0x12] = (uint8_t)A(0); ret(c, 0); unlock(); }
static void h_AddAcceptFilterEntryMac(Ctx *c) { lock(); enter(c, "AddAcceptFilterEntry(MacAddress)"); ret(c, 0); unlock(); }
static void h_AddAcceptFilterEntryNode(Ctx *c) { lock(); enter(c, "AddAcceptFilterEntry(NodeInfo)"); ret(c, 0); unlock(); }
static void h_Reject(Ctx *c) { lock(); enter(c, "Reject"); LOG("  address 0x%08x", (unsigned)A(0)); ret(c, 0); unlock(); }

/* ---------------------------------------------------------------- station (joining) */
static void h_OpenStation(Ctx *c) { lock(); enter(c, "OpenStation"); if (need(c, ST_INIT)) { set_state(ST_STATION); ret(c, 0); } unlock(); }
static void h_CloseStation(Ctx *c) { lock(); enter(c, "CloseStation"); if (g_state == ST_STATION || g_state == ST_STATION_CONNECTED) set_state(ST_INIT); ret(c, 0); unlock(); }
static void scan(Ctx *c, const char *fn) {                /* (NetworkInfo *out, int *count, int bufferCount, const ScanFilter &, int channel) */
    lock(); enter(c, fn);
    LOG("  buffer for %d networks, channel %d", (int)A(2), (int)A(4));
    if (A(3)) { log_intent("ScanFilter intent", P(A(3))); uint32_t f; memcpy(&f, P(A(3)) + 0x5C, 4); LOG("  ScanFilter flag 0x%x", f); hex("ScanFilter", P(A(3)), 0x60); }
    if (A(1)) { int z = 0; memcpy(P(A(1)), &z, 4); }
    if (!(g_state == ST_STATION || g_state == ST_AP || g_state == ST_AP_CREATED)) { ret(c, RES_INVALID_STATE); unlock(); return; }
    if (g_link == INVALID_SOCKET) { LOG("  -> 0 networks (nobody else here)"); ret(c, 0); unlock(); return; }
    g_noffers = 0;
    link_probe();
    unlock();
    mpj_core_release(); Sleep(300); mpj_core_acquire();              /* answers arrive on the link thread */
    lock();
    int n = g_noffers < (int)A(2) ? g_noffers : (int)A(2);
    for (int i = 0; i < n; i++) memcpy(P(A(0)) + 0x480 * i, g_offers[i].net, 0x480);
    if (A(1)) memcpy(P(A(1)), &n, 4);
    LOG("  -> %d network(s) over the ldn link", n);
    for (int i = 0; i < n; i++) log_netinfo("found", g_offers[i].net);
    ret(c, 0);
    unlock();
}
static void h_Scan(Ctx *c) { scan(c, "Scan"); }
static void h_ScanPrivate(Ctx *c) { scan(c, "ScanPrivate"); }
/* station: ask the host of `net` (found by the last scan) to let us in; called with the lock held */
static void link_join(Ctx *c, const uint8_t *net, const uint8_t *user, uint16_t version) {
    if (g_state != ST_STATION || g_link == INVALID_SOCKET) { ret(c, g_link == INVALID_SOCKET ? RES_CONNECT_FAILED : RES_INVALID_STATE); return; }
    int at = -1;
    for (int i = 0; i < g_noffers; i++) if (!memcmp(g_offers[i].net + 0x10, net + 0x10, 0x10)) at = i;
    if (at < 0) { LOG("  not among the scanned networks"); ret(c, RES_CONNECT_FAILED); return; }
    g_host_real = g_offers[at].real; g_host_inst = g_offers[at].inst;
    uint8_t b[64]; int k = link_hdr(b, 3); b[k++] = (uint8_t)inst();
    my_mac(b + k); k += 6; memcpy(b + k, user, 0x20); k += 0x20; memcpy(b + k, &version, 2); k += 2;
    memcpy(b + k, &g_local_chara, 2); k += 2;                       /* this player's character (newer copies only) */
    InterlockedExchange(&g_welcomed, 0);
    for (int tries = 0; tries < 10 && !g_welcomed; tries++) {
        link_send(g_host_real, (uint16_t)(LINK_PORT + g_host_inst), b, k);
        unlock(); mpj_core_release(); Sleep(200); mpj_core_acquire(); lock();
    }
    if (!g_welcomed) { LOG("  no answer from the host"); ret(c, RES_CONNECT_FAILED); return; }
    set_state(ST_STATION_CONNECTED);
    ret(c, 0);
}
static void h_Connect(Ctx *c) {                           /* (const NetworkInfo &, const SecurityConfig &, const UserConfig &, int version[, ConnectOption]) */
    lock(); enter(c, "Connect");
    log_netinfo("NetworkInfo to connect to", P(A(0))); log_seccfg(P(A(1))); log_user(P(A(2)));
    LOG("  local communication version %d, option 0x%x", (int)A(3), (unsigned)A(4));
    link_join(c, P(A(0)), P(A(2)), (uint16_t)A(3));
    unlock();
}
static void h_ConnectPrivate(Ctx *c) {                    /* (NetworkConfig &, SecurityConfig &, SecurityParameter &, UserConfig &, int version, ConnectOption) */
    lock(); enter(c, "ConnectPrivate");
    log_netcfg(P(A(0))); log_seccfg(P(A(1))); hex("SecurityParameter", P(A(2)), 0x20); log_user(P(A(3)));
    LOG("  local communication version %d, option 0x%x", (int)A(4), (unsigned)A(5));
    {   /* the network with this session id among the last scan's offers */
        const uint8_t *want = NULL;
        for (int i = 0; i < g_noffers; i++) if (!memcmp(g_offers[i].net + 0x10, P(A(2)) + 0x10, 0x10)) want = g_offers[i].net;
        if (!want && g_noffers) want = g_offers[0].net;
        if (want) { static uint8_t copy[0x480]; memcpy(copy, want, 0x480); link_join(c, copy, P(A(3)), (uint16_t)A(4)); }
        else ret(c, RES_CONNECT_FAILED);
    }
    unlock();
}
static void h_Disconnect(Ctx *c) {
    lock(); enter(c, "Disconnect");
    if (g_state == ST_STATION_CONNECTED) {
        uint8_t b[16]; int k = link_hdr(b, 6); memcpy(b + k, &g_my_ip, 4); k += 4;
        link_send(g_host_real, (uint16_t)(LINK_PORT + g_host_inst), b, k);
        memset(g_nodes, 0, sizeof g_nodes);
        set_state(ST_STATION);
    }
    ret(c, 0); unlock();
}

/* ---------------------------------------------------------------- what the network is */
static void h_GetNetworkInfo(Ctx *c) {                    /* (NetworkInfo *) */
    lock();
    static int logged;
    if (g_state != ST_AP_CREATED && g_state != ST_STATION_CONNECTED) { enter(c, "GetNetworkInfo"); ret(c, RES_INVALID_STATE); unlock(); return; }
    memcpy(P(A(0)), g_net, sizeof g_net);
    if (!logged++) { enter(c, "GetNetworkInfo"); log_netinfo("NetworkInfo given", g_net); }
    ret(c, 0); unlock();
}
static void h_GetIpv4Address(Ctx *c) {                    /* (Ipv4Address *, SubnetMask *) */
    lock();
    static int logged;
    if (!logged++) enter(c, "GetIpv4Address");
    if (g_state != ST_AP_CREATED && g_state != ST_STATION_CONNECTED) { ret(c, RES_INVALID_STATE); unlock(); return; }
    if (A(0)) memcpy(P(A(0)), &g_my_ip, 4);
    if (A(1)) memcpy(P(A(1)), &MY_MASK, 4);
    ret(c, 0); unlock();
}
static void h_GetSecurityParameter(Ctx *c) {              /* (SecurityParameter *) */
    lock(); enter(c, "GetSecurityParameter");
    if (g_state != ST_AP_CREATED && g_state != ST_STATION_CONNECTED) { ret(c, RES_INVALID_STATE); unlock(); return; }
    memcpy(P(A(0)), g_net + 0x50, 0x10); memcpy(P(A(0)) + 0x10, g_net + 0x10, 0x10);
    ret(c, 0); unlock();
}

#define L(n) "_ZN2nn3ldn" n
const HleEntry hle_ldn_table[] = {
    {L("10InitializeEv"), h_Initialize},
    {L("8FinalizeEv"), h_Finalize},
    {L("8GetStateEv"), h_GetState},
    {L("22AttachStateChangeEventEPNS_2os15SystemEventTypeE"), h_AttachStateChangeEvent},
    {L("19GetDisconnectReasonEv"), h_GetDisconnectReason},
    {L("15OpenAccessPointEv"), h_OpenAccessPoint},
    {L("16CloseAccessPointEv"), h_CloseAccessPoint},
    {L("13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE"), h_CreateNetwork},
    {L("20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE"), h_CreateNetworkPrivate},
    {L("14DestroyNetworkEv"), h_DestroyNetwork},
    {L("16SetAdvertiseDataEPKvm"), h_SetAdvertiseData},
    {L("22SetStationAcceptPolicyENS0_12AcceptPolicyE"), h_SetStationAcceptPolicy},
    {L("20AddAcceptFilterEntryENS0_10MacAddressE"), h_AddAcceptFilterEntryMac},
    {L("20AddAcceptFilterEntryERKNS0_8NodeInfoE"), h_AddAcceptFilterEntryNode},
    {L("6RejectENS0_11Ipv4AddressE"), h_Reject},
    {L("11OpenStationEv"), h_OpenStation},
    {L("12CloseStationEv"), h_CloseStation},
    {L("4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi"), h_Scan},
    {L("11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi"), h_ScanPrivate},
    {L("7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE"), h_Connect},
    {L("7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEi"), h_Connect},
    {L("14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE"), h_ConnectPrivate},
    {L("10DisconnectEv"), h_Disconnect},
    {L("14GetNetworkInfoEPNS0_11NetworkInfoE"), h_GetNetworkInfo},
    {L("14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE"), h_GetIpv4Address},
    {L("20GetSecurityParameterEPNS0_17SecurityParameterE"), h_GetSecurityParameter},
    {NULL, NULL}
};
