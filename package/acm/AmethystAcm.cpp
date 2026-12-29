// SPDX-License-Identifier: BSD-2-Clause-Patent
// The IOKit side of the credential manager stand-in, after TongHuaQWQ/MinimalAppleACM 4869843. LocalAuthentication finds the service by its
// class name, so the classes carry Apple's names; the original kernel extension is not part of this kernel. AcmStart.cpp starts it.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include "AmethystAcm.h"

class AppleCredentialManagerUserClient final : public IOUserClient {
    OSDeclareDefaultStructors(AppleCredentialManagerUserClient)
public:
    IOReturn clientClose() override {terminate(); return kIOReturnSuccess;}
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!args) return kIOReturnBadArgument;
        switch (selector) {
        case 0: return command(args);
        case 1: case 2:                     // double clicks of the side button, logging level: none
            if (args->scalarOutputCount < 1 || !args->scalarOutput) return kIOReturnBadArgument;
            args->scalarOutput[0] = 0;
            args->scalarOutputCount = 1;
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    }
private:
    // Requests and answers over 4 KB come as memory descriptors. The result goes back unchanged: ACMLib reads it as its own error code.
    IOReturn command(IOExternalMethodArguments *args) {
        const void *in = args->structureInput;
        size_t inSize = args->structureInputSize, room = args->structureOutputSize, outSize;
        void *copy = nullptr, *answer = nullptr, *out = args->structureOutput;
        IOMemoryDescriptor *from = args->structureInputDescriptor, *to = args->structureOutputDescriptor;
        IOReturn rc = kIOReturnBadArgument;
        if (from) {
            inSize = from->getLength();
            if (!inSize || inSize > ACM_MAX_COMMAND) return kIOReturnBadArgument;
            if (!(copy = IOMallocData(inSize))) return kIOReturnNoMemory;
            in = copy;
            if (from->prepare(kIODirectionOut) == kIOReturnSuccess) {
                const bool whole = from->readBytes(0, copy, inSize) == inSize;
                from->complete(kIODirectionOut);
                if (!whole) goto done;
            } else goto done;
        }
        if (to) {
            room = to->getLength() < ACM_MAX_COMMAND ? (size_t)to->getLength() : (size_t)ACM_MAX_COMMAND;
            if (room && !(answer = IOMallocZeroData(room))) {rc = kIOReturnNoMemory; goto done;}
            out = answer;
        }
        outSize = out ? room : 0;
        rc = amethyst_acm_command(in, inSize, out, &outSize);
        if (to) {
            if (!rc && outSize) {
                if (to->prepare(kIODirectionIn) == kIOReturnSuccess) {
                    if (to->writeBytes(0, answer, outSize) != outSize) rc = kIOReturnVMError;
                    to->complete(kIODirectionIn);
                } else rc = kIOReturnVMError;
            }
            args->structureOutputDescriptorSize = rc ? 0 : (uint32_t)outSize;
        } else args->structureOutputSize = rc ? 0 : (uint32_t)outSize;
        args->scalarOutputCount = 0;
    done:
        if (copy) {memset_s(copy, inSize, 0, inSize); IOFreeData(copy, inSize);}
        if (answer) {memset_s(answer, room, 0, room); IOFreeData(answer, room);}
        return rc;
    }
};
OSDefineMetaClassAndStructors(AppleCredentialManagerUserClient, IOUserClient)

class AppleCredentialManager final : public IOService {
    OSDeclareDefaultStructors(AppleCredentialManager)
    IOReturn open(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) {
        if (!out) return kIOReturnBadArgument;
        *out = nullptr;
        AppleCredentialManagerUserClient *client = new AppleCredentialManagerUserClient;
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {client->release(); return kIOReturnError;}
        if (!client->start(this)) {client->detach(this); client->release(); return kIOReturnError;}
        *out = client;
        return kIOReturnSuccess;
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setName("AppleCredentialManager");
        registerService();
        return true;
    }
    IOReturn newUserClient(task_t t, void *s, UInt32 type, OSDictionary *p, IOUserClient **out) override {return open(t, s, type, p, out);}
    IOReturn newUserClient(task_t t, void *s, UInt32 type, IOUserClient **out) override {return open(t, s, type, nullptr, out);}
};
OSDefineMetaClassAndStructors(AppleCredentialManager, IOService)
extern "C" IOService *amethyst_acm_allocate(void) {return new AppleCredentialManager;}
