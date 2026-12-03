/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::codec hardware Opus decoder (NOTES > M7b design). On the console it is a system service (hwopus, IPC); here every
 * hardware function calls its software twin, nn::codec::OpusDecoder, which is Opus compiled into the sdk and lifted.
 * The game's HardwareOpusDecoderType stays opaque: a table maps it to a software OpusDecoderType allocated here (4 KiB,
 * zeroed; guest pointers are host pointers). The game's work buffer goes to the software decoder, whose own size
 * GetHardwareOpusDecoderWorkBufferSize reports.
 * MPJ_CODEC_SELFTEST=1: at the game's first codec call, decode a packet-loss frame and exit with the failure count. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define CO(n) "_ZN2nn5codec" n
#define SW_SIZE   CO("28GetOpusDecoderWorkBufferSizeEii")
#define SW_INIT   CO("21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm")
#define SW_FINI   CO("19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE")
#define SW_RATE   CO("24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE")
#define SW_CHAN   CO("26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE")
#define SW_RESET  CO("16ResetOpusDecoderEPNS0_15OpusDecoderTypeE")
#define SW_DECODE CO("21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm")
#define SW_STATE_SIZE 4096
#define MAX_DECODERS 256

/* the lifted software function `name` with the arguments already in c->x[] */
static void call_sw(Ctx *c, const char *name) {
    uint64_t a;
    void (*fn)(Ctx *) = mpj_lookup_global(name, &a) ? mpj_lookup_fn(a) : NULL;
    if (!fn) mpj_fatal(c, "nn::codec: the sdk's software decoder function %s is missing", name);
    fn(c);
}

typedef struct { uint64_t hw; uint8_t *sw; } Map;
static Map maps[MAX_DECODERS];
static SRWLOCK lock = SRWLOCK_INIT;

static uint64_t sw_of(Ctx *c, uint64_t hw) {
    uint64_t r = 0;
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < MAX_DECODERS; i++)
        if (maps[i].hw == hw) { r = (uint64_t)(uintptr_t)maps[i].sw; break; }
    ReleaseSRWLockShared(&lock);
    if (!r) mpj_fatal(c, "nn::codec: hardware Opus decoder 0x%llx was never initialised", (unsigned long long)hw);
    return r;
}

static void selftest_once(Ctx *c);

static void h_size(Ctx *c) {                       /* (rate w0, channels w1, option w2) -> size */
    selftest_once(c);
    call_sw(c, SW_SIZE);
}

static void h_init(Ctx *c) {                       /* (type x0, rate w1, channels w2, buffer x3, size x4, option w5) */
    selftest_once(c);
    uint64_t hw = c->x[0];
    uint8_t *sw = _aligned_malloc(SW_STATE_SIZE, 64);
    memset(sw, 0, SW_STATE_SIZE);
    c->x[0] = (uint64_t)(uintptr_t)sw;
    call_sw(c, SW_INIT);
    uint32_t r = (uint32_t)c->x[0];
    if (r) { _aligned_free(sw); return; }
    AcquireSRWLockExclusive(&lock);
    int i;
    for (i = 0; i < MAX_DECODERS && maps[i].hw; i++) {}
    if (i == MAX_DECODERS) mpj_fatal(c, "nn::codec: more than %d hardware Opus decoders", MAX_DECODERS);
    maps[i] = (Map){hw, sw};
    ReleaseSRWLockExclusive(&lock);
    mpj_log_to("hle.log", "nn::codec: hardware Opus decoder 0x%llx -> software decoder (result 0x%x)", (unsigned long long)hw, r);
}

static void h_fini(Ctx *c) {
    uint64_t hw = c->x[0];
    c->x[0] = sw_of(c, hw);
    call_sw(c, SW_FINI);
    AcquireSRWLockExclusive(&lock);
    for (int i = 0; i < MAX_DECODERS; i++)
        if (maps[i].hw == hw) { _aligned_free(maps[i].sw); maps[i] = (Map){0, NULL}; break; }
    ReleaseSRWLockExclusive(&lock);
}

static void h_rate(Ctx *c) { c->x[0] = sw_of(c, c->x[0]); call_sw(c, SW_RATE); }
static void h_chan(Ctx *c) { c->x[0] = sw_of(c, c->x[0]); call_sw(c, SW_CHAN); }
static void h_reset(Ctx *c) { c->x[0] = sw_of(c, c->x[0]); call_sw(c, SW_RESET); }
/* (type x0, &consumed x1, &samples x2, pcm x3, pcm size x4, in x5, in size x6): same order as the software call */
static void h_decode(Ctx *c) { c->x[0] = sw_of(c, c->x[0]); call_sw(c, SW_DECODE); }

const HleEntry hle_codec_table[] = {
    {CO("36GetHardwareOpusDecoderWorkBufferSizeEiii"), h_size},
    {CO("29InitializeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeEiiPvmi"), h_init},
    {CO("27FinalizeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE"), h_fini},
    {CO("32GetHardwareOpusDecoderSampleRateEPKNS0_23HardwareOpusDecoderTypeE"), h_rate},
    {CO("34GetHardwareOpusDecoderChannelCountEPKNS0_23HardwareOpusDecoderTypeE"), h_chan},
    {CO("24ResetHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE"), h_reset},
    {CO("33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPmPiPsmPKvm"), h_decode},
    {NULL, NULL}
};

/* ---------------------------------------------------------------- self-test (MPJ_CODEC_SELFTEST=1) */
static int fails, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { fails++; printf("  FAIL nn::codec: %s\n", what); } } while (0)

static void selftest_once(Ctx *c) {
    static volatile LONG done;
    const char *e = getenv("MPJ_CODEC_SELFTEST");
    if (!e || *e != '1' || InterlockedExchange(&done, 1)) return;
    Ctx saved = *c;
    printf("nn::codec self-test (MPJ_CODEC_SELFTEST):\n");

    c->x[0] = 48000; c->x[1] = 2; c->x[2] = 0;
    h_size(c);
    uint64_t size = c->x[0];
    CHECK(size > 0 && size < (64u << 20), "work buffer size for 48 kHz stereo");
    printf("  work buffer 48 kHz stereo: %llu bytes\n", (unsigned long long)size);

    static uint8_t hwtype[0x100];                   /* stands for the game's HardwareOpusDecoderType */
    uint8_t *work = _aligned_malloc(size ? size : 1, 64);
    c->x[0] = (uint64_t)(uintptr_t)hwtype; c->x[1] = 48000; c->x[2] = 2;
    c->x[3] = (uint64_t)(uintptr_t)work; c->x[4] = size; c->x[5] = 0;
    h_init(c);
    CHECK((uint32_t)c->x[0] == 0, "initialise 48 kHz stereo");

    c->x[0] = (uint64_t)(uintptr_t)hwtype; h_rate(c);
    CHECK((int32_t)c->x[0] == 48000, "sample rate 48000");
    c->x[0] = (uint64_t)(uintptr_t)hwtype; h_chan(c);
    CHECK((int32_t)c->x[0] == 2, "channel count 2");

    /* nn::codec packet: big-endian payload size, big-endian final range, then Opus data. Payload: one TOC byte,
     * CELT full band 20 ms, mono, one frame of length 0 (= lost frame / DTX): the decoder conceals it, from a fresh
     * state that is 960 samples of silence. */
    uint8_t pkt[9] = {0, 0, 0, 1, 0, 0, 0, 0, 0xF8};
    static int16_t pcm[5760 * 2];
    for (int i = 0; i < 5760 * 2; i++) pcm[i] = 0x5555;
    uint64_t consumed = 0;
    int32_t samples = -1;
    c->x[0] = (uint64_t)(uintptr_t)hwtype; c->x[1] = (uint64_t)(uintptr_t)&consumed; c->x[2] = (uint64_t)(uintptr_t)&samples;
    c->x[3] = (uint64_t)(uintptr_t)pcm; c->x[4] = sizeof pcm; c->x[5] = (uint64_t)(uintptr_t)pkt; c->x[6] = sizeof pkt;
    h_decode(c);
    uint32_t r = (uint32_t)c->x[0];
    printf("  decode lost-frame packet: result 0x%x, consumed %llu, samples %d\n", r, (unsigned long long)consumed, samples);
    CHECK(r == 0, "decode result 0");
    CHECK(consumed == sizeof pkt, "whole packet consumed (8-byte header + 1)");
    CHECK(samples == 960, "960 samples per channel (20 ms at 48 kHz)");
    int nonzero = 0;
    for (int i = 0; i < 960 * 2; i++) nonzero += pcm[i] != 0;
    CHECK(nonzero == 0, "output is silence");

    c->x[0] = (uint64_t)(uintptr_t)hwtype; h_reset(c);           /* returns nothing (the sdk's Reset leaves w0 as it is) */
    consumed = 0; samples = -1;
    c->x[0] = (uint64_t)(uintptr_t)hwtype; c->x[1] = (uint64_t)(uintptr_t)&consumed; c->x[2] = (uint64_t)(uintptr_t)&samples;
    c->x[3] = (uint64_t)(uintptr_t)pcm; c->x[4] = sizeof pcm; c->x[5] = (uint64_t)(uintptr_t)pkt; c->x[6] = sizeof pkt;
    h_decode(c);
    CHECK((uint32_t)c->x[0] == 0 && samples == 960, "decoding works again after Reset");
    c->x[0] = (uint64_t)(uintptr_t)hwtype; h_fini(c);
    _aligned_free(work);
    printf("nn::codec self-test: %d checks, %d failed\n", checks, fails);
    mpj_log("nn::codec self-test: %d checks, %d failed", checks, fails);
    *c = saved;
    fflush(stdout);
    ExitProcess((UINT)fails);
}
