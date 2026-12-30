// Just enough of the kernel for tests/cell_flow.cpp.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#define weak_import weak
struct IOLock {pthread_mutex_t m;};
inline IOLock *IOLockAlloc() {static IOLock lock = {PTHREAD_MUTEX_INITIALIZER}; return &lock;}
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOSleep(unsigned);
void clock_get_uptime(uint64_t *);
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
struct OSObject {virtual ~OSObject() {}};
struct OSData : OSObject {uint32_t value = 0; unsigned getLength() {return 4;} const void *getBytesNoCopy() {return &value;}};
#define OSDynamicCast(type, x) dynamic_cast<type *>(x)
extern int gIODTPlane;
struct IORegistryEntry {static IORegistryEntry *fromPath(const char *, int); OSObject *getProperty(const char *); void release() {}};
typedef int wait_result_t, kern_return_t;
typedef void *thread_t;
#define KERN_SUCCESS 0
int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *);
inline void thread_deallocate(thread_t) {}
