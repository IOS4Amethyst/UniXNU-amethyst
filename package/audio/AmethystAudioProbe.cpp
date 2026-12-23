// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built-in audio for the iOS 27 port on amethyst (boot argument amethyst-audio, bits):
//   1  publish the IOAudio2Device endpoints of NativeIOA2Audio (drivers/NativeIOA2Audio, breezeczz b96ef3d) so iOS's audio server
//      (audiomxd) finds a Speaker, and an Actuator when the haptics driver supplies its operations (amethyst_haptics_ops). Alone, the
//      endpoints are silent: the driver's own timer keeps their time stamps, no hardware is touched.
//   2  play the Speaker endpoint through the audio DSP and the two speaker amplifiers (needs adsp=2, which starts the DSP on the WPSS
//      thread, AmethystWpssRemote.cpp). When any step fails the endpoints are still published, silent.
//   4  a 750 Hz test tone at boot for amethyst-audio-tone-ms (default 1500), attenuated by amethyst-audio-tone-atten dB (default 18).
// So amethyst-audio=1 is the silent driver, 3 plays sound, 7 also beeps once. Default 0: nothing runs.
//
// The speaker path is filipnavara/UniXNU-asteroids adafb2b package/AsteroidsAudioProbe.cpp (same SoC, SM7635; itself sheng's
// AudioProbe.cpp) with amethyst's board steps and NativeIOA2Audio in place of the audio server plug-in, as UniXNU-sheng's AudioProbe.cpp
// does on iPadOS 27. One kernel thread:
//   10  the DSP period buffer (low DRAM, the tail of UEFI's Display_Reserved 0xe3940000 + 0x2b00000, as on the 3a) and its SMMU streams
//       (0x1001, 0x1061: the DT's msm-audio-ion iommus) in pass-through
//   20  pins: SE12's I2C (gpio55/56, function 1, pull-up), the amplifier resets (gpio54 top, gpio146 bottom, an eGPIO;
//       low 1 ms then high, as aw882xx_dlkm pulses them) and the earpiece switch (gpio35, low: the speaker, its probe default)
//   30  QUPv3 wrapper 1 clocks (core, AHBs, core 2x, SE5 = SE12: gcc-volcano.c vote bit 9, branch 0x1e4f4, RCG 0x1e500) and the GENI
//       I2C engine at 0x894000 (400 kHz from TCXO when the boot loader left it unset)
//   40  the amplifiers (AmethystAmps.c): AW882xx (reset values, channel select) or FS1945 (the vendor preset fs19xx.fsm from the add-on:
//       addon-trustcache.py addfiles ... fs19xx.fsm); they stay powered down
//   50  the DSP: "adsp_apps" packet router channel, framework ready, PRM votes (LPASS core, the port's bit clock), then, under the core
//       vote, the senary port's LPI pins (lpi gpio10 bit clock, 11 frame sync, 12 data 0, 13 data 1; the DT's cdc_sen_mi2s_gpios), the
//       speaker device and playback stream graphs, buffer map
//   60  NativeIOA2Audio published; the thread serves the Speaker endpoint: when iOS starts it, the graphs start, the amplifiers power up
//       after the bit clock runs, and 480-frame periods go from the endpoint's ring to the DSP; each period the DSP returns is the
//       endpoint's hardware position (native_ioa2_on_output_dma). The path stays up 5 s after iOS stops.
//
// The port (amethyst-audio-bus, 0 picks by the amplifiers found): the stock machine driver links the amplifiers to the senary TDM back end
// (TDM-LPAIF_WSA-RX-PRIMARY, 4 slots, 32-bit slots or 16-bit for FS19xx; pineapple.c, msm_common.c) and also has the senary MI2S one.
// With AW882xx parts left at their reset values (48 kHz, 64 fs, 32-bit I2S) the port runs I2S, 2 x 32 bits on data line 0; with FS19xx
// parts and their preset it runs TDM, 4 slots of 16 bits, slots 0 and 1, as stock. Override bits: [1:0] 1 I2S, 2 TDM; [7:4] I2S data line
// mask; [15:8] TDM slots per frame; [23:16] slot or sample width; [25:24] TDM sync mode; [27:26] TDM data delay + 1 (0: one bit clock); [28] inverted frame sync.
// Other arguments: amethyst-audio-pa (the period buffer), amethyst-audio-prm (bits, default 3: 1 LPASS core vote, 2 the port's bit clock),
// amethyst-audio-atten (dB taken off the speaker, default 6: the amplifiers run without the vendor's tuning), amethyst-audio-fs-vol
// (FS19xx volume 0..255, default 255), amethyst-audio-lag (frames the ring is read behind the reported position, default 2400),
// amethyst-audio-rate (the port and device rate: 48000, or 96000 = each of iOS's 48 kHz frames sent twice; default 96000 with FS19xx
// parts, as the stock FourSemi back end TDM-LPAIF_WSA-RX-PRIMARY runs (odm backend_conf_fs.xml: 96 kHz, 4 x 16-bit slots), else 48000).
// amethyst-audio-lanes (the TDM data line mask, default 2 as in the stock calibration; 0 leaves it unset).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <string.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "GeniI2c.h"
#include "SmmuBypass.h"
#include "AmethystAmps.h"
#include "NativeIOA2Audio.h"
}

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// wifi/AmethystWifiAddonFiles.cpp: a whole file of the GPU add-on, by its name.
extern "C" int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) __attribute__((weak_import));
// The haptics driver's Actuator operations (AmethystHaptics.cpp); null or absent: no Actuator endpoint.
extern "C" const NativeIOA2ActuatorOps *amethyst_haptics_ops(void) __attribute__((weak_import));

// [audio] row (BootLog.c): [0] stage (x10 per step above, 60 serving; negative: the step that failed), [1] last DSP status, [2] DSP
// answers, [3] buffer map handle, [4] periods sent, [5] periods returned, [6] amplifiers identified (bit per amplifier), [7] amplifiers
// powered, [8] amplifier failures (bit per amplifier), [9] SMMU result (bit per stream, or an error code << 8), [10] I2C engine
// (proto << 24 | clock config), [11] PRM results: core vote | bit clock << 8 (0xff no answer), [12] last opcode received, [13] I2C
// failures, [14] output starts | stops << 16, [15] ms from start to serving
extern "C" {volatile int32_t native_audio_stats[16];}
// [amps] row, six groups of four:
//   0, 1  per amplifier (top, bottom): family << 16 | id, init result (AmpErr..., 0 ok), status after init, status while playing (FS19xx
//         0x00: bit 1 PLL, 6 clock; read again every 5 s of playback).
//   2     the port's LPI pins gpio10..13: bit 31 the setting was found changed at a later start, bits 30:16 the setting found before the
//         first write, bits 15:0 the setting read back.
//   3     the same pins while playing: level changes << 16 | samples high, of 256 reads. A running port shows both on gpio10 and gpio11,
//         and data on its data line (gpio13 with data line mask 2).
//   4, 5  FS19xx registers while playing (top, bottom), two 16-bit values a word: 0x00|0x06, 0x10|0x11, 0x16|0x17, 0x30|0x0e
//         (status|DIGSTAT with DACRUN bit 1, power|system control, volume|I2S, DAC control|init state); 0xffff: the read failed.
extern "C" {volatile uint32_t native_audio_amps[6][4];}
extern "C" {volatile uint64_t native_audio_pa;}
// [audio-ioa2] row: [0] publish result (1 published, negative errno), [1] endpoints (NATIVE_IOA2_EP_* | 8 Actuator | 1 << 16 haptics
// linked | 1 << 17 haptics offered), [2] Speaker starts
// seen, [3] periods taken from the ring, [4] periods sent silent (tone or the endpoint stopped), [5] the endpoint's volume (0..100),
// [6] port: 1 I2S, 2 TDM | width << 8 | slots << 16, [7] FS preset: bytes, or -1 none in the add-on, -2 invalid,
// [8] the largest sample of the last ring period as iOS wrote it (before volume), [9] the largest since boot (0: iOS wrote only silence),
// [10] control writes, [11] the last one (endpoint << 28 | control ID << 16 | value; ID 1 is the volume), [12] the last four Speaker
// volumes (newest in the low byte), [13] times iOS started the Speaker endpoint, [14] the largest sample of this start, [15] of the one before
extern "C" {volatile int32_t amethyst_audio_ioa2[16];}
// [audio-diag] row: [0] first DSP command that failed (opcode), [1] its status (-60 no answer), [2] DSP error results (any command),
// [3] the opcode of the last one, [4] its status, [5] the subgraph whose prepare or start failed first (0 none), [6] port rate, [7] FS preset
// loads (bit per amplifier).
extern "C" {volatile int32_t amethyst_audio_diag[8];}

namespace {
constexpr uint32_t kIntentSize = 512, kIntentCount = 20, kRing = 16, kMessage = 128;
constexpr uint32_t kPort = 0x2001;                   // our GPR port; every answer comes back to it
constexpr uint32_t kRate = 48000, kChannels = 2, kPeriodFrames = 480, kPeriodMax = kPeriodFrames * kChannels * 4;   // 32-bit worst case
constexpr uint32_t kSlots = 8, kBufferBytes = 64 * 1024, kInFlight = 4, kKeepMs = 5000;
constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSmmu = 0x15000000ULL, kSmmuBytes = 0xd0000ULL, kSe = 0x00894000ULL;
constexpr uint64_t kLpi = 0x03440000ULL;
// GCC (gcc-volcano.c): GPLL0 (mode 0x0, vote 0x52020 bit 0); QUPv3 wrapper 1 votes in 0x52010: core 0, s_ahb 1, m_ahb 2, core_2x 3, s5 9;
// their branch halt registers; SE5's DFS clock source.
constexpr uint32_t kGpll0Mode = 0x0, kGpll0Vote = 0x52020, kVote = 0x52010, kVoteBits = 0xfu | 1u << 9;
constexpr uint32_t kHalts[] = {0x23158, 0x23154, 0x23150, 0x23168, 0x1e4f4};
constexpr uint32_t kRcg = 0x1e500, kRcgPerfCfg = 0x1c, kDfsLevels = 8;
constexpr uint32_t kCbcrOff = 1u << 31;
// TLMM pins (pinctrl-volcano.c: 0x1000 per pin; eGPIO enable bit 12 for pins 132-166): SE12 I2C (qup1_se5_l0/l1, function 1).
constexpr unsigned kI2cPins[] = {55, 56};
constexpr unsigned kResetPins[AMP_COUNT] = {54, 146}, kSpkSwitch = 35;
constexpr uint32_t kEgpio = 1u << 12;
// LPASS LPI pins (pinctrl-lpass-lpi.h: config at pin * 0x1000; pull 1:0, function 5:2, drive 8:6).
constexpr unsigned kLpiPins[] = {10, 11, 12, 13};
constexpr uint32_t kLpiOutput = 1u << 9;
constexpr uint16_t kStreams[] = {0x1001, 0x1061};
// GENI I2C at 400 kHz from 19.2 MHz (i2c-qcom-geni.c): divider 2, high 5, low 11, cycle 22.
constexpr uint32_t kSclCounters = 5u << 20 | 11u << 10 | 22u, kClkCfg = 2u << 4 | 1u;
// PRM (audio_prm.h): the LPASS core vote; the senary MI2S and TDM internal bit clocks; clock attributes.
constexpr uint32_t kPrmSenMi2sIbit = 0x10b, kPrmSenTdmIbit = 0x20b, kAttrCoupleNo = 1, kAttrInvertCoupleNo = 4;
constexpr uint8_t kAmpAddress[AMP_COUNT] = {AMP_ADDRESS_TOP, AMP_ADDRESS_BOTTOM};
const int16_t kSine[64] = {0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212, 0, -3212, -6393, -9512,
    -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609, -32767, -32609, -32137, -31356, -30273,
    -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212};

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len; a < end; a += line)
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int32_t smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback", "no free context bank", "bad window",
        "SMMU window bank readback", "SMMU window stream readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int32_t>(i) + 1;
    return 99;
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void fail(int step) {native_audio_stats[0] = -step;}
void stage(int step) {native_audio_stats[0] = step;}

struct Audio {
    Region gccLow, gcc1e, gcc23, gccVote, smmu, se, lpi;
    Region pins[8];
    unsigned pinCount;
    uintptr_t reset[AMP_COUNT];
    GeniI2c bus;
    Amp amps[AMP_COUNT];
    uint8_t *fsPreset;
    size_t fsPresetSize;
    uint8_t *bufferVa;
    uint64_t bufferPa;
    Region low;
    uint64_t dspAddr;   // the buffer as the DSP takes it
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    struct {uint32_t length; uint8_t data[kMessage];} ring[kRing];
    uint32_t ringHead, ringCount, token, handle;
    volatile uint32_t dspUp;
    uint32_t mode, toneMs, toneAtten, atten, prm, lag, bus_, fsVolume, rateArg, lanes;
    uint32_t rate, up;   // the port rate and frames sent per iOS frame (1 or 2)
    // The port.
    bool tdm, coreVote, lpiSet;   // coreVote: the DSP holds the LPASS core on for us, so its registers may be touched
    ArI2s i2s;
    ArTdm tdmPort;
    uint16_t deviceBits;
    uint32_t bclk, periodBytes;
    // Serving.
    NativeIOA2SharedState *ioa2;
    bool published, speakerPath, running, tone;
    uint32_t epoch;
    uint64_t next, done, first;        // periods: next to send, returned so far, the first of the endpoint's current start
    uint64_t runFirst;                 // the first period of this run of the graphs (the reported position counts from it)
    uint64_t stopAsked, retryAt;       // retryAt: no new start before this time (the last one failed)
    uint32_t inFlight, toneAt;
};
Audio gAudio;

// DSP thread: copy and wake, nothing else.
void dspState(void *, int up) {
    __atomic_store_n(&gAudio.dspUp, up ? 1u : 0u, __ATOMIC_RELEASE);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
void dspReceive(void *, const uint8_t *data, uint32_t length) {
    IOSimpleLockLock(gAudio.ringLock);
    if (gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length < kMessage ? length : kMessage;
        memcpy(slot.data, data, slot.length);
        gAudio.ringCount++;
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
// The next answer, waiting up to ms; false on timeout.
bool nextAnswer(ArAnswer &a, uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    for (;;) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            return true;
        }
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount) IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        IOLockUnlock(gAudio.lock);
    }
}
bool send(const uint8_t *packet, uint32_t length) {return length && sheng_adsp_send(gAudio.channel, packet, length) == 0;}
// [audio-diag]: the first command that failed, and every error result the DSP sends (a rejected write, a failed graph step).
void noteFailed(uint32_t opcode, int32_t status) {
    if (!amethyst_audio_diag[0]) {amethyst_audio_diag[0] = (int32_t)opcode; amethyst_audio_diag[1] = status;}
}
void noteError(uint32_t opcode, uint32_t status) {
    amethyst_audio_diag[2] = amethyst_audio_diag[2] + 1;
    amethyst_audio_diag[3] = (int32_t)opcode;
    amethyst_audio_diag[4] = (int32_t)status;
}
void handle(const ArAnswer &a);
// Sends an APM or PRM command and waits for its result (or, for the map, the handle); *status gets the DSP's status (-1 no answer).
// Buffer answers that arrive meanwhile belong to the running stream and go to handle().
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode, int32_t *status = nullptr) {
    if (status) *status = -1;
    if (!send(packet, length)) return false;
    ArAnswer a;
    const uint64_t end = nowMs() + 2000;
    while (nowMs() < end) {
        if (!nextAnswer(a, 2000)) break;
        if (a.opcode == AR_OP_MEM_MAP_DONE && opcode == AR_OP_MEM_MAP) {gAudio.handle = a.handle; native_audio_stats[3] = (int32_t)a.handle; return true;}
        if ((a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == opcode) ||
            (a.opcode == AR_OP_PRM_REQUEST_DONE && opcode == AR_OP_PRM_REQUEST) || (a.opcode == AR_OP_PRM_RELEASE_DONE && opcode == AR_OP_PRM_RELEASE)) {
            native_audio_stats[1] = (int32_t)a.status;
            if (status) *status = (int32_t)a.status;
            if (a.status) {noteFailed(opcode, (int32_t)a.status); if (a.opcode == GPR_OP_BASIC_RESULT) noteError(a.result_opcode, a.status);}
            return a.status == 0;
        }
        if (a.opcode == GPR_OP_BASIC_RESULT && a.status) noteError(a.result_opcode, a.status);
        if (gAudio.running && a.opcode == AR_OP_WRITE_DONE) handle(a);
    }
    native_audio_stats[1] = -60;
    noteFailed(opcode, -60);
    return false;
}

// ---- the amplifiers' bus ----
// One GENI transfer to address, waiting by polling (20 us steps, 20 ms per stage of the timeout ladder).
// A failed transfer returns at the first error bit, when the engine may still be ending the command: its late "done" was then taken for the
// next transfer's, whose read went out while its own write was still on the wire (command overrun), and so on for every later transfer
// (gpu42-16kaud9 to 12b: M_IRQ status 2 on every address of the bus). So the engine is brought to rest before anyone tries again.
bool transferOnce(uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t readLength) {
    GeniI2c &g = gAudio.bus;
    g.address = address;
    const int started = readLength ? geni_i2c_start_read_bytes(&g, bytes, length, readLength) : geni_i2c_start_write_bytes(&g, bytes, length);
    if (started) return false;
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) return true;
            if (r == GeniFailed) {native_audio_stats[13] = native_audio_stats[13] + 1; return false;}
            IODelay(20);
        }
        if (geni_i2c_timeout(&g) != GeniPending) break;
        --stageLeft;
    }
    native_audio_stats[13] = native_audio_stats[13] + 1;
    return false;
}
bool transfer(uint8_t address, const uint8_t *bytes, uint32_t length, uint32_t readLength) {
    if (transferOnce(address, bytes, length, readLength)) return true;
    geni_i2c_recover(&gAudio.bus, [](unsigned us) {IODelay(us);});
    return false;
}
// Stock (aw882xx_i2c_read/write in aw882xx_dlkm, fsm_i2c.c): 5 tries 5 ms apart; when all fail, sleep 3 s and go again. On amethyst
// the FS1945 parts NACK the first transfers after reset ("retray 5 times,still error,try usleep 3s") and answer after the wait.
// Each failed try still counts in [audio] i2cfail.
template <typename F> bool retried(F once) {
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 5; ++i) {
            if (once()) return true;
            IOSleep(5);
        }
        if (!round) IOSleep(3000);
    }
    return false;
}
int busRead16(void *, uint8_t address, uint8_t reg, uint16_t *value) {
    if (!retried([&] {return transfer(address, &reg, 1, 2);})) return -1;
    const uint32_t rx = gAudio.bus.rx;   // first byte in bits 7:0: the value is big-endian on the wire
    *value = (uint16_t)((rx & 0xff) << 8 | ((rx >> 8) & 0xff));
    return 0;
}
int busWrite16(void *, uint8_t address, uint8_t reg, uint16_t value) {
    const uint8_t bytes[3] = {reg, (uint8_t)(value >> 8), (uint8_t)value};
    return retried([&] {return transfer(address, bytes, 3, 0);}) ? 0 : -1;
}
void busSleep(void *, uint32_t ms) {IOSleep(ms);}
const AmpBus kAmpBus = {busRead16, busWrite16, busSleep, nullptr};

// The DSP's audio streams in pass-through (the bypass bank the storage and touch drivers share).
bool setupSmmu() {
    if (!mapRegion(kSmmu, kSmmuBytes, gAudio.smmu)) return false;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    int32_t result = 0;
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gAudio.bufferPa, kBufferBytes);
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= 1 << i;
        else if (!(result >> 8)) result |= smmuErrorCode(e) << 8;
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

// The DSP takes 32-bit buffer addresses with the stream index (0x1001 & 0xf) in the upper word (sheng). 64 KiB of low DRAM nothing uses
// after boot, mapped write-combined: the tail of UEFI's Display_Reserved region (uefi-amethyst amethyst MemoryMapLib.c: 0xe3940000 +
// 0x2b00000; the panel's frame buffer is its start), the address the 3a uses on the same SoC. amethyst-audio-pa moves it.
constexpr uint64_t kLowBuffer = 0xe6200000ULL;
bool setupBuffer() {
    uint64_t pa = kLowBuffer;
    PE_parse_boot_argn("amethyst-audio-pa", &pa, sizeof pa);
    if ((pa & 0xfff) || pa + kBufferBytes > 0x100000000ULL || !mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | 1ull << 32;
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = gAudio.bufferPa;
    memset(gAudio.bufferVa, 0, kBufferBytes);
    return true;
}

uintptr_t pin(unsigned gpio) {
    if (gAudio.pinCount >= sizeof gAudio.pins / sizeof *gAudio.pins || !mapRegion(kTlmm + gpio * 0x1000ull, 0x1000, gAudio.pins[gAudio.pinCount])) return 0;
    return gAudio.pins[gAudio.pinCount++].va;
}

void resetAmps() {
    for (unsigned amp = 0; amp < AMP_COUNT; ++amp) {
        wr32(gAudio.reset[amp], 4, 0);              // reset asserted (active low)
        wr32(gAudio.reset[amp], 0, 1u << 9 | (kResetPins[amp] >= 132 ? kEgpio : 0u));   // GPIO, output, 2 mA, no pull; the TLMM owns an eGPIO
    }
    IOSleep(10);   // fsm_ext_reset: low 10 ms, then high
    for (unsigned amp = 0; amp < AMP_COUNT; ++amp) wr32(gAudio.reset[amp], 4, 1u << 1);
    IOSleep(5);
}

bool setupPins() {
    for (unsigned g : kI2cPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 1u << 2 | 0u << 6 | 3u);}
    uintptr_t sw = pin(kSpkSwitch);
    if (!sw) return false;
    wr32(sw, 4, 0);
    wr32(sw, 0, 1u << 9);                    // GPIO, output low, 2 mA: the top amplifier drives the speaker, not the earpiece
    for (unsigned amp = 0; amp < AMP_COUNT; ++amp) {
        gAudio.reset[amp] = pin(kResetPins[amp]);
        if (!gAudio.reset[amp]) return false;
    }
    resetAmps();
    return true;
}

// The senary port's LPI pins, as the DT's lpi_i2s2_*_active through pinctrl-lpi.c lpi_config_set: function 2, 2 mA, output enabled and
// high, no pull (data line 1 pulls down). The stock driver touches these registers only while it holds the LPASS core vote, and so does
// this: until gpu42-16kaud7 they were written before the DSP was up, without the vote and without the output enable, and the amplifiers
// saw no clock (FS1945 status 0) while the DSP played in real time. Set again at every start in case the DSP or a power collapse undid it.
bool lpiPins() {
    if (!gAudio.coreVote || (!gAudio.lpi.va && !mapRegion(kLpi, 0xf000, gAudio.lpi))) return false;
    bool ok = true;
    for (unsigned i = 0; i < sizeof kLpiPins / sizeof *kLpiPins; ++i) {
        const uint32_t reg = kLpiPins[i] * 0x1000, want = kLpiOutput | 2u << 2 | (kLpiPins[i] == 13 ? 1u : 0u);
        const uint32_t before = rd32(gAudio.lpi.va, reg);
        wr32(gAudio.lpi.va, reg, want);
        wr32(gAudio.lpi.va, reg + 4, 1u << 1);
        const uint32_t after = rd32(gAudio.lpi.va, reg);
        const uint32_t kept = gAudio.lpiSet ? (native_audio_amps[2][i] & 0xffff0000u) | ((before & 0x3ffu) != want ? 1u << 31 : 0u)
                                            : (before & 0x7fffu) << 16;
        native_audio_amps[2][i] = kept | (after & 0xffffu);
        if ((after & 0x3ffu) != want) ok = false;
    }
    gAudio.lpiSet = true;
    return ok;
}
// Does each pin move? The pad's input is readable in bit 0 of its second register whatever its function.
void samplePins() {
    if (!gAudio.lpiSet) return;
    for (unsigned i = 0; i < sizeof kLpiPins / sizeof *kLpiPins; ++i) {
        uint32_t high = 0, changes = 0, last = 2;
        for (unsigned n = 0; n < 256; ++n) {
            const uint32_t v = rd32(gAudio.lpi.va, kLpiPins[i] * 0x1000 + 4) & 1u;
            high += v;
            changes += last != 2 && v != last;
            last = v;
        }
        native_audio_amps[3][i] = changes << 16 | high;
    }
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gAudio.gccLow) || !mapRegion(kGcc + 0x1e000, 0x1000, gAudio.gcc1e) ||
        !mapRegion(kGcc + 0x23000, 0x1000, gAudio.gcc23) || !mapRegion(kGcc + 0x52000, 0x1000, gAudio.gccVote)) return false;
    wr32(gAudio.gccVote.va, kGpll0Vote & 0xfff, rd32(gAudio.gccVote.va, kGpll0Vote & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(gAudio.gccLow.va, kGpll0Mode) & (1u << 31)); ++i) IODelay(10);
    wr32(gAudio.gccVote.va, kVote & 0xfff, rd32(gAudio.gccVote.va, kVote & 0xfff) | kVoteBits);
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) {
            const uint32_t v = rd32((reg >> 12) == 0x1e ? gAudio.gcc1e.va : gAudio.gcc23.va, reg & 0xfff);
            if ((v & kCbcrOff) && !(v & 2u)) ok = false;
        }
        if (!ok) IODelay(10);
    }
    return ok;   // never touch the engine without running clocks
}

// The DFS level that runs the engine from TCXO undivided (source 0, no M/N, half-integer divider 0 or 1).
unsigned tcxoLevel(uintptr_t rcg) {
    for (unsigned l = 0; l < kDfsLevels; ++l) {
        const uint32_t cfg = rd32(rcg, kRcgPerfCfg + 4 * l);
        if (((cfg >> 8) & 7) == 0 && ((cfg >> 12) & 3) == 0 && (cfg & 0x1f) <= 1) return l;
    }
    return 0xff;
}

bool setupBus() {
    if (!mapRegion(kSe, 0x4000, gAudio.se)) return false;
    const uintptr_t se = gAudio.se.va;
    const unsigned level = tcxoLevel(gAudio.gcc1e.va + (kRcg & 0xfff));
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_audio_stats[10] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);             // clock gating controls on
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);            // DMA clock gating controls on
        wr32(se, 0x24, 0x7fu);                              // default output control
        wr32(se, 0x20, 1u);                                 // force default
        wr32(se, 0xe18, 0);                                 // no GSI events
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
    uint32_t config = 0;
    if (geni_i2c_prepare(&gAudio.bus, &io, AMP_ADDRESS_TOP, &config)) return false;
    native_audio_stats[10] = (int32_t)config;
    return true;
}

// The FourSemi preset from the GPU add-on (the phone's /vendor/firmware/fs19xx.fsm, added with addon-trustcache.py addfiles).
void loadFsPreset() {
    if (gAudio.fsPreset) return;   // the second amplifier: already loaded
    if (!asteroids_modem_file) {amethyst_audio_ioa2[7] = -1; return;}
    uint8_t *data = nullptr;
    size_t size = 0;
    if (asteroids_modem_file("fs19xx.fsm", &data, &size) || !data) {amethyst_audio_ioa2[7] = -1; return;}
    if (amp_fs_preset_valid(data, size)) {amethyst_audio_ioa2[7] = -2; IOFreeData(data, size); return;}
    gAudio.fsPreset = data;
    gAudio.fsPresetSize = size;
    amethyst_audio_ioa2[7] = (int32_t)size;
}

bool setupAmps() {
    int32_t found = 0, failed = 0;
    for (unsigned i = 0; i < AMP_COUNT; ++i) {
        Amp &a = gAudio.amps[i];
        a = Amp{};
        a.address = kAmpAddress[i];
        a.right = (uint8_t)i;
        int rc = amp_identify(&kAmpBus, &a);
        if (!rc && a.family == AmpAw882xx) rc = amp_aw_init(&kAmpBus, &a);
        else if (!rc && a.family == AmpFs19xx) {
            loadFsPreset();
            if (gAudio.fsPreset) amethyst_audio_diag[7] = amethyst_audio_diag[7] | (1 << i);
            rc = amp_fs_init(&kAmpBus, &a, gAudio.fsPreset, gAudio.fsPresetSize);
        }
        native_audio_amps[i][0] = (uint32_t)a.family << 16 | a.id;
        native_audio_amps[i][1] = (uint32_t)rc;
        if (!rc) {amp_read_status(&kAmpBus, &a); native_audio_amps[i][2] = a.status; found |= 1 << i;}
        else {
            // What the engine reported, and whether the bus itself works: the USB-C audio switch (FSA4480, 0x42) shares it.
            failed |= 1 << i;
            const uint8_t reg = 0;
            native_audio_amps[i][2] = (uint32_t)gAudio.bus.error << 24 | (gAudio.bus.error_status & 0xffffff);
            native_audio_amps[i][3] = transfer(0x42, &reg, 1, 1) ? 0x4200u | (gAudio.bus.rx & 0xff)
                                                                 : 0xe0000000u | (uint32_t)gAudio.bus.error << 24 | (gAudio.bus.error_status & 0xffffff);
        }
    }
    native_audio_stats[6] = found;
    native_audio_stats[8] = failed;
    return found != 0;
}

void powerAmps(bool on) {
    int32_t powered = 0;
    for (unsigned i = 0; i < AMP_COUNT; ++i) {
        Amp &a = gAudio.amps[i];
        if (!(native_audio_stats[6] & (1 << i))) continue;
        if (amp_power(&kAmpBus, &a, on ? 1 : 0, gAudio.bclk, gAudio.rate, (uint8_t)gAudio.fsVolume)) native_audio_stats[8] = native_audio_stats[8] | (1 << i);
        if (a.powered) powered |= 1 << i;
    }
    native_audio_stats[7] = powered;
}

// While playing: one try per register, since the retries' 3 s sleep would starve the DSP.
void readAmpStatus() {
    static const uint8_t kRegs[8] = {0x00, 0x06, 0x10, 0x11, 0x16, 0x17, 0x30, 0x0e};
    for (unsigned i = 0; i < AMP_COUNT; ++i) {
        const Amp &a = gAudio.amps[i];
        if (!(native_audio_stats[6] & (1 << i))) continue;
        const bool fs = a.family == AmpFs19xx;
        uint16_t v[8];
        for (unsigned k = 0; k < (fs ? 8u : 1u); ++k) {
            const uint8_t reg = fs ? kRegs[k] : (uint8_t)0x01;   // AW SYSST
            const bool ok = transfer(a.address, &reg, 1, 2);
            const uint32_t rx = gAudio.bus.rx;
            v[k] = ok ? (uint16_t)((rx & 0xff) << 8 | ((rx >> 8) & 0xff)) : (uint16_t)0xffff;
        }
        native_audio_amps[i][3] = v[0];
        if (fs) for (unsigned k = 0; k < 4; ++k) native_audio_amps[4 + i][k] = (uint32_t)v[2 * k] << 16 | v[2 * k + 1];
    }
    samplePins();
}

// The port, from what was found and amethyst-audio-bus.
void choosePort() {
    uint32_t b = gAudio.bus_, mode = b & 3;
    const bool fs = gAudio.amps[0].family == AmpFs19xx || gAudio.amps[1].family == AmpFs19xx;
    if (!mode) mode = fs ? 2 : 1;
    gAudio.rate = gAudio.rateArg == 48000 || gAudio.rateArg == 96000 ? gAudio.rateArg : (fs ? 96000 : kRate);
    gAudio.up = gAudio.rate / kRate;
    amethyst_audio_diag[6] = (int32_t)gAudio.rate;
    gAudio.tdm = mode == 2;
    if (gAudio.tdm) {
        const uint32_t slots = (b >> 8) & 0xff, width = (b >> 16) & 0xff;
        gAudio.tdmPort = ArTdm{AR_LPAIF_WSA, 0, 0x3, (uint16_t)(slots ? slots : 4), (uint16_t)(width == 32 ? 32 : 16),
                               (uint16_t)((b >> 24) & 3), (uint16_t)((b >> 28) & 1), (uint16_t)(((b >> 26) & 3) ? ((b >> 26) & 3) - 1 : 1), gAudio.lanes};
        gAudio.deviceBits = gAudio.tdmPort.slot_width;
        gAudio.bclk = gAudio.rate * gAudio.tdmPort.nslots * gAudio.tdmPort.slot_width;
    } else {
        const uint32_t lines = (b >> 4) & 0xf, width = (b >> 16) & 0xff;
        gAudio.i2s = ArI2s{0, (uint16_t)(lines ? lines : AR_I2S_SD0), 0, AR_LPAIF_WSA};
        gAudio.deviceBits = width == 16 ? 16 : 32;
        gAudio.bclk = gAudio.rate * 2 * gAudio.deviceBits;
    }
    // the stream is 16-bit (the playback converter widens it for the device); at 96 kHz a period carries 960 frames (3840 bytes = kPeriodMax)
    gAudio.periodBytes = kPeriodFrames * gAudio.up * kChannels * 2;
    amethyst_audio_ioa2[6] = (int32_t)((gAudio.tdm ? 2u : 1u) | (uint32_t)gAudio.deviceBits << 8 |
                                       (uint32_t)(gAudio.tdm ? gAudio.tdmPort.nslots : 2) << 16);
}

bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.dspUp, __ATOMIC_ACQUIRE)) {
        if (nowMs() >= end) return false;
        IOSleep(10);
    }
    return true;
}

// Asks until the framework manager says ready (status 1), 100 ms apart, at most 100 times.
bool dspReady() {
    uint8_t b[GPR_MAX_PACKET];
    for (unsigned query = 0; query < 100; ++query) {
        GprPacket q = {};
        q.dst_domain = GPR_DOMAIN_ADSP; q.src_domain = GPR_DOMAIN_APPS; q.src_port = kPort; q.dst_port = GPR_PORT_APM;
        q.token = ++gAudio.token; q.opcode = GPR_OP_APM_GET_SPF_STATE;
        if (send(b, gpr_encode(b, sizeof b, &q, nullptr, 0))) {
            const uint64_t end = nowMs() + 1000;
            ArAnswer a;
            while (nowMs() < end && nextAnswer(a, 1000)) {
                if (a.opcode == GPR_OP_APM_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; if (a.status == 1) return true; break;}
                if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == GPR_OP_APM_GET_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; break;}
            }
        }
        IOSleep(100);
    }
    return false;
}

// The machine driver's PRM requests for the senary port: the LPASS core and the interface bit clock (msm_common.c: TDM rate x slot width
// x slots with qcom,tdm-clk-attribute 4, "invert couple no"; MI2S rate x 2 x width with qcom,mi2s-clk-attribute 1). Not fatal.
void prmVotes() {
    uint8_t b[GPR_MAX_PACKET];
    int32_t core = 0xff, clock = 0xff, status;
    if (gAudio.prm & 1) {
        command(ar_prm_vote(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_HW_MACRO, 1), b, AR_OP_PRM_REQUEST, &status);
        core = status < 0 ? 0xff : status & 0xff;
        gAudio.coreVote = status == 0;
    }
    if (gAudio.prm & 2) {
        command(ar_prm_clock_attr(b, sizeof b, AR_PRM_IID, ++gAudio.token, gAudio.tdm ? kPrmSenTdmIbit : kPrmSenMi2sIbit, gAudio.bclk,
                                  gAudio.tdm ? kAttrInvertCoupleNo : kAttrCoupleNo), b, AR_OP_PRM_REQUEST, &status);
        clock = status < 0 ? 0xff : status & 0xff;
    }
    native_audio_stats[11] = core | clock << 8;
}

bool openGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {gAudio.rate, 16, kChannels}, device = {gAudio.rate, gAudio.deviceBits, kChannels};
    const uint32_t open = gAudio.tdm ? ar_open_speaker_tdm_device(b, sizeof b, kPort, ++gAudio.token)
                                     : ar_open_speaker_device(b, sizeof b, kPort, ++gAudio.token);
    if (!command(open, b, AR_OP_GRAPH_OPEN)) {fail(54); return false;}
    const uint32_t config = gAudio.tdm ? ar_config_speaker_tdm(b, sizeof b, kPort, ++gAudio.token, &device, &gAudio.tdmPort)
                                       : ar_config_speaker_device(b, sizeof b, kPort, ++gAudio.token, &device, &gAudio.i2s);
    if (!command(config, b, AR_OP_SET_CFG)) {fail(55); return false;}
    if (!command(ar_open_playback_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(56); return false;}
    if (!command(ar_config_playback_stream(b, sizeof b, kPort, ++gAudio.token, &f, &device), b, AR_OP_SET_CFG)) {fail(57); return false;}
    if (!command(ar_config_playback_shmem(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(58); return false;}
    if (!command(ar_map(b, sizeof b, kPort, ++gAudio.token, gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) {fail(53); return false;}
    return true;
}

// ---- serving the Speaker endpoint ----
// Period n of this run carries the endpoint's frames (n - first) * 480 - lag on: the endpoint's time is the DSP's returned periods
// (native_ioa2_on_output_dma), and iOS writes its ring a little ahead of that time, so the reader stays lag frames behind it. Frames before
// the run's start are silence. The volume control and amethyst-audio-atten scale the samples.
void fill(int16_t *dst, uint64_t n) {
    const uint32_t frames = kPeriodFrames;
    if (gAudio.tone) {
        const unsigned shift = gAudio.toneAtten / 6 > 15 ? 15 : gAudio.toneAtten / 6;
        for (uint32_t i = 0; i < frames; ++i) {dst[2 * i] = dst[2 * i + 1] = (int16_t)(kSine[gAudio.toneAt % 64] >> shift); gAudio.toneAt++;}
        amethyst_audio_ioa2[4] = amethyst_audio_ioa2[4] + 1;
        return;
    }
    NativeIOA2SharedState *s = gAudio.ioa2;
    if (!s || !__atomic_load_n(&s->speaker_running, __ATOMIC_ACQUIRE) || !s->speaker_ring) {
        memset(dst, 0, frames * kChannels * 2);
        amethyst_audio_ioa2[4] = amethyst_audio_ioa2[4] + 1;
        return;
    }
    const uint32_t volume = __atomic_load_n(&s->speaker_volume, __ATOMIC_RELAXED);
    amethyst_audio_ioa2[5] = (int32_t)volume;
    // Q15 gain: the endpoint's volume curve, then amethyst-audio-atten in 6 dB steps (a shift) and the remainder by 0.5 dB approximations.
    uint32_t q15 = native_ioa2_volume_q15(volume);
    q15 >>= gAudio.atten / 6;
    static const uint16_t kFine[6] = {32768, 29205, 26029, 23198, 20675, 18427};   // 0..5 dB
    q15 = (q15 * kFine[gAudio.atten % 6]) >> 15;
    const int64_t start = (int64_t)((n - gAudio.first) * kPeriodFrames) - (int64_t)gAudio.lag;
    const int16_t *ring = s->speaker_ring;
    int32_t peak = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        const int64_t t = start + i;
        if (t < 0) {dst[2 * i] = dst[2 * i + 1] = 0; continue;}
        const uint32_t idx = (uint32_t)((uint64_t)t % NATIVE_IOA2_RING_FRAMES) * kChannels;
        for (uint32_t c = 0; c < kChannels; ++c) {
            const int32_t v = ring[idx + c] < 0 ? -(int32_t)ring[idx + c] : ring[idx + c];
            if (v > peak) peak = v;
        }
        dst[2 * i] = (int16_t)(((int32_t)ring[idx] * (int32_t)q15) >> 15);
        dst[2 * i + 1] = (int16_t)(((int32_t)ring[idx + 1] * (int32_t)q15) >> 15);
    }
    amethyst_audio_ioa2[3] = amethyst_audio_ioa2[3] + 1;
    amethyst_audio_ioa2[8] = peak;
    if (peak > amethyst_audio_ioa2[9]) amethyst_audio_ioa2[9] = peak;
    if (peak > amethyst_audio_ioa2[14]) amethyst_audio_ioa2[14] = peak;
}

bool submit(uint64_t n) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t slot = (uint32_t)(n % kSlots);
    int16_t *dst = reinterpret_cast<int16_t *>(gAudio.bufferVa + slot * kPeriodMax);
    fill(dst, n);
    // 96 kHz port: each of the 480 frames twice, from the end so nothing is overwritten before it is read.
    if (gAudio.up == 2) {
        uint32_t *frame = reinterpret_cast<uint32_t *>(dst);   // one 16-bit stereo frame
        for (uint32_t i = kPeriodFrames; i-- > 0; ) frame[2 * i + 1] = frame[2 * i] = frame[i];
    }
    cacheClean(dst, gAudio.periodBytes);
    if (!send(b, ar_write(b, sizeof b, kPort, (uint32_t)n, gAudio.dspAddr + slot * kPeriodMax, gAudio.handle, gAudio.periodBytes))) return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.inFlight++;
    return true;
}

bool graphs(uint32_t opcode) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t first = opcode == AR_OP_GRAPH_STOP ? AR_SG_PLAY : AR_SG_SPEAKER, second = first == AR_SG_PLAY ? AR_SG_SPEAKER : AR_SG_PLAY;
    const bool a = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, first), b, opcode);
    const bool c = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, second), b, opcode);
    if (!(a && c) && opcode != AR_OP_GRAPH_STOP && !amethyst_audio_diag[5]) amethyst_audio_diag[5] = (int32_t)(a ? second : first);
    return a && c;
}

void startOutput() {
    if (gAudio.running || nowMs() < gAudio.retryAt) return;
    lpiPins();
    if (!graphs(AR_OP_GRAPH_PREPARE) || !graphs(AR_OP_GRAPH_START)) {
        // A subgraph whose start failed answers a second start with success and never runs (gpu42-16kaud3: every first start failed, the
        // next one "worked" and no buffer came back). Stop both, so the next try is a real one, and leave the DSP a moment.
        graphs(AR_OP_GRAPH_STOP);
        gAudio.retryAt = nowMs() + 1000;
        return;
    }
    gAudio.next = gAudio.done = gAudio.first = gAudio.runFirst = 0;
    gAudio.inFlight = 0;
    gAudio.running = true;
    gAudio.epoch = gAudio.ioa2 ? __atomic_load_n(&gAudio.ioa2->output_epoch, __ATOMIC_ACQUIRE) : 0;
    while (gAudio.inFlight < kInFlight && submit(gAudio.next)) gAudio.next++;
    // The bit clock runs now: the amplifiers' PLLs lock on it.
    powerAmps(true);
    native_audio_stats[14] = native_audio_stats[14] + 1;
}

void stopOutput() {
    if (!gAudio.running) return;
    gAudio.running = false;
    powerAmps(false);
    graphs(AR_OP_GRAPH_STOP);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
}

void handle(const ArAnswer &a) {
    if (a.opcode == AR_OP_WRITE_DONE) {
        native_audio_stats[5] = native_audio_stats[5] + 1;
        if (a.status) native_audio_stats[1] = (int32_t)a.status;
        if (gAudio.inFlight) gAudio.inFlight--;
        gAudio.done++;
        if (gAudio.ioa2 && !gAudio.tone && __atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE))
            native_ioa2_on_output_dma(NATIVE_IOA2_ROUTE_SPEAKER, (gAudio.done - gAudio.runFirst) * kPeriodFrames, mach_absolute_time());
        if (gAudio.running) while (gAudio.inFlight < kInFlight && submit(gAudio.next)) gAudio.next++;
        if (gAudio.running && (gAudio.done - gAudio.runFirst) % 500 == 10) readAmpStatus();   // 100 ms after a start, then every 5 s
    } else if (a.opcode == GPR_OP_BASIC_RESULT && a.status) {
        native_audio_stats[1] = (int32_t)a.status;
        noteError(a.result_opcode, a.status);
    }
}

// Serves the endpoint until the end of time; with ms > 0 it returns after ms (the test tone).
void serve(uint32_t ms) {
    const uint64_t end = ms ? nowMs() + ms : 0;
    for (;;) {
        if (!ms && gAudio.ioa2) {
            native_ioa2_audio_tick();
            amethyst_audio_ioa2[10] = (int32_t)__atomic_load_n(&gAudio.ioa2->control_sets, __ATOMIC_RELAXED);
            amethyst_audio_ioa2[11] = (int32_t)__atomic_load_n(&gAudio.ioa2->control_last, __ATOMIC_RELAXED);
            amethyst_audio_ioa2[12] = (int32_t)__atomic_load_n(&gAudio.ioa2->speaker_volumes, __ATOMIC_RELAXED);
            const int32_t starts = (int32_t)__atomic_load_n(&gAudio.ioa2->speaker_starts, __ATOMIC_RELAXED);
            if (starts != amethyst_audio_ioa2[13]) {
                amethyst_audio_ioa2[13] = starts;
                amethyst_audio_ioa2[15] = amethyst_audio_ioa2[14];
                amethyst_audio_ioa2[14] = 0;
            }
            const bool want = __atomic_load_n(&gAudio.ioa2->speaker_running, __ATOMIC_ACQUIRE) != 0;
            const uint32_t epoch = __atomic_load_n(&gAudio.ioa2->output_epoch, __ATOMIC_ACQUIRE);
            if (want) {
                gAudio.stopAsked = 0;
                if (!gAudio.running) {startOutput(); if (gAudio.running) amethyst_audio_ioa2[2] = amethyst_audio_ioa2[2] + 1;}
                else if (epoch != gAudio.epoch) {
                    // iOS restarted the endpoint: its time starts again at 0 from the next reported position (the driver takes the
                    // first report after a start as its base), so the ring is read from there.
                    gAudio.epoch = epoch;
                    gAudio.first = gAudio.next;
                    amethyst_audio_ioa2[2] = amethyst_audio_ioa2[2] + 1;
                }
            } else if (gAudio.running && !gAudio.stopAsked) gAudio.stopAsked = nowMs();
            else if (gAudio.running && nowMs() - gAudio.stopAsked >= kKeepMs) {gAudio.stopAsked = 0; stopOutput();}
        }
        ArAnswer a;
        if (nextAnswer(a, gAudio.running ? 20 : 200)) handle(a);
        if (end && nowMs() >= end) return;
    }
}

void playTone() {
    gAudio.tone = true;
    gAudio.toneAt = 0;
    startOutput();
    serve(gAudio.toneMs);
    stopOutput();
    gAudio.tone = false;
}

// Publishes the endpoints once: the Speaker (silent unless the speaker path serves it) and the Actuator when the haptics driver offers
// its operations (its start runs here and decides).
void publish() {
    if (gAudio.published) return;
    gAudio.published = true;
    NativeIOA2Config cfg;
    native_ioa2_config_init_defaults(&cfg);
    native_ioa2_config_set_slew_19_2mhz(&cfg);   // the 19.2 MHz generic timer
    cfg.initial_route = NATIVE_IOA2_ROUTE_SPEAKER;
    cfg.endpoint_mask = NATIVE_IOA2_EP_SPEAKER;
    cfg.speaker_channels = kChannels;
    cfg.manufacturer = "Apple";
    // iPhone17,2's speaker routes need the HAL's speaker protection, which needs Apple's amplifier telemetry. What stands in for it here is
    // the fixed attenuation after the volume (amethyst-audio-atten): it is claimed only while that is at least 6 dB.
    cfg.speaker_protection = gAudio.atten >= 6;
    const NativeIOA2ActuatorOps *ops = amethyst_haptics_ops ? amethyst_haptics_ops() : nullptr;
    if (ops && ops->start) {cfg.enable_actuator = true; cfg.actuator_ops = ops;}
    const int rc = native_ioa2_audio_publish(&cfg);
    amethyst_audio_ioa2[0] = rc ? -rc : 1;
    if (rc) {amethyst_audio_ioa2[1] = (int32_t)((amethyst_haptics_ops ? 1u << 16 : 0u) | (ops ? 1u << 17 : 0u)); return;}
    gAudio.ioa2 = native_ioa2_audio_state();
    // ep bits 16 and 17: the haptics driver is linked in, and it offered its operations (amethyst-haptics parsed).
    amethyst_audio_ioa2[1] = (int32_t)(cfg.endpoint_mask | (gAudio.ioa2 && gAudio.ioa2->actuator_ring ? 8u : 0u) |
                                       (amethyst_haptics_ops ? 1u << 16 : 0u) | (ops ? 1u << 17 : 0u));
}

bool speakerPath() {
    // First of all: the DSP opens "adsp_apps" once, when it comes up. An open that finds no client is not repeated, and with a slow
    // amplifier the client came too late (gpu42-16kaud9: failed step 51 with the open on the DSP's list).
    if (!sheng_adsp_channel || !sheng_adsp_send) {fail(50); return false;}
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr);
    if (!gAudio.channel) {fail(50); return false;}
    stage(10);
    if (!setupBuffer()) {fail(10); return false;}
    if (!setupSmmu()) {fail(11); return false;}
    stage(20);
    if (!setupPins()) {fail(20); return false;}
    stage(30);
    if (!setupClocks()) {fail(30); return false;}
    if (!setupBus()) {fail(31); return false;}
    stage(40);
    // gpu42-16kaud5: both amplifiers refused every try after one reset pulse, where the same code had found them a boot earlier.
    bool amps = setupAmps();
    for (unsigned again = 0; !amps && again < 2; ++again) {resetAmps(); amps = setupAmps();}
    if (!amps) {fail(40); return false;}
    choosePort();
    stage(50);
    if (!waitUp(60000)) {fail(51); return false;}
    stage(51);
    if (!dspReady()) {fail(52); return false;}
    stage(52);
    prmVotes();
    lpiPins();
    if (!openGraphs()) return false;
    stage(56);
    return true;
}

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-audio");
    const uint64_t start = nowMs();
    const bool path = (gAudio.mode & 2) && speakerPath();
    if (path && gAudio.toneMs) playTone();
    publish();
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    if (!path) return;   // silent endpoints: the driver's own timer keeps their time
    stage(60);
    serve(0);
}
}  // namespace

extern "C" void amethyst_audio_probe(void) {
    static bool once;
    if (once) return;
    once = true;
    unsigned mode = 0;
    if (!PE_parse_boot_argn("amethyst-audio", &mode, sizeof mode) || !mode || mode > 7) return;
    gAudio.mode = mode;
    gAudio.toneMs = (mode & 4) ? 1500 : 0;
    gAudio.toneAtten = 18;
    gAudio.atten = 6;
    gAudio.prm = 3;
    gAudio.lanes = 2;   // stock: the TDM sink plays on data line 1 (ShengAudioReach.c PARAM_TDM_LANE)
    gAudio.lag = 2400;
    gAudio.fsVolume = 255;
    PE_parse_boot_argn("amethyst-audio-tone-ms", &gAudio.toneMs, sizeof gAudio.toneMs);
    PE_parse_boot_argn("amethyst-audio-tone-atten", &gAudio.toneAtten, sizeof gAudio.toneAtten);
    PE_parse_boot_argn("amethyst-audio-atten", &gAudio.atten, sizeof gAudio.atten);
    PE_parse_boot_argn("amethyst-audio-prm", &gAudio.prm, sizeof gAudio.prm);
    PE_parse_boot_argn("amethyst-audio-lag", &gAudio.lag, sizeof gAudio.lag);
    PE_parse_boot_argn("amethyst-audio-bus", &gAudio.bus_, sizeof gAudio.bus_);
    PE_parse_boot_argn("amethyst-audio-fs-vol", &gAudio.fsVolume, sizeof gAudio.fsVolume);
    PE_parse_boot_argn("amethyst-audio-lanes", &gAudio.lanes, sizeof gAudio.lanes);
    PE_parse_boot_argn("amethyst-audio-rate", &gAudio.rateArg, sizeof gAudio.rateArg);
    if (gAudio.atten > 90) gAudio.atten = 90;
    if (gAudio.fsVolume > 255) gAudio.fsVolume = 255;
    if (gAudio.lag > NATIVE_IOA2_RING_FRAMES - kPeriodFrames) gAudio.lag = NATIVE_IOA2_RING_FRAMES - kPeriodFrames;
    native_audio_stats[0] = 1;
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    if (!gAudio.lock || !gAudio.ringLock) {fail(2); return;}
    thread_t thread;
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) {fail(3); return;}
    thread_deallocate(thread);
}
