// SPDX-License-Identifier: BSD-2-Clause-Patent
// The motion sensors as iOS sees them: one HID device each. iOS wants two things of them.
//   orientation (0x20/0x8a)  CoreMotion of this hardware does not work the orientation out itself but expects it from Apple's always-on processor:
//                            events of this service, and the last one on request through that processor's user client ('ashd'). Ours comes from
//                            upstream/SensorsOrient.c. Without it the screen never turns.
//   device motion (0xff0c/5, 4)  attitude, turn rate, movement and heading, also Apple's processor's work: ours is upstream/SensorsCompass.c.
//                            CoreMotion gives an app nothing at all, not even the accelerometer, while the one it asked for is missing.
//   accelerometer, gyroscope, compass (0xff00/3, 9, 10)  samples for apps, at the rate iOS writes into feature report 2.
// Protocol from UniXNU/QcomQshSensors (QcomQshHidService.cpp, FuxiSpuClient.cpp), class set-up as in touch/AmethystButtonsHid.cpp.
// The initializer below runs late, under the kext lock (OSKextRegisterBoardClasses): IOHIDDevice belongs to a kext.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include "SensorHidReports.h"
#include "AmethystSensorHid.h"
extern "C" void proc_selfname(char *buf, int size);

class AmethystSensorHid;
static AmethystSensorHid *volatile gDevices[SHR_KINDS];
static volatile int gState = -1;            // the last orientation, SensorsOrient.h
static volatile uint32_t gStats[SHR_KINDS];  // reports per kind
static volatile uint32_t gCounts[4];         // [0] failed, [1] client opens, [2] client commands, [3] last failure

static uint64_t nowUs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

class AmethystSensorHid : public IOHIDDevice {
    OSDeclareDefaultStructors(AmethystSensorHid)
    IOWorkLoop *loop = nullptr;
    unsigned kind = 0;
    static IOReturn sendAction(OSObject *owner, void *data, void *length, void *, void *) {
        AmethystSensorHid *self = static_cast<AmethystSensorHid *>(owner);
        IOBufferMemoryDescriptor *report = IOBufferMemoryDescriptor::withBytes(data, reinterpret_cast<uintptr_t>(length), kIODirectionNone);
        const IOReturn rc = report ? self->handleReport(report, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(report);
        return rc;
    }
public:
    void select(unsigned k) {kind = k;}
    void send(uint8_t *report, size_t length) {
        const IOReturn rc = loop->runAction(sendAction, this, report, reinterpret_cast<void *>(length));
        __atomic_fetch_add(rc ? &gCounts[0] : &gStats[kind], 1u, __ATOMIC_RELAXED);
        if (rc) gCounts[3] = static_cast<uint32_t>(rc);
    }
    IOWorkLoop *getWorkLoop() const override {return loop;}
    OSString *newTransportString() const override {return OSString::withCString("ADSP");}
    OSString *newProductString() const override {return OSString::withCString(shr_kind(kind)->product);}
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(shr_kind(kind)->descriptor, shr_kind(kind)->length, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override {
        if (type != kIOHIDReportTypeFeature || !report || kind == SHR_ORIENT) return IOHIDDevice::setReport(report, type, options);
        uint8_t bytes[16] = {};
        const IOByteCount all = report->getLength(), n = all < sizeof bytes ? all : sizeof bytes;
        uint32_t us;
        if (report->readBytes(0, bytes, n) != n || !shr_interval(bytes, n, &us)) return kIOReturnBadArgument;
        amethyst_sensor_demand(kind, us);
        return kIOReturnSuccess;
    }
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
    bool start(IOService *provider) override {
        const ShrKind *k = shr_kind(kind);
        loop = IOWorkLoop::workLoop();
        if (!k || !loop) return false;
        setProperty("Built-In", kOSBooleanTrue);
        setProperty("HIDDefaultBehavior", kOSBooleanTrue);
        setProperty("LocationID", 0x51534800ull + kind, 32);
        setProperty("PrimaryUsagePage", static_cast<unsigned long long>(k->page), 32);
        setProperty("PrimaryUsage", static_cast<unsigned long long>(k->usage), 32);
        if (kind == SHR_ORIENT) {
            // The two processes that ask for the orientation; their sandbox profiles name Apple's class only. Approved by the owner of the
            // phone for this service and these two, nothing else.
            setProperty("NativeSandboxGrantProcess", "backboardd,locationd");
            OSDictionary *plugins = OSDictionary::withCapacity(1);
            OSString *path = OSString::withCString("AppleSPU.kext/PlugIns/AppleSPULib.plugin");
            if (plugins && path && plugins->setObject("7ACF5332-1A35-4893-87CB-BA64E1887FAE", path)) setProperty("IOCFPlugInTypes", plugins);
            OSSafeReleaseNULL(path);
            OSSafeReleaseNULL(plugins);
        }
        if (!IOHIDDevice::start(provider)) return false;
        __atomic_store_n(&gDevices[kind], this, __ATOMIC_RELEASE);      // lives until reboot
        return true;
    }
    void free() override {
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(AmethystSensorHid, IOHIDDevice)

static void sendOrientation(int state) {
    uint8_t r[SHR_ORIENT_BYTES];
    AmethystSensorHid *device = __atomic_load_n(&gDevices[SHR_ORIENT], __ATOMIC_ACQUIRE);
    if (device && shr_orient(r, state, nowUs())) device->send(r, sizeof r);
}
static void replayOrientation() {
    const int state = __atomic_load_n(&gState, __ATOMIC_ACQUIRE);
    if (state < 0) return;
    sendOrientation(-1);
    sendOrientation(state);
}

// AppleSPULib's connection: 4 open, 5 close, 6 a command of one byte, answered with the last orientation.
class AmethystOrientClient final : public IOUserClient {
    OSDeclareDefaultStructors(AmethystOrientClient)
public:
    IOReturn clientClose() override {terminate(); return kIOReturnSuccess;}
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!args) return kIOReturnBadArgument;
        const uint32_t room = args->structureOutput ? args->structureOutputSize : 0;
        const uint8_t command = args->structureInput && args->structureInputSize ? *static_cast<const uint8_t *>(args->structureInput) : 0;
        static uint32_t logged;
        if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 24) {
            char name[20] = {}, line[100];
            proc_selfname(name, sizeof name);
            snprintf(line, sizeof line, "orient client %s sel=%u sc=%u in=%u/%x out=%u", name, selector, args->scalarInputCount, args->structureInputSize, command, room);
            amethyst_sensor_log(line);
        }
        if (room) bzero(args->structureOutput, room);
        args->scalarOutputCount = 0;
        args->structureOutputSize = 0;
        if (selector < 4 || selector > 6) return kIOReturnUnsupported;
        if (selector == 6) {
            __atomic_fetch_add(&gCounts[2], 1u, __ATOMIC_RELAXED);
            if (args->structureInputSize == 1 && room >= SHR_REPLY_BYTES
                && shr_reply(static_cast<uint8_t *>(args->structureOutput), command, __atomic_load_n(&gState, __ATOMIC_ACQUIRE), nowUs()))
                args->structureOutputSize = SHR_REPLY_BYTES;
            replayOrientation();
        }
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AmethystOrientClient, IOUserClient)

IOReturn AmethystSensorHid::newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler) {
    if (kind != SHR_ORIENT || type != 0x61736864u) return IOHIDDevice::newUserClient(task, security, type, properties, handler);     // 'ashd'
    if (!handler) return kIOReturnBadArgument;
    AmethystOrientClient *client = OSTypeAlloc(AmethystOrientClient);
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {client->release(); return kIOReturnError;}
    if (!client->start(this)) {client->detach(this); client->release(); return kIOReturnError;}
    __atomic_fetch_add(&gCounts[1], 1u, __ATOMIC_RELAXED);
    *handler = client;
    return kIOReturnSuccess;
}

extern "C" {
IOService *amethyst_sensor_hid_allocate(unsigned kind) {
    if (!shr_kind(kind)) return nullptr;
    AmethystSensorHid *device = new AmethystSensorHid;
    if (device) device->select(kind);
    return device;
}
void amethyst_sensor_hid_orientation(int state) {
    __atomic_store_n(&gState, state, __ATOMIC_RELEASE);
    sendOrientation(state);
}
void amethyst_sensor_hid_motion(unsigned kind, const int32_t q16[3]) {
    if (kind >= SHR_ORIENT) return;
    uint8_t r[SHR_MOTION_BYTES];
    AmethystSensorHid *device = __atomic_load_n(&gDevices[kind], __ATOMIC_ACQUIRE);
    if (!device) return;
    shr_motion(r, q16);
    device->send(r, sizeof r);
}
// report: SHR_COMPASS_BYTES; to: SHR_FUSED6 or SHR_FUSED9
void amethyst_sensor_hid_fused(unsigned kind, const uint8_t *report) {
    uint8_t r[SHR_FUSED9_BYTES];
    AmethystSensorHid *device = kind == SHR_FUSED6 || kind == SHR_FUSED9 ? __atomic_load_n(&gDevices[kind], __ATOMIC_ACQUIRE) : nullptr;
    if (!device) return;
    if (kind == SHR_FUSED6) shr_fused6(r, report); else shr_fused9(r, report);
    device->send(r, kind == SHR_FUSED6 ? SHR_FUSED6_BYTES : SHR_FUSED9_BYTES);
}
void amethyst_sensor_hid_row(char *line, size_t size) {
    snprintf(line, size, "[sens-hid] state=%d rep=%u/%u/%u/%u/%u/%u bad=%u/%x client=%u cmd=%u", gState, gStats[0], gStats[1], gStats[2], gStats[3], gStats[4], gStats[5],
             gCounts[0], gCounts[3], gCounts[1], gCounts[2]);
}
}
