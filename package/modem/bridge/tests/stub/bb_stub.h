// SPDX-License-Identifier: BSD-2-Clause
// Just enough of the kernel for tests/bridge_flow.cpp. The IOKit classes are the shape xnu gives them (IOService/IOUserClient and the
// macros that stamp out the public constructors); the lock and thread calls are the ones AmethystCell's stand-in provides.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#define weak_import weak
typedef void *task_t;
typedef unsigned int UInt32;
typedef unsigned int UInt64;
typedef int SInt32;
typedef int IOReturn;
typedef int OSReturn;
typedef uint64_t io_user_reference_t;
typedef uint64_t mach_vm_address_t;
typedef uint64_t mach_port_t;
typedef void *thread_t;
typedef int wait_result_t, kern_return_t;
struct OSObject {
    virtual ~OSObject() {}
    virtual void release() { delete this; }
};
struct OSData : OSObject {
    uint32_t value = 0;
    unsigned getLength() const { return 4; }
    const void *getBytesNoCopy() const { return &value; }
};
struct OSString : OSObject {
    const char *s = "";
    bool isEqualTo(const char *o) const { return !strcmp(s, o); }
};
struct OSDictionary : OSObject {
    OSObject *table = nullptr;
    OSObject *getObject(const char *) const { return table; }
};
#define OSDynamicCast(type, x) dynamic_cast<type *>(x)

struct IOLock { pthread_mutex_t m; };
inline IOLock *IOLockAlloc() { static IOLock lock = {PTHREAD_MUTEX_INITIALIZER}; return &lock; }
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *, void *, bool);
int IOLockSleepDeadline(IOLock *, void *, uint64_t, int);
void IOSleep(unsigned);
void clock_get_uptime(uint64_t *);
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
void clock_interval_to_deadline(uint32_t, uint32_t, uint64_t *);
void *IOMallocData(size_t);
void IOFreeData(void *, size_t);
void *IOMallocZeroData(size_t);
extern int gIODTPlane;
struct IORegistryEntry {
    static IORegistryEntry *fromPath(const char *, int);
    virtual OSObject *getProperty(const char *) { return nullptr; }
    void release() {}
};

#define kIOReturnSuccess 0
#define kIOReturnError (int)0xe00002bc
#define kIOReturnNoMemory (int)0xe00002bd
#define kIOReturnNoResources (int)0xe00002be
#define kIOReturnBadArgument (int)0xe00002c2
#define kIOReturnVMError (int)0xe00002c3
#define kIOReturnAborted (int)0xe00002c4
#define kIOReturnExclusiveAccess (int)0xe00002c5
#define kIOReturnUnsupported (int)0xe00002c7
#define kIOReturnTimeout (int)0xe00002d8
#define kIOReturnOverrun (int)0xe00002e3
#define kIODirectionOut 0
#define kIODirectionIn 1
#define THREAD_AWAKENED 2
#define THREAD_TIMED_OUT 3
#define THREAD_INTERRUPTIBLE 1
#define kSecondScale 1000000000u
#define kOSAsyncRef64Count 8u
#define kOSAsyncRef64MaxCount kOSAsyncRef64Count
typedef io_user_reference_t OSAsyncReference64[kOSAsyncRef64Count];
#define MACH_PORT_NULL 0
#define KERN_SUCCESS 0

#define OSDeclareDefaultStructors(type) public: type() {} virtual ~type() {}
#define OSDefineMetaClassAndStructors(type, super)
#define OSTypeAlloc(type) ((type *)(new type))
template <class T> void OSSafeReleaseNULL(T *&o)
{
    if (o) o->release();
    o = nullptr;
}

class IOMemoryDescriptor;
class IOExternalMethodDispatch;
class IOUserClient;
struct IOExternalMethodArguments {
    const uint64_t *scalarInput;
    uint32_t scalarInputCount;
    uint64_t *scalarOutput;
    uint32_t scalarOutputCount;
    const void *structureInput;
    uint32_t structureInputSize;
    IOMemoryDescriptor *structureInputDescriptor;
    void *structureOutput;
    uint32_t structureOutputSize;
    IOMemoryDescriptor *structureOutputDescriptor;
    uint32_t structureOutputDescriptorSize;
    mach_port_t asyncWakePort;
    OSAsyncReference64 *asyncReference64;
    io_user_reference_t *asyncReference;
    uint32_t asyncReferenceCount;
};
class IOMemoryDescriptor : public OSObject {
public:
    static IOMemoryDescriptor *withAddressRange(mach_vm_address_t, uint32_t, uint32_t, task_t);
    uint32_t len = 0;
    uint8_t *buf = nullptr;
    uint32_t getLength() const { return len; }
    IOReturn prepare(uint32_t = 0) { return kIOReturnSuccess; }
    IOReturn complete(uint32_t = 0) { return kIOReturnSuccess; }
    uint32_t readBytes(uint32_t, void *, uint32_t);
    uint32_t writeBytes(uint32_t, const void *, uint32_t);
};
class IOService : public OSObject {
public:
    static IOService *getResourceService();
    /* Out of line so tests/bridge_flow.cpp sees every call: it records the published services and their protocol (setProperty). */
    bool init();
    bool attach(IOService *);
    void detach(IOService *);
    bool start(IOService *);
    void registerService();
    bool setProperty(const char *, const char *);
    bool setProperty(const char *, OSObject *);
    virtual bool matchPropertyTable(OSDictionary *, SInt32 *);
    virtual bool matchPropertyTable(OSDictionary *);
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **);
    virtual IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **);
    void terminate();
};
class IOUserClient : public IOService {
public:
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    virtual IOReturn clientClose() { return kIOReturnSuccess; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *);
    static IOReturn sendAsyncResult64(OSAsyncReference64, IOReturn, io_user_reference_t *, UInt32);
};
struct kmod_info_t { const char *name; };
struct thread_call;
typedef struct thread_call *thread_call_t;
typedef void *thread_call_param_t;
typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
thread_call_t thread_call_allocate(thread_call_func_t, void *);
bool thread_call_enter(thread_call_t);
int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
inline void thread_deallocate(thread_t) {}
