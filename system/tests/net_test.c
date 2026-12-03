/* SPDX-License-Identifier: GPL-3.0-or-later
 * Unit test of the real UDP sockets in hle_net.c (Pia track step 2): the nn::socket handlers are called by name from
 * hle_net_table with guest-style arguments (Horizon sockaddr_in, Linux errnos) on 127.0.0.1. MPJ_NIFM_FAKE is set by
 * the test (real sockets exist only with it). No game files. Run: <build>\mpj_net_test.exe  (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static HleFn fn(const char *name) {
    for (const HleEntry *e = hle_net_table; e->name; e++) if (!strcmp(e->name, name)) return e->fn;
    printf("FAIL: no handler %s\n", name); exit(2);
}
static Ctx g;
static int64_t call(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    memset(&g, 0, sizeof g);
    g.x[0] = a0; g.x[1] = a1; g.x[2] = a2; g.x[3] = a3; g.x[4] = a4; g.x[5] = a5; g.x[30] = 0x1234;
    fn(name)(&g);
    return (int64_t)g.x[0];
}
static int errno_now(void) { return (int)call("_ZN2nn6socket12GetLastErrnoEv", 0, 0, 0, 0, 0, 0); }
static void sa(uint8_t *b, uint32_t ip, uint16_t port) {        /* Horizon sockaddr_in */
    memset(b, 0, 16); b[0] = 16; b[1] = 2; b[2] = (uint8_t)(port >> 8); b[3] = (uint8_t)port;
    b[4] = (uint8_t)(ip >> 24); b[5] = (uint8_t)(ip >> 16); b[6] = (uint8_t)(ip >> 8); b[7] = (uint8_t)ip;
}
#define P(x) ((uint64_t)(uintptr_t)(x))
#define SOCKET_FN "_ZN2nn6socket6SocketEiii"
#define BIND "_ZN2nn6socket4BindEiPK8sockaddrj"
#define SENDTO "_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj"
#define RECVFROM "_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj"
#define POLL "_ZN2nn6socket4PollEP6pollfdmi"
#define CLOSE "_ZN2nn6socket5CloseEi"

int main(void) {
    char tmp[MAX_PATH], work[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_net_test_%lu", tmp, GetCurrentProcessId());
    CreateDirectoryA(work, NULL);
    mpj_log_open(work);
    mpj_thread_adopt(44);
    _putenv("MPJ_NIFM_FAKE=1");

    CHECK(call(SOCKET_FN, 2, 1, 6, 0, 0, 0) == -1, "TCP socket still refused");
    int64_t a = call(SOCKET_FN, 2, 2, 17, 0, 0, 0), b = call(SOCKET_FN, 2, 2, 0, 0, 0, 0);
    CHECK(a >= 0x200 && b >= 0x200 && a != b, "two UDP sockets");
    uint8_t addr[16], from[16]; uint32_t flen = 16;
    sa(addr, 0x7F000001u, 0);
    CHECK(call(BIND, (uint64_t)a, P(addr), 16, 0, 0, 0) == 0, "bind a to 127.0.0.1:0");
    sa(addr, 0xA9FE0001u, 0);                                   /* an ldn address: bound to all host addresses */
    CHECK(call(BIND, (uint64_t)b, P(addr), 16, 0, 0, 0) == 0, "bind b to 169.254.0.1:0");
    memset(addr, 0, sizeof addr); flen = 16;
    CHECK(call("nnsocketGetSockName", (uint64_t)b, P(addr), P(&flen), 0, 0, 0) == 0, "GetSockName b");
    uint16_t bport = (uint16_t)(addr[2] << 8 | addr[3]);
    CHECK(addr[1] == 2 && bport != 0 && addr[4] == 169 && addr[5] == 254, "b's name: ldn address, a real port");
    memset(addr, 0, sizeof addr); flen = 16;
    call("nnsocketGetSockName", (uint64_t)a, P(addr), P(&flen), 0, 0, 0);
    uint16_t aport = (uint16_t)(addr[2] << 8 | addr[3]);

    /* non-blocking receive on an empty socket */
    CHECK(call("nnsocketFcntl", (uint64_t)b, 4, 0x800, 0, 0, 0) == 0, "F_SETFL O_NONBLOCK");
    CHECK(call("nnsocketFcntl", (uint64_t)b, 3, 0, 0, 0, 0) == 0x800, "F_GETFL shows O_NONBLOCK");
    char buf[64];
    CHECK(call(RECVFROM, (uint64_t)b, P(buf), sizeof buf, 0, P(from), P(&flen)) == -1 && errno_now() == 11, "empty: -1, EAGAIN (11)");

    /* a -> b, Poll, receive */
    sa(addr, 0x7F000001u, bport);
    const char msg[] = "pia over winsock";
    CHECK(call(SENDTO, (uint64_t)a, P(msg), sizeof msg, 0, P(addr), 16) == (int64_t)sizeof msg, "SendTo a -> b");
    struct { int32_t fd; int16_t ev, rev; } pf[2] = {{(int32_t)b, 1, 0}, {-1, 1, 0}};
    CHECK(call(POLL, P(pf), 2, 2000, 0, 0, 0) == 1 && (pf[0].rev & 1), "Poll: b readable");
    memset(buf, 0, sizeof buf); memset(from, 0, sizeof from); flen = 16;
    int64_t n = call(RECVFROM, (uint64_t)b, P(buf), sizeof buf, 0, P(from), P(&flen));
    CHECK(n == (int64_t)sizeof msg && !memcmp(buf, msg, sizeof msg), "RecvFrom b: the datagram");
    CHECK(from[1] == 2 && from[4] == 127 && (uint16_t)(from[2] << 8 | from[3]) == aport && flen == 16, "sender = a (127.0.0.1, a's port)");

    /* blocking receive with a time-out (SO_RCVTIMEO 0.2 s) */
    call("nnsocketFcntl", (uint64_t)b, 4, 0, 0, 0, 0);
    int64_t tv[2] = {0, 200000};
    CHECK(call("_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", (uint64_t)b, 0xFFFF, 0x1006, P(tv), 16, 0) == 0, "SO_RCVTIMEO");
    ULONGLONG t0 = GetTickCount64();
    CHECK(call(RECVFROM, (uint64_t)b, P(buf), sizeof buf, 0, P(from), P(&flen)) == -1 && errno_now() == 11, "blocking receive times out: EAGAIN");
    ULONGLONG el = GetTickCount64() - t0;
    CHECK(el >= 150 && el < 1500, "time-out about 0.2 s");

    /* Poll with nothing to read times out */
    pf[0].rev = 0;
    CHECK(call(POLL, P(pf), 1, 50, 0, 0, 0) == 0, "Poll times out");

    CHECK(call(CLOSE, (uint64_t)a, 0, 0, 0, 0, 0) == 0 && call(CLOSE, (uint64_t)b, 0, 0, 0, 0, 0) == 0, "Close both");
    CHECK(call(SENDTO, (uint64_t)a, P(msg), sizeof msg, 0, P(addr), 16) == -1, "closed fd refused");

    printf("%d of %d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
