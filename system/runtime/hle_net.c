/* SPDX-License-Identifier: GPL-3.0-or-later
 * Networking. Offline by default; MPJ_NIFM_FAKE=1 (test aid) reports a network and opens real UDP sockets (Pia track).
 *   nn::nifm: no network is available, no request is ever accepted.
 *   nn::socket / nn::ssl: initialise and finalise succeed; no socket is ever opened (nothing reaches them while
 *   nifm reports no network - if something does, its call stops with a report). */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
/* ws2tcpip.h maps these names to its own functions; here they are the guest API handlers */
#undef GetAddrInfo
#undef FreeAddrInfo
#undef InetPton
#undef InetNtop
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define NO_NETWORK 0x2586Eu               /* nifm 110-0300: network not available (UNVERIFIED code) */

/* each nifm call is logged the first time it comes from a given return address (mpj.log): which game screens ask for the network */
static void seen(Ctx *c, const char *what) {
    static uint64_t lr[64]; static int n;
    uint64_t a = c->x[30];
    for (int i = 0; i < n; i++) if (lr[i] == a) return;
    if (n < 64) lr[n++] = a;
    mpj_log("nn::nifm: %s (from 0x%llx at %.1f s)", what, (unsigned long long)a, mpj_uptime());
}
#define LOGGED(fn, body) static void fn(Ctx *c) { seen(c, #fn); body; }
static void ok(Ctx *c) { c->x[0] = 0; }
/* MPJ_NIFM_FAKE=1 (test aid, M10 C2): nifm says a network is there (a made-up 10.0.0.2/24), to see where the game goes
 * next. No socket is opened: the game's first network call after that stops with a report. */
int mpj_net_fake(void) { static int f = -1; if (f < 0) { f = getenv("MPJ_NIFM_FAKE") != NULL; if (f) mpj_log("nn::nifm: MPJ_NIFM_FAKE: a network is reported (test aid, no real connection)"); } return f; }
static void put_addr(uint64_t a, uint32_t v) { if (a) { uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; memcpy((void *)(uintptr_t)a, b, 4); } }
static void ip_config(Ctx *c) {
    if (!mpj_net_fake()) { c->x[0] = NO_NETWORK; return; }
    put_addr(c->x[0], 0x0A000002u); put_addr(c->x[1], 0xFFFFFF00u); put_addr(c->x[2], 0x0A000001u); put_addr(c->x[3], 0x0A000001u); put_addr(c->x[4], 0);
    c->x[0] = 0;
}
LOGGED(IsNetworkAvailable, c->x[0] = mpj_net_fake())
LOGGED(IsNetworkRequestOnHold, c->x[0] = 0)
LOGGED(SubmitNetworkRequest, (void)0)
LOGGED(CancelNetworkRequest, (void)0)
LOGGED(SetLocalNetworkMode, mpj_log("  local network mode %d", (int)(c->x[0] & 1)))
LOGGED(GetCurrentIpConfigInfo, ip_config(c))
LOGGED(GetCurrentProxySetting, c->x[0] = mpj_net_fake() ? 0 : NO_NETWORK)
LOGGED(HandleNetworkRequestErrorResult, c->x[0] = mpj_net_fake() ? 0 : NO_NETWORK)

/* ---------------------------------------------------------------- nn::socket / nn::ssl (online research step 2)
 * No socket is opened yet: each call is logged once per return address (mpj.log, "nn::socket:") and fails the way a
 * console without a network answers (-1, errno ENETDOWN). The byte-order and address-text helpers work. */
#define S_ENETDOWN 50                      /* BSD errno, as nn::socket uses (UNVERIFIED for this SDK) */
#define SSL_FAIL 0xD87Bu                   /* ssl 123-0108 (UNVERIFIED code): nothing to talk to */
static void sock_seen(Ctx *c, const char *what) {
    static uint64_t lr[128]; static int n; static SRWLOCK l = SRWLOCK_INIT;
    uint64_t a = c->x[30];
    AcquireSRWLockExclusive(&l);
    int found = 0;
    for (int i = 0; i < n; i++) if (lr[i] == a) { found = 1; break; }
    if (!found && n < 128) lr[n++] = a;
    ReleaseSRWLockExclusive(&l);
    if (!found) mpj_log("%s (x0 %llx x1 %llx x2 %llx x3 %llx, from 0x%llx at %.1f s)", what, (unsigned long long)c->x[0], (unsigned long long)c->x[1],
                        (unsigned long long)c->x[2], (unsigned long long)c->x[3], (unsigned long long)a, mpj_uptime());
}
static _Thread_local int t_errno;                  /* nn::socket::GetLastErrno of this thread */
#define SFAIL(fn) static void fn(Ctx *c) { sock_seen(c, "nn::socket::" #fn ": no network, -1"); t_errno = S_ENETDOWN; c->x[0] = (uint64_t)(int64_t)-1; }
static void TcpSocket(Ctx *c) {                  /* every socket that is not a real UDP one */
    sock_seen(c, "nn::socket::Socket: no network, -1"); t_errno = S_ENETDOWN; c->x[0] = (uint64_t)(int64_t)-1;
}

/* EventFd: a wake-up counter the SDK's network clients (NPLN) keep beside their sockets; without one they abort().
 * Here it lives on the host: a counter and a Windows event per fd (fds 0x100..; no real socket exists yet, so Poll only
 * ever sees these). Flags as Linux / Horizon bsd: 1 = semaphore, 4 = non-blocking (UNVERIFIED for this SDK). Blocking
 * reads and Poll give the core away while they wait. */
#define S_EAGAIN 11
#define EFD_BASE 0x100
#define EFD_MAX 64
static struct { int used, flags; uint64_t count; HANDLE ev; } g_efd[EFD_MAX];
static SRWLOCK g_efd_lock = SRWLOCK_INIT;
static int efd_index(uint64_t fd) { int i = (int)fd - EFD_BASE; return i >= 0 && i < EFD_MAX && g_efd[i].used ? i : -1; }
static void set_err(Ctx *c, int e) { t_errno = e; c->x[0] = (uint64_t)(int64_t)-1; }

static void EventFd(Ctx *c) {                         /* (u64 initval, EventFdFlags) -> fd */
    AcquireSRWLockExclusive(&g_efd_lock);
    int i = 0;
    while (i < EFD_MAX && g_efd[i].used) i++;
    if (i < EFD_MAX) {
        g_efd[i].used = 1; g_efd[i].flags = (int)c->x[1]; g_efd[i].count = c->x[0];
        if (!g_efd[i].ev) g_efd[i].ev = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (g_efd[i].count) SetEvent(g_efd[i].ev); else ResetEvent(g_efd[i].ev);
    }
    ReleaseSRWLockExclusive(&g_efd_lock);
    sock_seen(c, "nn::socket::EventFd: host counter");
    if (i == EFD_MAX) { set_err(c, 24); return; }     /* EMFILE */
    c->x[0] = (uint64_t)(EFD_BASE + i);
}
static void EventFdWrite(Ctx *c) {                    /* (fd, u64 value) -> 0 */
    AcquireSRWLockExclusive(&g_efd_lock);
    int i = efd_index(c->x[0]);
    if (i >= 0) { g_efd[i].count += c->x[1]; if (g_efd[i].count) SetEvent(g_efd[i].ev); }
    ReleaseSRWLockExclusive(&g_efd_lock);
    if (i < 0) { set_err(c, 9); return; }             /* EBADF */
    c->x[0] = 0;
}
static void EventFdRead(Ctx *c) {                     /* (fd, u64 *value) -> 0 */
    for (;;) {
        AcquireSRWLockExclusive(&g_efd_lock);
        int i = efd_index(c->x[0]);
        if (i < 0) { ReleaseSRWLockExclusive(&g_efd_lock); set_err(c, 9); return; }
        if (g_efd[i].count) {
            uint64_t v = (g_efd[i].flags & 1) ? 1 : g_efd[i].count;
            g_efd[i].count -= v;
            if (!g_efd[i].count) ResetEvent(g_efd[i].ev);
            ReleaseSRWLockExclusive(&g_efd_lock);
            if (c->x[1]) memcpy((void *)(uintptr_t)c->x[1], &v, 8);
            c->x[0] = 0;
            return;
        }
        HANDLE ev = g_efd[i].ev;
        int nonblock = g_efd[i].flags & 4;
        ReleaseSRWLockExclusive(&g_efd_lock);
        if (nonblock) { set_err(c, S_EAGAIN); return; }
        mpj_core_release();
        WaitForSingleObject(ev, INFINITE);
        mpj_core_acquire();
    }
}

/* ---------------------------------------------------------------- real UDP (Pia track step 2, NOTES)
 * Under MPJ_NIFM_FAKE=1 an AF_INET datagram socket is a real Winsock socket (fds 0x200..). TCP and other kinds keep
 * failing. Horizon bsd ABI (UNVERIFIED, public emulator descriptions): sockaddr_in {u8 len, u8 family 2, u16 port BE,
 * u32 addr}, Linux errnos, SOL_SOCKET 0xffff, O_NONBLOCK 0x800, MSG_DONTWAIT 0x80. The ldn network 169.254.0.0/16
 * (hle_ldn.c) is mapped onto the PC's own network: binds go to INADDR_ANY, ldn broadcasts to 255.255.255.255. */
#define SK_BASE 0x200
#define SK_MAX 64
#define S_EBADF 9
#define S_EINVAL 22
#define S_EMFILE 24
#define S_EMSGSIZE 90
#define S_EAFNOSUPPORT 97
#define S_ONONBLOCK 0x800
#define S_MSG_DONTWAIT 0x80
static struct { int used, nonblock; SOCKET s; WSAEVENT ev; uint32_t bound_ip; uint16_t port, gport; uint32_t rcvtimeo_ms, sends, recvs; } g_sk[SK_MAX];
/* the ldn link's node table (hle_ldn.c, A-prime step 3): several copies on one PC move the game's ports by 10 x instance */
int mpj_ldn_inst(void);
int mpj_ldn_route_to(uint32_t ldn, uint32_t *real_net, int *node_inst);
int mpj_ldn_broadcast_targets(uint32_t *real_net, int *node_inst, int max);
int mpj_ldn_route_from(uint32_t real_net, uint16_t port, uint32_t *ldn, uint16_t *gport);
static SRWLOCK g_sk_lock = SRWLOCK_INIT;
static int sk_index(uint64_t fd) { int i = (int)fd - SK_BASE; return i >= 0 && i < SK_MAX && g_sk[i].used ? i : -1; }
static int ldn_addr(uint32_t ip) { return (ip & 0xFFFF0000u) == 0xA9FE0000u; }         /* host order */
/* MPJ_SOCKET_LOG_ALL=1 (diagnostic): no 400-line cap, and every SendTo / RecvFrom except the 61-byte keep-alives after
 * the per-socket first 300 (keep-alives included), with the time */
static int sock_log_all(void) {
    static int v = -1;
    if (v < 0) { v = getenv("MPJ_SOCKET_LOG_ALL") != NULL; if (v) mpj_log_to("socket.log", "MPJ_SOCKET_LOG_ALL: every SendTo / RecvFrom is logged"); }
    return v;
}
#define SLOG(...) do { static volatile LONG n_; if (InterlockedIncrement(&n_) <= (sock_log_all() ? 200000 : 400)) mpj_log_to("socket.log", __VA_ARGS__); } while (0)
static int wsa_ready(void) {
    static volatile LONG st;                     /* 0 not yet, 1 ok, 2 failed */
    if (st == 0) { WSADATA w; LONG r = WSAStartup(MAKEWORD(2, 2), &w) == 0 ? 1 : 2; InterlockedCompareExchange(&st, r, 0); }
    return st == 1;
}
static int wsa_errno(int e) {
    switch (e) {
    case WSAEWOULDBLOCK: return S_EAGAIN;
    case WSAEMSGSIZE: return S_EMSGSIZE;
    case WSAEINVAL: return S_EINVAL;
    case WSAEADDRINUSE: return 98;
    case WSAEADDRNOTAVAIL: return 99;
    case WSAENETUNREACH: return 101;
    case WSAEHOSTUNREACH: return 113;
    case WSAEACCES: return 13;
    default: return S_EINVAL;
    }
}
/* guest sockaddr_in -> host-order ip / port */
static int guest_sa(uint64_t a, uint32_t alen, uint32_t *ip, uint16_t *port) {
    if (!a || alen < 8) return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    if (p[1] != 2) return 0;
    *port = (uint16_t)(p[2] << 8 | p[3]);
    *ip = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
    return 1;
}
static void put_sa(uint64_t a, uint64_t alenp, uint32_t ip, uint16_t port) {
    if (!a) return;
    uint32_t cap = 16;
    if (alenp) memcpy(&cap, (void *)(uintptr_t)alenp, 4);
    uint8_t b[16] = {16, 2, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip};
    memcpy((void *)(uintptr_t)a, b, cap < 16 ? cap : 16);
    if (alenp) { uint32_t l = 16; memcpy((void *)(uintptr_t)alenp, &l, 4); }
}
static void ipstr(uint32_t ip, char *o) { snprintf(o, 16, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255); }

static void Socket(Ctx *c) {                              /* (family, type, protocol) -> fd */
    int fam = (int)c->x[0], type = (int)c->x[1] & 0xFFFF, proto = (int)c->x[2];
    if (!mpj_net_fake() || fam != 2 || type != 2 || (proto != 0 && proto != 17) || !wsa_ready()) { TcpSocket(c); return; }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { SLOG("Socket: host socket() failed %d", WSAGetLastError()); set_err(c, S_EMFILE); return; }
    BOOL off = FALSE; DWORD got = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &got, NULL, NULL);   /* no "reset" from ICMP port unreachable */
    WSAEVENT ev = WSACreateEvent();
    WSAEventSelect(s, ev, FD_READ | FD_WRITE);           /* also makes the host socket non-blocking */
    AcquireSRWLockExclusive(&g_sk_lock);
    int i = 0;
    while (i < SK_MAX && g_sk[i].used) i++;
    if (i < SK_MAX) { memset(&g_sk[i], 0, sizeof g_sk[i]); g_sk[i].used = 1; g_sk[i].s = s; g_sk[i].ev = ev; }
    ReleaseSRWLockExclusive(&g_sk_lock);
    if (i == SK_MAX) { closesocket(s); WSACloseEvent(ev); set_err(c, S_EMFILE); return; }
    sock_seen(c, "nn::socket::Socket: real UDP socket (MPJ_NIFM_FAKE)");
    SLOG("Socket -> fd 0x%x (type 0x%llx, protocol %d, from 0x%llx at %.1f s)", SK_BASE + i, (unsigned long long)c->x[1], proto, (unsigned long long)c->x[30], mpj_uptime());
    c->x[0] = (uint64_t)(SK_BASE + i);
}
/* a call on an fd that is no real socket fails as before (no network) */
#define SK_GET(i, c, name) int i = sk_index((c)->x[0]); if (i < 0) { sock_seen((c), "nn::socket::" name ": no network, -1"); set_err((c), S_ENETDOWN); return; }
static void Bind(Ctx *c) {                                /* (fd, const sockaddr *, len) */
    SK_GET(i, c, "Bind");
    uint32_t ip = 0; uint16_t port = 0;
    if (!guest_sa(c->x[1], (uint32_t)c->x[2], &ip, &port)) { set_err(c, S_EAFNOSUPPORT); return; }
    uint16_t rport = port ? (uint16_t)(port + 10 * mpj_ldn_inst()) : 0;      /* this copy's real port */
    struct sockaddr_in h = {0}; h.sin_family = AF_INET; h.sin_port = htons(rport);
    h.sin_addr.s_addr = (ip == 0 || ldn_addr(ip)) ? htonl(INADDR_ANY) : htonl(ip);
    char t[16]; ipstr(ip, t);
    if (bind(g_sk[i].s, (struct sockaddr *)&h, sizeof h)) {
        int e = WSAGetLastError(); SLOG("Bind fd 0x%llx %s:%u -> host error %d", (unsigned long long)c->x[0], t, port, e); set_err(c, wsa_errno(e)); return;
    }
    struct sockaddr_in b; int bl = sizeof b; getsockname(g_sk[i].s, (struct sockaddr *)&b, &bl);
    g_sk[i].bound_ip = ip; g_sk[i].port = ntohs(b.sin_port); g_sk[i].gport = port ? port : g_sk[i].port;
    SLOG("Bind fd 0x%llx %s:%u -> host port %u%s", (unsigned long long)c->x[0], t, port, g_sk[i].port, ldn_addr(ip) ? " (ldn address: bound to all host addresses)" : "");
    c->x[0] = 0;
}
static void SetSockOpt(Ctx *c) {                          /* (fd, level, option, const void *, len) */
    SK_GET(i, c, "SetSockOpt");
    int level = (int)c->x[1], opt = (int)c->x[2], len = (int)c->x[4], v = 0, applied = 0;
    if (c->x[3] && len >= 4) memcpy(&v, (void *)(uintptr_t)c->x[3], 4);
    int hl = -1, ho = 0;
    if (level == 0xFFFF) switch (opt) {
        case 0x4: hl = SOL_SOCKET; ho = SO_REUSEADDR; break;
        case 0x20: hl = SOL_SOCKET; ho = SO_BROADCAST; break;
        case 0x1001: hl = SOL_SOCKET; ho = SO_SNDBUF; break;
        case 0x1002: hl = SOL_SOCKET; ho = SO_RCVBUF; break;
        case 0x1006: {                                    /* SO_RCVTIMEO: struct timeval {s64 sec, s64 usec} */
            int64_t tv[2] = {0, 0};
            if (c->x[3] && len >= 16) memcpy(tv, (void *)(uintptr_t)c->x[3], 16);
            g_sk[i].rcvtimeo_ms = (uint32_t)(tv[0] * 1000 + tv[1] / 1000); applied = 1; break;
        }
        default: break;
    }
    if (hl >= 0) { setsockopt(g_sk[i].s, hl, ho, (const char *)&v, sizeof v); applied = 1; }
    SLOG("SetSockOpt fd 0x%llx level 0x%x option 0x%x value %d (len %d)%s", (unsigned long long)c->x[0], level, opt, v, len, applied ? "" : " (accepted, not applied)");
    c->x[0] = 0;
}
static void GetSockOpt(Ctx *c) {                          /* (fd, level, option, void *, socklen *) */
    SK_GET(i, c, "GetSockOpt");
    int v = 0;
    if ((int)c->x[1] == 0xFFFF && ((int)c->x[2] == 0x1001 || (int)c->x[2] == 0x1002)) {
        int hl = sizeof v; getsockopt(g_sk[i].s, SOL_SOCKET, (int)c->x[2] == 0x1001 ? SO_SNDBUF : SO_RCVBUF, (char *)&v, &hl);
    }
    if (c->x[3]) memcpy((void *)(uintptr_t)c->x[3], &v, 4);
    if (c->x[4]) { uint32_t l = 4; memcpy((void *)(uintptr_t)c->x[4], &l, 4); }
    c->x[0] = 0;
}
static void Fcntl(Ctx *c) {                               /* (fd, cmd, arg): F_GETFL 3, F_SETFL 4 */
    SK_GET(i, c, "Fcntl");
    int cmd = (int)c->x[1];
    if (cmd == 3) { c->x[0] = g_sk[i].nonblock ? S_ONONBLOCK : 0; return; }
    if (cmd == 4) {
        g_sk[i].nonblock = ((int)c->x[2] & S_ONONBLOCK) != 0;
        SLOG("Fcntl fd 0x%llx F_SETFL 0x%x (non-blocking %d)", (unsigned long long)c->x[0], (int)c->x[2], g_sk[i].nonblock);
        c->x[0] = 0; return;
    }
    SLOG("Fcntl fd 0x%llx cmd %d (accepted)", (unsigned long long)c->x[0], cmd);
    c->x[0] = 0;
}
static void GetSockName(Ctx *c) {                         /* (fd, sockaddr *, socklen *) */
    SK_GET(i, c, "GetSockName");
    put_sa(c->x[1], c->x[2], g_sk[i].bound_ip, g_sk[i].gport ? g_sk[i].gport : g_sk[i].port);
    c->x[0] = 0;
}
/* waits until the socket's event fires or ms pass, with the core given away */
static void sk_wait(int i, DWORD ms) {
    WSAEVENT ev = g_sk[i].ev;
    mpj_core_release();
    WSAWaitForMultipleEvents(1, &ev, FALSE, ms, FALSE);
    mpj_core_acquire();
}
static void SendTo(Ctx *c) {                              /* (fd, const void *, size, flags, const sockaddr *, len) */
    SK_GET(i, c, "SendTo");
    uint32_t ip = 0; uint16_t port = 0;
    if (!guest_sa(c->x[4], (uint32_t)c->x[5], &ip, &port)) { set_err(c, S_EINVAL); return; }
    char t[16]; ipstr(ip, t);
    uint32_t hip = ip;
    if (ldn_addr(ip)) {                                                  /* through the ldn link's node table */
        uint32_t real[8]; int ni[8], nt = 0;
        if ((ip & 0xFFFFu) == 0xFFFFu) nt = mpj_ldn_broadcast_targets(real, ni, 8);
        else if (mpj_ldn_route_to(ip, &real[0], &ni[0])) nt = 1;
        if (!nt) {
            static volatile LONG said;
            if (InterlockedIncrement(&said) <= 20) SLOG("SendTo fd 0x%llx %u bytes to ldn %s:%u: no node there, dropped (reported sent)", (unsigned long long)c->x[0], (unsigned)c->x[2], t, port);
            c->x[0] = c->x[2]; return;
        }
        int sent = -1;
        for (int k = 0; k < nt; k++) {
            struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)(port + 10 * ni[k])); a.sin_addr.s_addr = real[k];
            int r = sendto(g_sk[i].s, (const char *)(uintptr_t)c->x[1], (int)c->x[2], 0, (struct sockaddr *)&a, sizeof a);
            if (r >= 0) sent = r;
            if (++g_sk[i].sends <= 300 || sock_log_all()) { char rt[16]; ipstr(ntohl(real[k]), rt); SLOG("%.2f s SendTo fd 0x%llx %d bytes to ldn %s:%u -> %s:%u", mpj_uptime(), (unsigned long long)c->x[0], r, t, port, rt, port + 10 * ni[k]); }
        }
        c->x[0] = (uint64_t)(sent >= 0 ? sent : (int64_t)c->x[2]);
        return;
    }
    struct sockaddr_in h = {0}; h.sin_family = AF_INET; h.sin_port = htons(port); h.sin_addr.s_addr = htonl(hip);
    if (hip == 0xFFFFFFFFu) { BOOL on = TRUE; setsockopt(g_sk[i].s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof on); }
    for (;;) {
        int n = sendto(g_sk[i].s, (const char *)(uintptr_t)c->x[1], (int)c->x[2], 0, (struct sockaddr *)&h, sizeof h);
        if (n >= 0) {
            if (++g_sk[i].sends <= 300) SLOG("SendTo fd 0x%llx %d bytes to %s:%u%s", (unsigned long long)c->x[0], n, t, port, hip != ip ? " (as LAN broadcast)" : "");
            c->x[0] = (uint64_t)n; return;
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK || g_sk[i].nonblock || (c->x[3] & S_MSG_DONTWAIT)) {
            SLOG("SendTo fd 0x%llx to %s:%u -> host error %d", (unsigned long long)c->x[0], t, port, e); set_err(c, wsa_errno(e)); return;
        }
        sk_wait(i, 10);
    }
}
static void RecvFrom(Ctx *c) {                            /* (fd, void *, size, flags, sockaddr *, socklen *) */
    SK_GET(i, c, "RecvFrom");
    ULONGLONG t0 = GetTickCount64();
    for (;;) {
        struct sockaddr_in h; int hl = sizeof h;
        int n = recvfrom(g_sk[i].s, (char *)(uintptr_t)c->x[1], (int)c->x[2], 0, (struct sockaddr *)&h, &hl);
        int e = n < 0 ? WSAGetLastError() : 0;
        if (n >= 0 || e == WSAEMSGSIZE) {
            if (n < 0) n = (int)c->x[2];                              /* datagram cut to the buffer, as BSD does */
            uint32_t ip = ntohl(h.sin_addr.s_addr); uint16_t port = ntohs(h.sin_port);
            {   uint32_t lip; uint16_t gp;                                   /* a node of the ldn network: its ldn address */
                if (mpj_ldn_route_from(h.sin_addr.s_addr, port, &lip, &gp)) { ip = lip; port = gp; }
            }
            put_sa(c->x[4], c->x[5], ip, port);
            if (++g_sk[i].recvs <= 300 || sock_log_all()) { char t[16]; ipstr(ip, t); SLOG("%.2f s RecvFrom fd 0x%llx %d bytes from %s:%u", mpj_uptime(), (unsigned long long)c->x[0], n, t, port); }
            c->x[0] = (uint64_t)n; return;
        }
        if (e != WSAEWOULDBLOCK) { SLOG("RecvFrom fd 0x%llx -> host error %d", (unsigned long long)c->x[0], e); set_err(c, wsa_errno(e)); return; }
        if (g_sk[i].nonblock || (c->x[3] & S_MSG_DONTWAIT)) { set_err(c, S_EAGAIN); return; }
        DWORD left = 1000;
        if (g_sk[i].rcvtimeo_ms) {
            ULONGLONG el = GetTickCount64() - t0;
            if (el >= g_sk[i].rcvtimeo_ms) { set_err(c, S_EAGAIN); return; }
            left = (DWORD)(g_sk[i].rcvtimeo_ms - el);
        }
        sk_wait(i, left < 10 ? left : 10);
    }
}
static void Shutdown(Ctx *c) { SK_GET(i, c, "Shutdown"); (void)i; c->x[0] = 0; }
static int sk_close(uint64_t fd) {
    AcquireSRWLockExclusive(&g_sk_lock);
    int i = sk_index(fd);
    uint32_t s = 0, r = 0;
    if (i >= 0) { s = g_sk[i].sends; r = g_sk[i].recvs; closesocket(g_sk[i].s); WSACloseEvent(g_sk[i].ev); g_sk[i].used = 0; }
    ReleaseSRWLockExclusive(&g_sk_lock);
    if (i >= 0) SLOG("Close fd 0x%llx (%u sent, %u received)", (unsigned long long)fd, s, r);
    return i >= 0;
}
/* readiness of a real socket for Poll: POLLIN 1 when a datagram waits, POLLOUT 4 when it can send, POLLERR 8 */
static int16_t sk_revents(int i, int16_t ev) {
    WSAPOLLFD p = {g_sk[i].s, 0, 0};
    if (ev & 1) p.events |= POLLRDNORM;
    if (ev & 4) p.events |= POLLWRNORM;
    int16_t r = 0;
    if (p.events && WSAPoll(&p, 1, 0) > 0) { if (p.revents & POLLRDNORM) r |= 1; if (p.revents & POLLWRNORM) r |= 4; if (p.revents & POLLERR) r |= 8; }
    return r;
}

/* Poll(pollfd *, nfds, timeout ms): pollfd = {int fd; short events; short revents}; POLLIN 1, POLLOUT 4, POLLNVAL 0x20 */
static void Poll(Ctx *c) {
    uint8_t *pf = (uint8_t *)(uintptr_t)c->x[0];
    int n = (int)c->x[1], timeout = (int)c->x[2];
    if (n > 64) n = 64;
    sock_seen(c, "nn::socket::Poll: host counters only");
    ULONGLONG t0 = GetTickCount64();
    for (;;) {
        int ready = 0;
        HANDLE wait[64]; int nw = 0;
        AcquireSRWLockShared(&g_efd_lock);
        for (int k = 0; k < n; k++) {
            int32_t fd; int16_t ev, rev = 0;
            memcpy(&fd, pf + 8 * k, 4); memcpy(&ev, pf + 8 * k + 4, 2);
            if (fd < 0) { memcpy(pf + 8 * k + 6, &rev, 2); continue; }
            int i = efd_index((uint64_t)(int64_t)fd), si = sk_index((uint64_t)(int64_t)fd);
            if (si >= 0) { rev = sk_revents(si, ev); if (!rev && nw < 64) wait[nw++] = g_sk[si].ev; }
            else if (i < 0) rev = 0x20;
            else {
                if ((ev & 1) && g_efd[i].count) rev |= 1;
                if (ev & 4) rev |= 4;
                if (!rev) wait[nw++] = g_efd[i].ev;
            }
            memcpy(pf + 8 * k + 6, &rev, 2);
            if (rev) ready++;
        }
        ReleaseSRWLockShared(&g_efd_lock);
        if (ready || timeout == 0) { c->x[0] = (uint64_t)ready; return; }
        DWORD left = INFINITE;
        if (timeout > 0) {
            ULONGLONG el = GetTickCount64() - t0;
            if (el >= (ULONGLONG)timeout) { c->x[0] = 0; return; }
            left = (DWORD)(timeout - el);
        }
        mpj_core_release();
        if (nw) WaitForMultipleObjects((DWORD)nw, wait, FALSE, left > 10 ? 10 : left);   /* sockets: re-checked every 10 ms */
        else Sleep(left == INFINITE ? 1000 : left);
        mpj_core_acquire();
    }
}
static void Close(Ctx *c) {
    if (sk_close(c->x[0])) {
        static volatile LONG bt;                     /* who closes a real socket (first two, mpj.log) */
        if (InterlockedIncrement(&bt) <= 2) { mpj_log("nn::socket::Close of real socket fd 0x%llx from 0x%llx (x19 %llx x20 %llx x21 %llx), guest call chain:", (unsigned long long)c->x[0], (unsigned long long)c->x[30], (unsigned long long)c->x[19], (unsigned long long)c->x[20], (unsigned long long)c->x[21]); mpj_log_backtrace(c); }
        c->x[0] = 0; return;
    }
    AcquireSRWLockExclusive(&g_efd_lock);
    int i = efd_index(c->x[0]);
    if (i >= 0) { g_efd[i].used = 0; g_efd[i].count = 0; ResetEvent(g_efd[i].ev); }
    ReleaseSRWLockExclusive(&g_efd_lock);
    if (i < 0) { sock_seen(c, "nn::socket::Close: not open, -1"); set_err(c, 9); return; }
    c->x[0] = 0;
}
static void GetLastErrno(Ctx *c) { c->x[0] = (uint64_t)(t_errno ? t_errno : S_ENETDOWN); }
static void GetAddrInfo(Ctx *c) {
    char h[128] = "?";
    if (c->x[0]) { strncpy(h, (const char *)(uintptr_t)c->x[0], sizeof h - 1); h[sizeof h - 1] = 0; }
    sock_seen(c, "nn::socket::GetAddrInfo: no network");
    mpj_log("  host name \"%s\"", h);
    { static volatile LONG bt; if (InterlockedIncrement(&bt) <= 3) mpj_log_backtrace(c); }     /* who connects (online step 1) */
    c->x[0] = 8;                           /* EAI_NONAME */
}
static void FreeAddrInfo(Ctx *c) { (void)c; }
static void GAIStrError(Ctx *c) { static const char msg[] = "no network"; c->x[0] = (uint64_t)(uintptr_t)msg; }
static void Htonl(Ctx *c) { uint32_t v = (uint32_t)c->x[0]; c->x[0] = ((v & 0xFFu) << 24) | ((v >> 8 & 0xFFu) << 16) | ((v >> 16 & 0xFFu) << 8) | (v >> 24); }
static void Htons(Ctx *c) { uint16_t v = (uint16_t)c->x[0]; c->x[0] = (uint16_t)((v << 8) | (v >> 8)); }
static void InetPton(Ctx *c) {             /* (family, const char *, void *): IPv4 only */
    unsigned b[4]; const char *t = (const char *)(uintptr_t)c->x[1];
    if (c->x[0] != 2 || !t || sscanf(t, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) != 4) { c->x[0] = 0; return; }
    uint8_t o[4] = {(uint8_t)b[0], (uint8_t)b[1], (uint8_t)b[2], (uint8_t)b[3]};
    memcpy((void *)(uintptr_t)c->x[2], o, 4); c->x[0] = 1;
}
static void InetNtop(Ctx *c) {             /* (family, const void *, char *, size): IPv4 only, returns the buffer */
    if (c->x[0] != 2 || !c->x[1] || !c->x[2]) { c->x[0] = 0; return; }
    const uint8_t *o = (const uint8_t *)(uintptr_t)c->x[1];
    snprintf((char *)(uintptr_t)c->x[2], (size_t)(uint32_t)c->x[3], "%u.%u.%u.%u", o[0], o[1], o[2], o[3]);
    c->x[0] = c->x[2];
}
static void ssl_fail(Ctx *c) { sock_seen(c, "nn::ssl: no network"); c->x[0] = SSL_FAIL; }
/* nn::nsd (which Nintendo server environment, host name rewriting): no nsd:a service here. The console's retail
 * environment is "lp1" (EnvironmentIdentifier = char[8]); ResolveEx(Fqdn *out, const Fqdn &in) keeps the name (Fqdn =
 * char[256]). Logged once per caller. */
static void nsd_env(Ctx *c) { char e[8] = "lp1"; memcpy((void *)(uintptr_t)c->x[0], e, 8); sock_seen(c, "nn::nsd::GetEnvironmentIdentifier: lp1"); c->x[0] = 0; }
static void nsd_resolve(Ctx *c) {
    char n[257] = {0};
    if (c->x[1]) memcpy(n, (const void *)(uintptr_t)c->x[1], 256);
    if (c->x[0]) memcpy((void *)(uintptr_t)c->x[0], n, 256);
    sock_seen(c, "nn::nsd::ResolveEx: name kept");
    mpj_log("  name \"%s\"", n);
    c->x[0] = 0;
}
/* the C names of the same API (nnsocketXxx / nnsslXxx: the NPLN client inside main uses these, with TCP and TLS) */
SFAIL(Accept) SFAIL(Connect) SFAIL(GetPeerName) SFAIL(Listen)
SFAIL(Recv) SFAIL(RecvMsg) SFAIL(Send) SFAIL(SendMsg) SFAIL(ResolverGetOption) SFAIL(ResolverSetOption)
static void SetLastErrno(Ctx *c) { t_errno = (int)c->x[0]; }
static void GetHostByName(Ctx *c) { sock_seen(c, "nn::socket::GetHostByNameWithOptions: no network"); if (c->x[0]) mpj_log("  host name \"%.120s\"", (const char *)(uintptr_t)c->x[0]); c->x[0] = 0; }
static void ssl_c_fail(Ctx *c) { sock_seen(c, "nnssl (C): no network"); c->x[0] = SSL_FAIL; }
#define SO(n) "_ZN2nn6socket" n
#define NI(n) "_ZN2nn4nifm" n
const HleEntry hle_net_table[] = {
    {NI("10InitializeEv"), ok},
    {NI("18IsNetworkAvailableEv"), IsNetworkAvailable},
    {NI("22IsNetworkRequestOnHoldEv"), IsNetworkRequestOnHold},
    {NI("20SubmitNetworkRequestEv"), SubmitNetworkRequest},
    {NI("20CancelNetworkRequestEv"), CancelNetworkRequest},
    {NI("19SetLocalNetworkModeEb"), SetLocalNetworkMode},
    {NI("22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_"), GetCurrentIpConfigInfo},
    {NI("22GetCurrentProxySettingEPNS0_12ProxySettingE"), GetCurrentProxySetting},
    {NI("31HandleNetworkRequestErrorResultEv"), HandleNetworkRequestErrorResult},
    {SO("6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE"), Socket}, {SO("6SocketEiii"), Socket},
    {SO("4BindEiPK8sockaddrj"), Bind}, {SO("4BindEiPKNS0_8SockAddrEj"), Bind},
    {SO("10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj"), SetSockOpt}, {SO("4PollEP6pollfdmi"), Poll},
    {SO("6SendToEiPKvmNS0_7MsgFlagEPKNS0_8SockAddrEj"), SendTo}, {SO("6SendToEiPKvmiPK8sockaddrj"), SendTo},
    {SO("8RecvFromEiPvmNS0_7MsgFlagEPNS0_8SockAddrEPj"), RecvFrom}, {SO("8RecvFromEiPvmiP8sockaddrPj"), RecvFrom},
    {SO("5CloseEi"), Close}, {SO("8ShutdownEii"), Shutdown},
    {SO("7EventFdEmNS0_12EventFdFlagsE"), EventFd}, {SO("11EventFdReadEiPm"), EventFdRead}, {SO("12EventFdWriteEim"), EventFdWrite},
    {SO("12GetLastErrnoEv"), GetLastErrno}, {SO("12GetLastErrorEv"), GetLastErrno},
    {SO("11GetAddrInfoEPKcS2_PK8addrinfoPPS3_"), GetAddrInfo}, {SO("11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_"), GetAddrInfo},
    {SO("12FreeAddrInfoEP8addrinfo"), FreeAddrInfo}, {SO("12FreeAddrInfoEPNS0_8AddrInfoE"), FreeAddrInfo},
    {SO("11GAIStrErrorENS0_7AiErrnoE"), GAIStrError},
    {SO("9InetHtonlEj"), Htonl}, {SO("9InetNtohlEj"), Htonl}, {SO("9InetHtonsEt"), Htons}, {SO("9InetNtohsEt"), Htons},
    {SO("8InetPtonEiPKcPv"), InetPton}, {SO("8InetNtopEiPKvPcj"), InetNtop},
    {"_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", ssl_fail},
    {"_ZN2nn3ssl7Context15ImportClientPkiEPmPKcS4_jj", ssl_fail},
    {"_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE", ssl_fail},
    {"_ZN2nn3ssl7Context9ImportCrlEPmPKcj", ssl_fail},
    {"_ZN2nn3ssl14BuiltInManager22GetBuiltInCertificatesEPPNS0_26BuiltInCertificateInfoBaseEPhjPNS0_15CaCertificateIdEj", ssl_fail},
    {"_ZN2nn3ssl14BuiltInManager28GetBuiltInCertificateBufSizeEPjPNS0_15CaCertificateIdEj", ssl_fail},
    {"_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE", nsd_env},
    {"_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", nsd_resolve},
    {"nnsocketSocket", Socket}, {"nnsocketBind", Bind}, {"nnsocketClose", Close}, {"nnsocketPoll", Poll},
    {"nnsocketSetSockOpt", SetSockOpt}, {"nnsocketGetSockOpt", GetSockOpt}, {"nnsocketShutdown", Shutdown},
    {"nnsocketAccept", Accept}, {"nnsocketConnect", Connect}, {"nnsocketFcntl", Fcntl}, {"nnsocketListen", Listen},
    {"nnsocketGetPeerName", GetPeerName}, {"nnsocketGetSockName", GetSockName},
    {"nnsocketRecv", Recv}, {"nnsocketRecvMsg", RecvMsg}, {"nnsocketSend", Send}, {"nnsocketSendMsg", SendMsg},
    {"nnsocketResolverGetOption", ResolverGetOption}, {"nnsocketResolverSetOption", ResolverSetOption},
    {"nnsocketGetAddrInfo", GetAddrInfo}, {"nnsocketFreeAddrInfo", FreeAddrInfo}, {"nnsocketGAIStrError", GAIStrError},
    {"nnsocketGetHostByNameWithOptions", GetHostByName},
    {"nnsocketGetLastErrno", GetLastErrno}, {"nnsocketSetLastErrno", SetLastErrno},
    {"nnsocketInetHtonl", Htonl}, {"nnsocketInetNtohl", Htonl}, {"nnsocketInetHtons", Htons}, {"nnsocketInetNtohs", Htons},
    {"nnsslInitialize", ok}, {"nnsslFinalize", ok}, {"nnsslContextDestroy", ok}, {"nnsslConnectionDestroy", ok},
    {"nnsslConnectionCreate", ssl_c_fail}, {"nnsslContextGetContextId", ssl_c_fail}, {"nnsslConnectionGetConnectionId", ssl_c_fail},
    {"nnsslConnectionDoHandshakeWithCertBuffer", ssl_c_fail}, {"nnsslConnectionGetNextAlpnProto", ssl_c_fail},
    {"nnsslConnectionGetVerifyCertError", ssl_c_fail}, {"nnsslConnectionPeek", ssl_c_fail}, {"nnsslConnectionPending", ssl_c_fail},
    {"nnsslConnectionRead", ssl_c_fail}, {"nnsslConnectionWrite", ssl_c_fail}, {"nnsslConnectionSetHostName", ssl_c_fail},
    {"nnsslConnectionSetIoMode", ssl_c_fail}, {"nnsslConnectionSetNextAlpnProto", ssl_c_fail}, {"nnsslConnectionSetOption", ssl_c_fail},
    {"nnsslConnectionSetSessionCacheMode", ssl_c_fail}, {"nnsslConnectionSetSocketDescriptor", ssl_c_fail},
    {"nnsslConnectionSetVerifyOption", ssl_c_fail},
    {"_ZN2nn6socket10InitializeERKNS0_6ConfigE", ok},
    {"_ZN2nn6socket8FinalizeEv", ok},
    {"_ZN2nn3ssl10InitializeEv", ok},
    {"_ZN2nn3ssl8FinalizeEv", ok},
    {NULL, NULL}
};
