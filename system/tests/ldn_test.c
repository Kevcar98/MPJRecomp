/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test of the ldn link (hle_ldn.c, A' step 3): two processes on this PC, the host (instance 0) and a station
 * (instance 1, started by the host as a child), talk over UDP 47100 / 47101 through the nn::ldn handlers, called by
 * name from hle_ldn_table. Host: Initialize, OpenAccessPoint, CreateNetwork, then waits for a second node. Station:
 * Initialize, OpenStation, Scan (must find the host's network), Connect, then checks its address (169.254.0.2) and the
 * network's node count (2). No game files. Run: <build>\mpj_ldn_test.exe  (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL %s: %s (line %d)\n", role, what, __LINE__); } } while (0)
static const char *role = "host";

static HleFn fn(const char *name) {
    for (const HleEntry *e = hle_ldn_table; e->name; e++) if (!strcmp(e->name, name)) return e->fn;
    printf("FAIL: no handler %s\n", name); exit(2);
}
static Ctx g;
static uint32_t call(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    memset(&g, 0, sizeof g);
    g.x[0] = a0; g.x[1] = a1; g.x[2] = a2; g.x[3] = a3; g.x[4] = a4; g.x[30] = 0x1234;
    fn(name)(&g);
    return (uint32_t)g.x[0];
}
#define L(n) "_ZN2nn3ldn" n
#define P(x) ((uint64_t)(uintptr_t)(x))

static int node_count(const uint8_t *net) { return net[0x50 + 0x17]; }

int main(int argc, char **argv) {
    int station = argc > 1 && !strcmp(argv[1], "station");
    role = station ? "station" : "host";
    char tmp[MAX_PATH], work[MAX_PATH];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_ldn_test_%s_%lu", tmp, role, GetCurrentProcessId());
    CreateDirectoryA(work, NULL);
    mpj_log_open(work);
    mpj_thread_adopt(44);
    _putenv("MPJ_NIFM_FAKE=1");
    _putenv(station ? "MPJ_NET_INSTANCE=1" : "MPJ_NET_INSTANCE=0");

    static uint8_t cfg[0x20], sec[0x44], user[0x30], net[0x480], found[4 * 0x480], filter[0x60];
    uint64_t id = 0x0100c1c00bd34000ull; memcpy(cfg, &id, 8); cfg[0x12] = 4;             /* intent, node count max 4 */
    uint16_t mode = 1, plen = 16; memcpy(sec, &mode, 2); memcpy(sec + 2, &plen, 2); memcpy(sec + 4, "MPJ-recomp-local", 16);
    strcpy((char *)user, station ? "Guest" : "Host");

    CHECK(call(L("10InitializeEv"), 0, 0, 0, 0, 0) == 0, "Initialize");
    if (!station) {
        CHECK(call(L("15OpenAccessPointEv"), 0, 0, 0, 0, 0) == 0, "OpenAccessPoint");
        CHECK(call(L("13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE"), P(cfg), P(sec), P(user), 0, 0) == 0, "CreateNetwork");
        char self[MAX_PATH], cmd[MAX_PATH + 32];
        GetModuleFileNameA(NULL, self, sizeof self);
        snprintf(cmd, sizeof cmd, "\"%s\" station", self);
        STARTUPINFOA si = {sizeof si}; PROCESS_INFORMATION pi;
        CHECK(CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi), "start the station process");
        int two = 0;
        for (int t = 0; t < 100 && !two; t++) {                       /* up to 10 s for the station to join */
            Sleep(100);
            CHECK(call(L("14GetNetworkInfoEPNS0_11NetworkInfoE"), P(net), 0, 0, 0, 0) == 0, "host GetNetworkInfo");
            two = node_count(net) == 2;
            checks--;                                                  /* count that check once */
        }
        CHECK(two, "the station joined: node count 2");
        uint32_t ip2; memcpy(&ip2, net + 0x50 + 0x18 + 0x40, 4);
        CHECK(ip2 == 0xA9FE0002u, "node 1 is 169.254.0.2");
        CHECK(!strcmp((char *)net + 0x50 + 0x18 + 0x40 + 0xC, "Guest"), "node 1's user name");
        DWORD code = 1;
        if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
        CHECK(code == 0, "the station's own checks passed");
    } else {
        CHECK(call(L("11OpenStationEv"), 0, 0, 0, 0, 0) == 0, "OpenStation");
        int n = 0;
        for (int t = 0; t < 10 && n == 0; t++)
            CHECK(call(L("4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi"), P(found), P(&n), 4, P(filter), 0) == 0, "Scan");
        CHECK(n == 1, "Scan finds the host's network");
        uint64_t got; memcpy(&got, found, 8);
        CHECK(n >= 1 && got == id, "the found network has the host's local communication id");
        CHECK(call(L("7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEi"), P(found), P(sec), P(user), 1, 0) == 0, "Connect");
        uint32_t ip = 0, mask = 0;
        CHECK(call(L("14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE"), P(&ip), P(&mask), 0, 0, 0) == 0 && ip == 0xA9FE0002u, "station address 169.254.0.2");
        CHECK(call(L("14GetNetworkInfoEPNS0_11NetworkInfoE"), P(net), 0, 0, 0, 0) == 0 && node_count(net) == 2, "station sees 2 nodes");
        CHECK(call(L("8GetStateEv"), 0, 0, 0, 0, 0) == 5, "state StationConnected");
    }
    printf("%s: %d of %d checks passed\n", role, checks - failures, checks);
    return failures ? 1 : 0;
}
