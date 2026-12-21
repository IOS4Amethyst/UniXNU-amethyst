// SPDX-License-Identifier: BSD-2-Clause-Patent
// Jump thunks into stock prelinked com.apple.iokit.IOAudio2Family (iOS 27.0.1 24A446).
// Each target is vm_kernel_slide + unslid kernelcache VM address.
.macro IOA2_THUNK name, lo0, lo16, lo32, lo48
.p2align 2
.globl \name
\name:
    bti c
    adrp x16, _vm_kernel_slide@PAGE
    ldr x16, [x16, _vm_kernel_slide@PAGEOFF]
    movz x17, #\lo0
    movk x17, #\lo16, lsl #16
    movk x17, #\lo32, lsl #32
    movk x17, #\lo48, lsl #48
    add x16, x16, x17
    br x16
.endm

.text
// Constructor / Destructor
// IOAudio2Device::IOAudio2Device(const OSMetaClass *) @ 0xfffffff009f85bf0
IOA2_THUNK __ZN14IOAudio2DeviceC2EPK11OSMetaClass, 0x5bf0, 0x09f8, 0xfff0, 0xffff
// IOAudio2Device::~IOAudio2Device() (D2) @ 0xfffffff009f85c60
IOA2_THUNK __ZN14IOAudio2DeviceD2Ev, 0x5c60, 0x09f8, 0xfff0, 0xffff

// IOService overrides implemented by IOAudio2Device
// free() @ 0xfffffff009f85eb4
IOA2_THUNK __ZN14IOAudio2Device4freeEv, 0x5eb4, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_free, 0x5eb4, 0x09f8, 0xfff0, 0xffff
// init(OSDictionary *) @ 0xfffffff009f85e64
IOA2_THUNK __ZN14IOAudio2Device4initEP12OSDictionary, 0x5e64, 0x09f8, 0xfff0, 0xffff
// setProperties(OSObject *) @ 0xfffffff009f862d0
IOA2_THUNK __ZN14IOAudio2Device13setPropertiesEP8OSObject, 0x62d0, 0x09f8, 0xfff0, 0xffff
// configureReport @ 0xfffffff009f87204
IOA2_THUNK __ZN14IOAudio2Device15configureReportEP19IOReportChannelListjPvS2_, 0x7204, 0x09f8, 0xfff0, 0xffff
// updateReport @ 0xfffffff009f870bc
IOA2_THUNK __ZN14IOAudio2Device12updateReportEP19IOReportChannelListjPvS2_, 0x70bc, 0x09f8, 0xfff0, 0xffff
// start(IOService *) @ 0xfffffff009f85f9c
IOA2_THUNK __ZN14IOAudio2Device5startEP9IOService, 0x5f9c, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_start, 0x5f9c, 0x09f8, 0xfff0, 0xffff
// stop(IOService *) @ 0xfffffff009f86254
IOA2_THUNK __ZN14IOAudio2Device4stopEP9IOService, 0x6254, 0x09f8, 0xfff0, 0xffff
// newUserClient @ 0xfffffff009f8676c
IOA2_THUNK __ZN14IOAudio2Device13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient, 0x676c, 0x09f8, 0xfff0, 0xffff

// IOAudio2Device virtual methods (vt+0x540 .. vt+0x620)
// 0x540 isIOEngineRunning() const @ 0xfffffff009f863bc
IOA2_THUNK __ZNK14IOAudio2Device17isIOEngineRunningEv, 0x63bc, 0x09f8, 0xfff0, 0xffff
// 0x548 startIOEngine() @ 0xfffffff009f863cc
IOA2_THUNK __ZN14IOAudio2Device13startIOEngineEv, 0x63cc, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_startIOEngine, 0x63cc, 0x09f8, 0xfff0, 0xffff
// 0x550 stopIOEngine() @ 0xfffffff009f864fc
IOA2_THUNK __ZN14IOAudio2Device12stopIOEngineEv, 0x64fc, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_stopIOEngine, 0x64fc, 0x09f8, 0xfff0, 0xffff
// 0x558 startIOEngineWithFlags(uint32_t, uint64_t *) @ 0xfffffff009f86628
IOA2_THUNK __ZN14IOAudio2Device22startIOEngineWithFlagsEjPy, 0x6628, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_startIOEngineWithFlags, 0x6628, 0x09f8, 0xfff0, 0xffff
// 0x560 stopIOEngineWithFlags(uint32_t, uint64_t *) @ 0xfffffff009f8668c
IOA2_THUNK __ZN14IOAudio2Device21stopIOEngineWithFlagsEjPy, 0x668c, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_stopIOEngineWithFlags, 0x668c, 0x09f8, 0xfff0, 0xffff
// 0x568 @ 0xfffffff009f866f0
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot568Eyyyyyy, 0x66f0, 0x09f8, 0xfff0, 0xffff
// 0x570 getIOEngineStatus() const @ 0xfffffff009f8672c
IOA2_THUNK __ZNK14IOAudio2Device17getIOEngineStatusEv, 0x672c, 0x09f8, 0xfff0, 0xffff
IOA2_THUNK _native_ioa2_super_getIOEngineStatus, 0x672c, 0x09f8, 0xfff0, 0xffff
// 0x578 @ 0xfffffff009f866fc
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot578Ejjj, 0x66fc, 0x09f8, 0xfff0, 0xffff
// 0x580 @ 0xfffffff009f8670c
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot580Ejj, 0x670c, 0x09f8, 0xfff0, 0xffff
// 0x588 @ 0xfffffff009f8671c
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot588Eyyyyyy, 0x671c, 0x09f8, 0xfff0, 0xffff
// 0x590 @ 0xfffffff009f86a20
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot590EP24IOAudio2DeviceUserClient, 0x6a20, 0x09f8, 0xfff0, 0xffff
// 0x598 registerNotificationPort(ipc_port *, uint32_t, uint32_t) @ 0xfffffff009f86ad8
IOA2_THUNK __ZN14IOAudio2Device24registerNotificationPortEP8ipc_portjj, 0x6ad8, 0x09f8, 0xfff0, 0xffff
// 0x5a0 sendSingleNotification @ 0xfffffff009f86b08
IOA2_THUNK __ZN14IOAudio2Device22sendSingleNotificationEjjjjyy, 0x6b08, 0x09f8, 0xfff0, 0xffff
// 0x5a8 sendMultiNotification @ 0xfffffff009f86b74
IOA2_THUNK __ZN14IOAudio2Device21sendMultiNotificationEjPK20IOAudio2Notification, 0x6b74, 0x09f8, 0xfff0, 0xffff
// 0x5b0 clientMemoryForType @ 0xfffffff009f86c6c
IOA2_THUNK __ZN14IOAudio2Device19clientMemoryForTypeEjPjPP18IOMemoryDescriptor, 0x6c6c, 0x09f8, 0xfff0, 0xffff
// 0x5b8 setControlValue @ 0xfffffff009f86df0
IOA2_THUNK __ZN14IOAudio2Device15setControlValueEjjPj, 0x6df0, 0x09f8, 0xfff0, 0xffff
// 0x5c0 setMultiControlValue @ 0xfffffff009f86e08
IOA2_THUNK __ZN14IOAudio2Device20setMultiControlValueEPjS0_yPy, 0x6e08, 0x09f8, 0xfff0, 0xffff
// 0x5c8 moveBlockControlData @ 0xfffffff009f86e18
IOA2_THUNK __ZN14IOAudio2Device20moveBlockControlDataEjjj, 0x6e18, 0x09f8, 0xfff0, 0xffff
// 0x5d0 requestConfigChange @ 0xfffffff009f86e28
IOA2_THUNK __ZN14IOAudio2Device19requestConfigChangeEjjyy, 0x6e28, 0x09f8, 0xfff0, 0xffff
// 0x5d8 handleConfigChange @ 0xfffffff009f86f4c
IOA2_THUNK __ZN14IOAudio2Device18handleConfigChangeEP20IOAudio2Notificationy, 0x6f4c, 0x09f8, 0xfff0, 0xffff
// 0x5e0 @ 0xfffffff009f87038
IOA2_THUNK __ZN14IOAudio2Device12_ioa2Slot5e0EPvy, 0x7038, 0x09f8, 0xfff0, 0xffff
// 0x5e8 requestStreamFormatChange @ 0xfffffff009f87048
IOA2_THUNK __ZN14IOAudio2Device25requestStreamFormatChangeEjP14IOAudio2Formaty, 0x7048, 0x09f8, 0xfff0, 0xffff
// 0x5f0 setStreamActive @ 0xfffffff009f87058
IOA2_THUNK __ZN14IOAudio2Device15setStreamActiveEjj, 0x7058, 0x09f8, 0xfff0, 0xffff
// 0x5f8 exchangeData @ 0xfffffff009f87064
IOA2_THUNK __ZN14IOAudio2Device12exchangeDataEjjj, 0x7064, 0x09f8, 0xfff0, 0xffff
// 0x600 setClientDescription @ 0xfffffff009f87074
IOA2_THUNK __ZN14IOAudio2Device20setClientDescriptionEyx, 0x7074, 0x09f8, 0xfff0, 0xffff
// 0x608 getIOBufferForStream @ 0xfffffff009f87080
IOA2_THUNK __ZN14IOAudio2Device20getIOBufferForStreamEjPjPP18IOMemoryDescriptor, 0x7080, 0x09f8, 0xfff0, 0xffff
// 0x610 getDataExchangeBlock @ 0xfffffff009f87090
IOA2_THUNK __ZN14IOAudio2Device20getDataExchangeBlockEjPjPP18IOMemoryDescriptor, 0x7090, 0x09f8, 0xfff0, 0xffff
// 0x618 getBlockControlBuffer @ 0xfffffff009f870a0
IOA2_THUNK __ZN14IOAudio2Device21getBlockControlBufferEjPjPP18IOMemoryDescriptor, 0x70a0, 0x09f8, 0xfff0, 0xffff
// 0x620 performConfigChange @ 0xfffffff009f870b0
IOA2_THUNK __ZN14IOAudio2Device19performConfigChangeEP20IOAudio2Notification, 0x70b0, 0x09f8, 0xfff0, 0xffff
