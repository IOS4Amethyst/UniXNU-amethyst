// SPDX-License-Identifier: BSD-2-Clause-Patent
// The motion, light and proximity sensors, which hang off the audio DSP's sensor domain (Qualcomm's sensor hub). Two parts, both portable C from
// UniXNU/QcomQshSensors (upstream/), driven here over our own DSP link (wifi/ShengAdsp.h):
//   file service  the DSP opens the channel fastrpcglink-apps-dsp and reads its sensor settings through it, on Android from sensors.qti. We
//                 answer from one file in the add-on, made from the phone's own settings and calibration. Nothing is ever written to storage.
//   hub client    QMI service 400 on the DSP's packet router (wifi/ShengQrtr.c): which sensors there are, their data sheet, their samples.
//
// Off without /chosen amethyst-sensors (u32), bits: 1 file service, 2 ask the hub for its sensors (no samples), 4 list every data type too,
// 8 take samples for the first two minutes (counts, and every 5 s one line with gravity, brightness and near/far),
// 16 give iOS the orientation of the phone (automatic rotation), 32 the accelerometer, gyroscope and compass for apps (AmethystSensorHid.cpp),
// 64 device motion for iOS and apps: attitude, turn rate and heading, worked out here from those three (upstream/SensorsCompass.c).
// With the screen off the orientation is not worked out, so the accelerometer rests then.
#include <IOKit/IOCatalogue.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/c++/OSKext.h>
#include <mach/kmod.h>
#include "AmethystSensorHid.h"
#include "SensorHidReports.h"
#include "ShengAdsp.h"
#include "SmmuBypass.h"
#include "SmmuTableLock.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" {
#include "SensorsCore.h"
#include "SensorsRpc.h"
#include "ShengQrtrClient.h"
int amethyst_sensor_pack_read(uint8_t **data, size_t *size);   // wifi/AsteroidsWifiFiles.c
ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
bool amethyst_chosen_u32(const char *name, uint32_t *value);
// The [sensors] row: [0] switch, [1] hub stage, [2] its error, [3] found, [4] described (bit per kind, PaganiSensors.h), [5] requests, [6] answers,
// [7] refused, [8] reports, [9] malformed, [10] file service stage, [11] its error, [12] calls, [13] files opened, [14] missing, [15] refused calls,
// [16] unknown calls, [17] KiB read, [18] streams in pass-through (bits), [19] pack KiB or negative error, [20] messages dropped here
volatile int32_t native_sensor_stats[21] __attribute__((used));
char *native_sensor_lines;                 // 512 lines of 112 bytes, a ring
volatile uint32_t native_sensor_lines_n;
void amethyst_sensors_start(void);
void amethyst_sensors_screen(void);
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));
kern_return_t OSKextLoadKextWithIdentifier(const char *);
}
static_assert((int)SHR_ACCEL == PaganiSensorAccel && (int)SHR_GYRO == PaganiSensorGyro && (int)SHR_MAG == PaganiSensorMag, "one numbering");

namespace {
constexpr uint64_t kSmmu = 0x15000000ull, kSmmuBytes = 0xd0000ull;
// In the unused memory of the compute DSP (0x9db00000 + 15 MiB, never started here), behind the modem's file buffer (ModemLayout.h).
constexpr uint64_t kArena = 0x9de00000ull;
static_assert(kArena >= 0x9db00000ull && kArena + SSR_ARENA_BYTES <= 0x9ea00000ull && !(kArena & 0x3fff), "arena outside the compute DSP's memory");
constexpr uint16_t kStreams[] = {0x1004, 0x1064};   // the sensor domain's (volcano-dsp.dtsi, compute_cb11), context bank 4
constexpr uint32_t kLines = 512, kLineBytes = 112, kSlots = 64, kSlotBytes = 4096;

struct Message {uint32_t connection, node, port, length; uint8_t data[kSlotBytes];};
uint32_t gMode;
SnsCore *gHub;
SsrCore *gRpc;
ShengAdspChannel *gChannel;
IOLock *gRingLock;
Message *gRing;
uint32_t gHead, gCount;
volatile uint32_t gHubEvent, gRpcEvent;
uint8_t *gPack;
size_t gPackBytes;

uint64_t nowMs(void *) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
void trace(void *, const char *line) {
    if (!line || !native_sensor_lines) return;
    // The DSP opens hundreds of settings files, one per group ("…/lsm6dsv_0.json.lsm6dsv_0.accel"): one line per source file, in order.
    char text[kLineBytes];
    if (const char *open = strnstr(line, "rpc open", 40)) {
        static char last[56];
        const bool write = !strncmp(open, "rpc open-w", 10);
        const char *base = open + (write ? 11 : 9);
        for (const char *p = base; *p && *p != ' '; ++p) if (*p == '/') base = p + 1;
        char name[56];
        strlcpy(name, base, sizeof name);
        if (char *json = strnstr(name, ".json", sizeof name)) *json = 0;
        snprintf(text, sizeof text, "%s %s", write ? "w" : "r", name);
        if (!strncmp(last, text, sizeof last - 1)) return;
        strlcpy(last, text, sizeof last);
        line = text;
    }
    const uint32_t i = __atomic_fetch_add(&native_sensor_lines_n, 1u, __ATOMIC_RELAXED) % kLines;
    snprintf(native_sensor_lines + i * kLineBytes, kLineBytes, "%.110s", line);
}
void wake(volatile uint32_t &event) {
    __atomic_store_n(&event, 1u, __ATOMIC_SEQ_CST);
    thread_wakeup(const_cast<uint32_t *>(&event));
}
void sleepFor(volatile uint32_t &event, uint32_t ms) {
    uint64_t deadline;
    clock_interval_to_deadline(ms ? ms : 1, kMillisecondScale, &deadline);
    assert_wait_deadline(const_cast<uint32_t *>(&event), THREAD_UNINT, deadline);
    if (__atomic_exchange_n(&event, 0u, __ATOMIC_SEQ_CST)) clear_wait(current_thread(), THREAD_AWAKENED);
    else {
        thread_block(THREAD_CONTINUE_NULL);
        __atomic_store_n(&event, 0u, __ATOMIC_SEQ_CST);
    }
}

// ---- the file service: its own thread; the DSP's memory is the arena
void rpcState(void *, int up) {if (gRpc) {ssr_core_channel(gRpc, up); wake(gRpcEvent);}}
void rpcReceive(void *, const uint8_t *data, uint32_t length) {
    if (!gRpc || length < 12) return;
    ssr_core_receive(gRpc, data, length);
    wake(gRpcEvent);
}
int rpcSend(void *, const uint8_t *message, uint32_t length) {return sheng_adsp_send(gChannel, message, length) ? -1 : 0;}
void rpcWait(void *, uint32_t ms) {sleepFor(gRpcEvent, ms);}
void rpcPublish(void *) {__asm__ volatile("dsb sy" ::: "memory");}
uint32_t smmuRead(void *va, unsigned offset) {return *reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(va) + offset);}
void smmuWrite(void *va, unsigned offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(va) + offset) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
int rpcPrepare(void *) {
    IODeviceMemory *memory = IODeviceMemory::withRange(kSmmu, kSmmuBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    if (!map) return -12;
    const smmu_io io = {reinterpret_cast<void *>(map->getVirtualAddress()), smmuRead, smmuWrite};
    int32_t done = 0;
    {
        SmmuTableLock lock;
        for (unsigned i = 0; i < 2; ++i) {
            const smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], kArena, SSR_ARENA_BYTES);
            const char *error = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
            if (!error) done |= 1 << i; else trace(nullptr, error);
        }
    }
    map->release();
    native_sensor_stats[18] = done;
    return done == 3 ? 0 : -5;
}
int packSize(void *, uint64_t *size) {
    if (!gPack) {
        const int error = amethyst_sensor_pack_read(&gPack, &gPackBytes);
        native_sensor_stats[19] = error ? -error : (int32_t)(gPackBytes >> 10);
        if (error) return error == 2 || error == 35 ? SsrPackNotYet : SsrPackError;   // ENOENT, EAGAIN: the add-on is not there yet
    }
    *size = gPackBytes;
    return SsrPackOk;
}
int packRead(void *, uint64_t offset, void *to, uint32_t length) {
    if (!gPack || offset > gPackBytes || length > gPackBytes - offset) return -1;
    memcpy(to, gPack + offset, length);
    return 0;
}
void *rpcAlloc(void *, uint32_t bytes) {return bytes ? IOMallocZeroData(bytes) : nullptr;}
void rpcThread(void *, wait_result_t) {
    while (ssr_core_step(gRpc)) {
        const SsrStatus &s = gRpc->status;
        const int32_t v[] = {s.stage, s.error, (int32_t)s.calls, (int32_t)s.opens, (int32_t)s.missing, (int32_t)s.refused, (int32_t)s.unknown, (int32_t)(s.bytes >> 10)};
        for (unsigned i = 0; i < 8; ++i) native_sensor_stats[10 + i] = v[i];
        // Never serve the DSP without its settings: its registry sensor then aborts the whole DSP, and sound and battery go with it (seen in
        // s1). Not answering at all is what it lived with before.
        if (gRpc->pack_done && !gRpc->pack.count) {
            trace(nullptr, "file service: no settings, the DSP is left alone");
            native_sensor_stats[11] = -2;
            return;
        }
    }
    native_sensor_stats[10] = gRpc->status.stage;
    native_sensor_stats[11] = gRpc->status.error;
}
bool startRpc() {
    static const SsrOps ops = {nullptr, nowMs, rpcSend, rpcWait, trace, rpcPublish, rpcPrepare, packSize, packRead, rpcAlloc};
    static const ShengAdspClient client = {rpcState, rpcReceive};
    IODeviceMemory *memory = IODeviceMemory::withRange(kArena, SSR_ARENA_BYTES);
    IOMemoryMap *map = memory ? memory->map(kIOMapWriteCombineCache) : nullptr;
    OSSafeReleaseNULL(memory);
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocZeroData(SSR_BOUNCE));
    SsrCore *core = static_cast<SsrCore *>(IOMallocZeroData(sizeof(SsrCore)));
    if (!map || !bounce || !core || !sheng_adsp_channel) return false;
    volatile uint64_t *word = reinterpret_cast<volatile uint64_t *>(map->getVirtualAddress());
    // Is it really memory we may use? A pattern over the whole area, read back, then cleared.
    constexpr uint32_t words = SSR_ARENA_BYTES / 8;
    for (uint32_t i = 0; i < words; ++i) word[i] = 0xa5c30000a5c30000ull ^ i;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t bad = 0;
    for (uint32_t i = 0; i < words; ++i) if (word[i] != (0xa5c30000a5c30000ull ^ i)) ++bad;
    if (bad) {trace(nullptr, "file service: its memory does not hold data"); return false;}
    for (uint32_t i = 0; i < words; ++i) word[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    const SsrConfig config = {reinterpret_cast<uint8_t *>(map->getVirtualAddress()), kArena, SSR_ARENA_BYTES, bounce, 4242, SSR_CONTEXT_BANK, 1};
    ssr_core_init(core, &ops, &config);
    gRpc = core;
    gChannel = sheng_adsp_channel(SSR_CHANNEL, SSR_INTENT_SIZE, 16, 0, &client, nullptr);
    thread_t thread;
    if (!gChannel || kernel_thread_start(rpcThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    return true;
}

// ---- the hub client: messages are queued on the DSP's thread and handled on ours
void hubReceive(void *, uint32_t connection, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length) {
    IOLockLock(gRingLock);
    const bool room = gCount < kSlots && length <= kSlotBytes;
    if (room) {
        Message &m = gRing[(gHead + gCount++) % kSlots];
        m.connection = connection; m.node = node; m.port = from; m.length = length;
        memcpy(m.data, data, length);
    } else native_sensor_stats[20] = native_sensor_stats[20] + 1;
    IOLockUnlock(gRingLock);
    wake(gHubEvent);
}
void hubChanged(void *) {wake(gHubEvent);}
int hubSend(void *, unsigned connection, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length) {
    return sheng_qrtr_send(connection, node, port, data, length);
}
SnsSample gLast[PaganiSensorKinds];        // only the hub thread touches these
uint32_t gSamples[PaganiSensorKinds];
uint32_t gHid;                             // bit per SHR_ device iOS has
volatile uint32_t gDemand[SHR_KINDS];      // the interval iOS wants, us; 0 none
uint64_t gTestStart, gTestLine;
void hubSample(void *, const SnsSample *s) {
    if (s->kind >= PaganiSensorKinds) return;
    if ((gHid & 1u << s->kind) && s->kind <= PaganiSensorMag && gDemand[s->kind]) amethyst_sensor_hid_motion(s->kind, s->value);
    // Bit 128: what the light sensor on the back reports, for a decision about automatic brightness. The one under the screen only ever said 0.
    static uint32_t logged;
    if ((gMode & 128) && s->kind == PaganiSensorLight && logged < 60 && (!gSamples[s->kind] || s->value[0] != gLast[s->kind].value[0])) {
        ++logged;
        char line[60];
        snprintf(line, sizeof line, "[sensors] back light %d raw %d n=%u", s->value[0], s->value[1], gSamples[s->kind]);
        trace(nullptr, line);
    }
    gLast[s->kind] = *s;
    ++gSamples[s->kind];
}
// Bit 8: the samples of the first two minutes after the hub is there.
void sampleTest(int up) {
    if (!(gMode & 8) || up != 1) return;
    const uint64_t t = nowMs(nullptr);
    constexpr uint64_t kLength = 120000;
    if (!gTestStart) gTestStart = t;
    const bool on = t - gTestStart < kLength;
    static const struct {unsigned kind; uint32_t us;} kinds[] = {{PaganiSensorAccel, 100000}, {PaganiSensorGyro, 100000}, {PaganiSensorMag, 100000}, {PaganiSensorProximity, 200000}};
    for (const auto &k : kinds) sns_core_demand(gHub, k.kind, on ? k.us : 0);
    if (t < gTestLine || t - gTestStart > kLength + 5000) return;
    gTestLine = t + 5000;
    char line[kLineBytes];
    const int32_t *a = gLast[PaganiSensorAccel].milli;
    snprintf(line, sizeof line, "[sensors] test %us a=%d,%d,%d lux=%d near=%d n=%u/%u/%u/%u/%u", (unsigned)((t - gTestStart) / 1000), a[0], a[1], a[2],
             gLast[PaganiSensorLight].value[0], gLast[PaganiSensorProximity].value[0], gSamples[PaganiSensorAccel], gSamples[PaganiSensorGyro],
             gSamples[PaganiSensorMag], gSamples[PaganiSensorLight], gSamples[PaganiSensorProximity]);
    trace(nullptr, line);
}
void hubFound(void *, unsigned) {}
void hubOrientation(void *, int state) {
    static uint32_t logged;
    char line[40];
    if (logged++ < 40) {snprintf(line, sizeof line, "[sensors] orientation %d", state); trace(nullptr, line);}
    if (gHid & 1u << SHR_ORIENT) amethyst_sensor_hid_orientation(state);
}
bool screenOff() {return &native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE);}
// What iOS wants, handed to the hub; every 10 s a row about it.
void serveIos() {
    if (!gHid) return;
    gHub->cfg.orient = (gHid & 1u << SHR_ORIENT) && !screenOff();
    if (!(gMode & 8)) for (unsigned k = 0; k < SHR_ORIENT; ++k) sns_core_demand(gHub, k, __atomic_load_n(&gDemand[k], __ATOMIC_ACQUIRE));
    // Device motion rests with the screen off: only what is on screen uses it.
    const uint32_t six = __atomic_load_n(&gDemand[SHR_FUSED6], __ATOMIC_ACQUIRE), nine = __atomic_load_n(&gDemand[SHR_FUSED9], __ATOMIC_ACQUIRE);
    sns_core_compass_demand(gHub, screenOff() ? 0 : six && (!nine || six < nine) ? six : nine);
    static uint64_t next;
    static char last[kLineBytes];
    const uint64_t t = nowMs(nullptr);
    if (t < next) return;
    next = t + 10000;
    char line[kLineBytes];
    amethyst_sensor_hid_row(line, sizeof line);
    if (!strncmp(line, last, sizeof last)) return;
    strlcpy(last, line, sizeof last);
    trace(nullptr, line);
}
// The devices iOS finds. Before iOS starts looking, so without waiting for the hub.
void startHid(uint32_t wanted) {
    const OSSymbol *name = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *meta = name && !OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily") ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!meta || meta->getClassSize() != 208 || !OSKextRegisterBoardClasses) {trace(nullptr, "[sens-hid] no HID family"); return;}
    if (const OSReturn rc = OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_sensor_hid_static_init)) {
        char line[60];
        snprintf(line, sizeof line, "[sens-hid] classes %#x", rc);
        trace(nullptr, line);
        return;
    }
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ull) : nullptr;
    OSSafeReleaseNULL(match);
    if (!resource) {trace(nullptr, "[sens-hid] no HID resource"); return;}
    // Before the devices: the catalogue is asked when a device registers.
    if (OSArray *rules = OSArray::withCapacity(SHR_KINDS)) {
        char *text = static_cast<char *>(IOMallocData(1024));
        for (unsigned k = 0; text && k < SHR_KINDS; ++k) {
            OSObject *rule = wanted & 1u << k && shr_rule(text, 1024, k) ? OSUnserializeXML(text, static_cast<OSString **>(nullptr)) : nullptr;
            if (OSDictionary *d = OSDynamicCast(OSDictionary, rule)) rules->setObject(d);
            OSSafeReleaseNULL(rule);
        }
        if (text) IOFreeData(text, 1024);
        const unsigned count = rules->getCount();
        const bool added = count && gIOCatalogue->addDrivers(rules);
        char line[60];
        snprintf(line, sizeof line, "[sens-hid] rules %u added %u", count, added);
        trace(nullptr, line);
        rules->release();
    }
    uint32_t up = 0;
    for (unsigned k = 0; k < SHR_KINDS; ++k) {
        if (!(wanted & 1u << k)) continue;
        IOService *device = amethyst_sensor_hid_allocate(k);
        const bool attached = device && device->init() && device->attach(resource);
        if (attached && device->start(resource)) {up |= 1u << k; continue;}      // lives until reboot
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    resource->release();
    char line[60];
    snprintf(line, sizeof line, "[sens-hid] devices %x of %x", up, wanted);
    trace(nullptr, line);
    gHid = up;
}
static_assert((int)SHR_COMPASS_BYTES == SNS_COMPASS_REPORT_BYTES, "one report size");
void hubCompass(void *, uint64_t, const uint8_t *report, int32_t heading) {
    for (unsigned k = SHR_FUSED6; k <= SHR_FUSED9; ++k) if ((gHid & 1u << k) && gDemand[k]) amethyst_sensor_hid_fused(k, report);
    static uint64_t next;
    const uint64_t t = nowMs(nullptr);
    if (t < next) return;
    next = t + 10000;
    char line[kLineBytes];
    const SnsCompass &c = gHub->compass;
    snprintf(line, sizeof line, "[sensors] fusion heading=%d mag=%d bias=%d(%d,%d,%d) cal=%d dist=%d/%x", heading / 1000, c.last_mag_heading_mdeg / 1000,
             c.active_bias_src, c.active_bias[0] >> 16, c.active_bias[1] >> 16, c.active_bias[2] >> 16, c.mag_cal_acc, c.mag_disturbed, c.mag_disturb_reason);
    trace(nullptr, line);
}
void hubThread(void *, wait_result_t) {
    Message *m = static_cast<Message *>(IOMallocZeroData(sizeof(Message)));
    if (!m) return;
    int known = -1;
    for (uint32_t generation = 0;;) {
        for (;;) {
            IOLockLock(gRingLock);
            const bool any = gCount != 0;
            if (any) {
                const Message &from = gRing[gHead];
                m->connection = from.connection; m->node = from.node; m->port = from.port; m->length = from.length;
                memcpy(m->data, from.data, from.length);
                gHead = (gHead + 1) % kSlots;
                --gCount;
            }
            IOLockUnlock(gRingLock);
            if (!any) break;
            sns_core_receive(gHub, m->connection, m->node, m->port, m->data, m->length);
        }
        uint32_t node = 0, port = 0, instance = 0, links = 0;
        const int up = sheng_qrtr_find(SSC_QMI_SERVICE, &node, &port, &instance, &links);
        if (up != known || links != generation) {
            known = up;
            generation = links;
            sns_core_server(gHub, up, node, port, instance, links);
        }
        sampleTest(up);
        serveIos();
        sns_core_tick(gHub);
        PaganiSensorsStatus s = {};
        sns_core_status(gHub, &s);
        const int32_t v[] = {s.stage, s.error, (int32_t)s.found, (int32_t)s.described, (int32_t)s.requests, (int32_t)s.responses, (int32_t)s.refused, (int32_t)s.reports,
                             (int32_t)s.malformed};
        for (unsigned i = 0; i < 9; ++i) native_sensor_stats[1 + i] = v[i];
        const uint32_t idle = sns_core_idle_ms(gHub);
        sleepFor(gHubEvent, idle < 2000 ? idle : 2000);   // the router's service list has no callback of its own
    }
}
bool startHub() {
    static const SnsOps ops = {nullptr, nowMs, hubSend, trace, hubSample, hubFound, hubOrientation, hubCompass};
    static const char *const types[] = {"accel", "gyro", "mag", "ambient_light", "proximity"};
    static SnsConfig config;
    config.mode = gMode & 120 ? 3 : 2;
    config.als_permille = 1000;
    config.list = (gMode & 4) != 0;
    config.log = 1;
    for (unsigned i = 0; i < 3; ++i) sfx_axes_identity(&config.axes[i]);
    for (unsigned i = 0; i < sizeof types / sizeof *types; ++i) strlcpy(config.type[i], types[i], sizeof config.type[i]);
    if (gMode & 128) strlcpy(config.type[PaganiSensorLight], "ambient_light_back", sizeof config.type[0]);
    if (gMode & 64) {
        config.compass = 1;
        config.compass_mode = SNS_COMPASS_MODE_FUSION;
        strlcpy(config.type[PaganiSensorMagCal], "mag_cal", sizeof config.type[0]);
    }
    gHub = static_cast<SnsCore *>(IOMallocZeroData(sizeof(SnsCore)));
    gRing = static_cast<Message *>(IOMallocZeroData(sizeof(Message) * kSlots));
    gRingLock = IOLockAlloc();
    if (!gHub || !gRing || !gRingLock) return false;
    sns_core_init(gHub, &ops, &config);
    sheng_qrtr_client(SNS_CONNS, hubReceive, hubChanged, nullptr);
    thread_t thread;
    if (kernel_thread_start(hubThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    return true;
}
} // namespace

// Once, right after amethyst_wpss_remote_start: the DSP opens the file channel within its first second and does not ask twice.
extern "C" void amethyst_sensors_start(void) {
    static volatile uint32_t once;
    if (__atomic_exchange_n(&once, 1u, __ATOMIC_ACQ_REL)) return;
    if (!amethyst_chosen_u32("amethyst-sensors", &gMode) || !(gMode &= 255)) return;
    native_sensor_stats[0] = (int32_t)gMode;
    native_sensor_lines = static_cast<char *>(IOMallocZeroData(kLines * kLineBytes));
    if ((gMode & 1) && !startRpc()) native_sensor_stats[11] = -12;
    if (gMode & 112) startHid((gMode & 16 ? 1u << SHR_ORIENT : 0) | (gMode & 32 ? 7u : 0) | (gMode & 64 ? 1u << SHR_FUSED6 | 1u << SHR_FUSED9 : 0));
    if ((gMode & 126) && !startHub()) native_sensor_stats[2] = -12;
}
// The screen went on or off (touch/AmethystPanel.cpp).
extern "C" void amethyst_sensors_screen(void) {if (gHub && gHid) wake(gHubEvent);}
extern "C" void amethyst_sensor_log(const char *line) {trace(nullptr, line);}
extern "C" void amethyst_sensor_demand(unsigned kind, uint32_t interval_us) {
    if (kind >= SHR_KINDS || kind == SHR_ORIENT) return;
    static uint32_t logged;
    char line[60];
    if (__atomic_exchange_n(&gDemand[kind], interval_us, __ATOMIC_ACQ_REL) == interval_us) return;
    if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 40) {
        snprintf(line, sizeof line, "[sens-hid] kind %u every %u us", kind, interval_us);
        trace(nullptr, line);
    }
    if (gHub) wake(gHubEvent);
}
