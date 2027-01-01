#!/usr/bin/env python3
"""Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iOS 27 (24A446) iPhone17,2 fileset.

ishtar copy of UniXNU-sheng feat/ipados27-gpu-parity 5423d6b scripts/build-gop-legacy-display-27.py: display only (the keystore probe,
sheng HID, touch and board drivers are left out), the board kit from UNIXNU_BOARD_KIT, and the IOMobileGraphicsFamily code range of
the iPhone17,2 kernelcache. The ABI record next to it is abi/legacy-display-24A446-d94ap.json (kc-port.py, 0 failures).

Amethyst adaptation of markakash/UniXNU-ishtar 69e997f: RELEASE recipes, exact D94 input gate, and current prelink adapters.
The adjacent fixture is copied unchanged from that revision.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-24A446.json. The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import hashlib
import shutil
import json
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, CONFIG_LEVEL, IOS_VERSION, OBJECT_TREE, TRIPLE
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27':
    raise SystemExit('This Legacy display builder only supports arm64e iOS 27 (24A446).')
import os
KIT = os.environ.get('UNIXNU_BOARD_KIT', '').strip() or 'amethyst'
if KIT in ('.', '..') or any(c not in 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-' for c in KIT):
    raise SystemExit('UNIXNU_BOARD_KIT must be a kit name, not a path.')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name('legacy-display-24A446.json')
abi = json.loads(ABI_PATH.read_text())
slide = int(abi['collection_slide'], 16)
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R = abi['display'], abi['request']


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


kernelcache = os.environ.get('UNIXNU_KERNELCACHE', '').strip()
require(kernelcache and Path(kernelcache).is_file(), 'UNIXNU_KERNELCACHE must name the decompressed D94 kernelcache.')
expected_sha = 'fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95'
require(abi['kernelcache_sha256'] == expected_sha and sha(kernelcache) == expected_sha,
        'Legacy display requires the exact reviewed D94 24A446 kernelcache SHA-256: ' + expected_sha)
require(len(slots) == 379 and slide == 0, 'Reviewed D94 ABI requires 379 slots and zero collection slide.')
OUT.mkdir(parents=True, exist_ok=True)


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'getColorRemapMode': 'IOReturn getColorRemapMode(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()'}
by_slot = {slot: name for name, slot in abi['methods'].items()}
pure = {i for i, (t, _) in enumerate(slots) if t == slots[214][0]}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(168, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
# IOMobileGraphicsFamily __TEXT_EXEC of the iPhone17,2 kernelcache (sheng: its iPad17,3 range 0xfffffe000a27c000-0xfffffe000a29a000).
family = range(0xfffffff00a1778f0, 0xfffffff00a19ab20)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < 168 and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        # Current XnuPrelink relocates this owned branch after placement; never compensate the retained VA.
        addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / OBJECT_TREE / 'iokit' / CONFIG_LEVEL / 'IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'kits' / KIT / 'LegacyDisplayProbe.cpp'


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
// CPU/GOP-only ceiling: optional GPU telemetry/fences and foreign direct-DPU
// mapping are unavailable. Real strong backend definitions override these.
extern "C" __attribute__((weak)) int native_gpu_trace_enabled(void) {return 0;}
extern "C" __attribute__((weak)) void native_gpu_trace_record(uint32_t,uint32_t,const uint64_t *,uint32_t) {}
extern "C" __attribute__((weak)) bool native_adreno_fences(uint32_t *submitted,uint32_t *retired) {
    if(submitted) *submitted=0;
    if(retired) *retired=0;
    return false;
}
extern "C" __attribute__((weak)) bool native_adreno_fences_detail(uint32_t *submitted,uint32_t *retired,uint32_t *detail) {
    if(submitted) *submitted=0;
    if(retired) *retired=0;
    if(detail) *detail=0;
    return false;
}
extern "C" __attribute__((weak)) uint32_t native_ufs_dpu_map(unsigned,const uint64_t *,unsigned) {return 0;}
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    // 256 bytes: the GPU's linear-texture pitch. Anything finer (4992 for 1220 pixels) made the scanout copy fall back to one blit per row.
    const uint64_t stride=(uint64_t(width)*4+255)&~uint64_t(255);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    // Not the screen's own format ('BGRA'): CoreAnimation takes a default surface of that format into its screen buffers. 'RGBA' is as black and
    // is never adopted. (This was once meant to cure the frozen rotated screen; the cause was the driver refusing turned screen buffers.)
    const uint32_t format=0x52474241;
    const uint64_t values[]={width,height,stride,4,format,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==format &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState) and its probe, as in UniXNU-sheng's iPadOS 27 recipe. D94 hardware (b15/b15h)
# stalls after the first frame with no AppleKeyStore service; with sheng-aks=1 offline-key-events=1 the owned service answers
# libaks/MobileKeyBag (no keybag, no passcode, unlocked). ishtar left these out for __DATA_CONST room; the strict prelink checks it.
keystore_source = ROOT / 'kits' / KIT / 'KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o', ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))   # NativeKeyStoreKeybagFile.h
# The EPSS CPU frequency governor (sheng-cpufreq=4), our iPadOS 17 CpuFreqProbe.cpp; its idle helper is an XNU patch.
compile_cpp(ROOT / 'kits' / KIT / 'CpuFreqProbe.cpp', OUT / 'CpuFreqProbe.o')
# The temperature sensors, read only, and the limits the CPU and GPU governors obey (thermal=0 turns both off).
compile_cpp(ROOT / 'kits' / KIT / 'AmethystThermal.cpp', OUT / 'AmethystThermal.o')
# The time at boot (clock-base=, clock-offset=); IOPlatformExpert.cpp calls it (patches/xnu/native-boot-clock.patch).
compile_cpp(ROOT / 'kits' / KIT / 'AmethystClock.cpp', OUT / 'AmethystClock.o')
# The camera LED (nothing runs without /chosen amethyst-torch).
compile_cpp(ROOT / 'kits' / KIT / 'AmethystTorch.cpp', OUT / 'AmethystTorch.o')
# Switches in /chosen for the drivers above and the GPU governor.
compile_cpp(ROOT / 'kits' / KIT / 'AmethystChosen.cpp', OUT / 'AmethystChosen.o')

# Touch and buttons: the iPadOS 17 amethyst drivers (Goodix Berlin over GENI SPI, PMIC keys) delivering through UniXNU-sheng's
# NativeHidInput, compiled against the public IOHIDFamily headers (source API, so every IOHIDDevice virtual keeps its real name and
# discriminator) and bound to the ORIGINAL IOHIDDevice of this fileset (scripts/hid-device-24A446-d94ap.json, gen-hid27-abi-d94.py),
# as sheng's iPadOS 27 recipe does. Started each log round by AmethystTouchSnapshot.cpp; every stage is gated by its boot argument.
def compile_c(src, dst, extra=(), recipe=('osfmk', 'startup.o.json')):
    rc_ = json.loads((ROOT / OBJECT_TREE / recipe[0] / CONFIG_LEVEL / recipe[1]).read_text().strip().rstrip(','))
    cmd, args, i = [], rc_['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc_['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=rc_['directory'])
TOUCH = ROOT / 'kits' / KIT / 'touch'
GENI = TOUCH   # core drivers/QcomGeniSpi GeniSpi.c/.h, vendored (the component is not selected for this board)
require((GENI / 'GeniSpi.c').is_file(), 'GeniSpi.c in the board touch kit')
HIDSRC = ROOT / 'build/d94-hid/IOHIDFamily'
if not (HIDSRC / 'IOHIDFamily/IOHIDDevice.h').is_file():
    HIDSRC.parent.mkdir(parents=True, exist_ok=True)
    run(['git', 'clone', '--depth', '1', '--branch', 'IOHIDFamily-2238.120.5',
         'https://github.com/apple-oss-distributions/IOHIDFamily.git', str(HIDSRC)])
hid_include = ROOT / 'build/d94-hid/include'
for source_dir, relative in ((HIDSRC / 'IOHIDFamily', 'IOKit/hid'), (HIDSRC / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
    (hid_include / relative).mkdir(parents=True, exist_ok=True)
    for h in sorted(source_dir.glob('*.h')):
        shutil.copyfile(h, hid_include / relative / h.name)
# Core prepare-storage-headers.py / build-sheng-source-drivers.py: the macOS SDK supplies <TargetConditionals.h> and, after XNU's
# own headers, the Kernel.framework headers the IOHIDFamily sources need (IOKit/graphics/IOGraphicsTypes.h is macOS-only).
hid_sdk = Path(subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
shutil.copyfile(hid_sdk / 'usr/include/TargetConditionals.h', hid_include / 'TargetConditionals.h')
sdk_kernel = hid_sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
require((sdk_kernel / 'IOKit/graphics/IOGraphicsTypes.h').is_file(), 'macOS Kernel.framework IOGraphicsTypes.h')
hid_flags = ('-I', str(hid_include), '-idirafter', str(sdk_kernel), '-DNATIVE_HID_SOURCE_API=1', '-mgeneral-regs-only')
hid_obj = OUT / 'NativeHidInput.o'
compile_cpp(TOUCH / 'NativeHidInput.cpp', hid_obj, hid_flags)   # UniXNU/ShengHidInput d1ffc9d (In Range fix), unchanged
hid_abi = json.loads(Path(__file__).resolve().with_name('hid-device-24A446-d94ap.json').read_text())
require(hid_abi['kernelcache_sha256'] == abi['kernelcache_sha256'] if 'kernelcache_sha256' in abi else True, 'HID ABI for this kernelcache')
hid_slots = [(int(t_, 16), int(d_, 16)) for t_, d_ in hid_abi['slots']]
hid_pure = {i for i, (t_, _) in enumerate(hid_slots) if t_ == slots[214][0]}
require(hid_pure == {180}, 'IOHIDDevice abstract slot 180 only')


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p_ for c_, p_, _ in commands if c_ == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rcount = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rcount):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# The motion sensors' HID devices (package/sensors/AmethystSensorHid.cpp): the same class, the same checks.
SENSOR_KIT = ROOT / 'kits' / KIT / 'sensors'
sensor_hid_obj = OUT / 'AmethystSensorHid.o'
compile_cpp(SENSOR_KIT / 'AmethystSensorHid.cpp', sensor_hid_obj, hid_flags)
hid_objects = [(raw_, object_symbols(raw_)) for raw_ in (hid_obj.read_bytes(), sensor_hid_obj.read_bytes())]
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d_) in enumerate(hid_slots):
    by_diversity.setdefault(d_, []).append(i)
# (class name, its object): the IOHIDDevice subclasses; the orientation client is an IOUserClient of this kernel and has none of these slots.
hid_vtables = [(n, raw_, found_) for raw_, found_ in hid_objects for n, _, k in found_
               if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n and n != '__ZTV20AmethystOrientClient']
require(sorted(n for n, _, _ in hid_vtables) == ['__ZTV14NativeHidInput', '__ZTV17AmethystSensorHid'], f'HID classes: {[n for n, _, _ in hid_vtables]}')
slot_of = {}
for vt_name, hid_raw, hid_found in hid_vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
for name in sorted({n for _, found_ in hid_objects for n, _, k in found_ if k == 1 and ('11IOHIDDevice' in n)} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: not an abstract original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name, hid_raw, hid_found in hid_vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
        if '11IOHIDDevice' in name:
            require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     hid_obj, hid_late])
sensor_hid_late = OUT / 'AmethystSensorHid.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystSensorHid.cpp',
     sensor_hid_obj, sensor_hid_late])
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {[n for n, _, _ in hid_vtables]} match the original diversities')
touch_flags = ('-I', str(TOUCH), '-I', str(GENI))
# iPadOS 17 compile-touch.py: keep the recipe's own -Wno- suppressions (XNU/IOKit header warnings), our sources stay -Werror.
touch_cpp_kept = tuple(a for a in r['arguments'] if a.startswith('-Wno-'))
touch_c_kept = tuple(a for a in json.loads((ROOT / OBJECT_TREE / 'osfmk' / CONFIG_LEVEL / 'startup.o.json').read_text().strip().rstrip(','))['arguments']
                     if a.startswith('-Wno-'))
touch_objects = []
for name in ('AmethystTouchSnapshot.cpp', 'AmethystTouchDma.cpp', 'AmethystTouchLoopbackStage.cpp', 'AmethystTouchGoodixStage.cpp',
             'AmethystTouchEvents.cpp', 'AmethystButtonsHid.cpp', 'AmethystButtons.cpp', 'AmethystPanel.cpp', 'AmethystBacklight.cpp', 'AmethystWifiProbe.cpp'):
    compile_cpp(TOUCH / name, OUT / (Path(name).stem + '.o'), touch_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
    touch_objects.append(OUT / (Path(name).stem + '.o'))
for src in (TOUCH / 'AmethystTouchLoopback.c', TOUCH / 'GoodixBerlinGeni.c', TOUCH / 'QcomRpmh.c', TOUCH / 'QcomQrtr.c', GENI / 'GeniSpi.c'):
    compile_c(src, OUT / (src.stem + '.o'), touch_flags + touch_c_kept)
    touch_objects.append(OUT / (src.stem + '.o'))
# Wi-Fi: filipnavara/UniXNU-asteroids' iOS 27 stack for the same SoC (1913e0d): the WPSS start (WpssProbe.cpp) on amethyst's WPSS thread
# (AmethystWpssRemote.cpp, in place of asteroids' audio DSP thread), the firmware from the GPU add-on (AmethystWifiAddonFiles.cpp, in place of
# the modem partition reader), the board's worker for drivers/Ath11kWifi (AsteroidsWifi.cpp, wifi=5), en0 and Apple80211 (WifiNet.cpp), and
# the module itself (Linux ath11k, mac80211 and cfg80211 at their locked commits, scripts/build-ath11k-wifi.py). ATH11K_WIFI_DIR names
# another checkout of the module.
WIFI_KIT = ROOT / 'kits' / KIT / 'wifi'
WIFI = Path(os.environ.get('ATH11K_WIFI_DIR') or (ROOT / 'kits' / KIT).resolve().parent / 'drivers/Ath11kWifi')
require((WIFI / 'include/nw_abi.h').is_file(), f'{WIFI}: the Ath11kWifi module is missing')
wifi_flags = ('-I', str(WIFI_KIT), '-I', str(TOUCH), '-I', str(ROOT / 'kits' / KIT))
for name, extra in (('WpssProbe.cpp', ()), ('AmethystWpssRemote.cpp', ()), ('AmethystWifiAddonFiles.cpp', ()),
                    ('AsteroidsWifi.cpp', ('-I', str(WIFI / 'include')))):
    compile_cpp(WIFI_KIT / name, OUT / (Path(name).stem + '.o'), wifi_flags + extra + touch_cpp_kept)
    touch_objects.append(OUT / (Path(name).stem + '.o'))
# WifiNet's classes (IO80211Interface, IONetworkStack, ...) register under the kext lock (AsteroidsWifi.cpp OSKextRegisterBoardClasses).
compile_cpp(WIFI_KIT / 'WifiNet.cpp', OUT / 'WifiNet.o', wifi_flags + ('-I', str(WIFI / 'include')) + touch_cpp_kept)
llvm_wifi = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
run([llvm_wifi / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_WifiNet.cpp',
     OUT / 'WifiNet.o', OUT / 'WifiNet.late.o'])
touch_objects.append(OUT / 'WifiNet.late.o')
# The audio DSP's battery manager (adsp=2; asteroids 1913e0d): the router's service locator (ShengQrtr.c), the PMIC GLINK client
# (ShengBattmgr.c), the probe (BatteryProbe.cpp) and the IOPMPowerSource (ShengBattery.cpp, registered under the kext lock by the probe).
compile_cpp(WIFI_KIT / 'BatteryProbe.cpp', OUT / 'BatteryProbe.o', wifi_flags + touch_cpp_kept)
touch_objects.append(OUT / 'BatteryProbe.o')
compile_cpp(WIFI_KIT / 'ShengBattery.cpp', OUT / 'ShengBattery.o', wifi_flags + touch_cpp_kept)
run([llvm_wifi / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengBattery.cpp',
     OUT / 'ShengBattery.o', OUT / 'ShengBattery.late.o'])
touch_objects.append(OUT / 'ShengBattery.late.o')
for stem in ('QcomGlink', 'QcomMdt', 'QcomQmp', 'QcomSmem', 'QcomSmp2p', 'ActivityRecorder', 'ShengQrtr', 'ShengBattmgr'):
    compile_c(WIFI_KIT / (stem + '.c'), OUT / (stem + '.o'), wifi_flags + touch_c_kept)
    touch_objects.append(OUT / (stem + '.o'))
# The sensors on the audio DSP (package/sensors; nothing runs without /chosen amethyst-sensors).
sensor_flags = ('-I', str(SENSOR_KIT / 'upstream')) + wifi_flags
compile_cpp(SENSOR_KIT / 'AmethystSensors.cpp', OUT / 'AmethystSensors.o', sensor_flags + touch_cpp_kept)
touch_objects += [OUT / 'AmethystSensors.o', sensor_hid_late]
for stem in ('SensorsCore', 'SensorsSsc', 'SensorsPb', 'SensorsFixed', 'SensorsOrient', 'SensorsCompass', 'SensorsRpc', 'SensorsPack'):
    compile_c(SENSOR_KIT / 'upstream' / (stem + '.c'), OUT / (stem + '.o'), sensor_flags + touch_c_kept)
    touch_objects.append(OUT / (stem + '.o'))
# The modem (package/modem; nothing runs without /chosen amethyst-modem). ModemCore.c is compiled below, for the video hardware too.
MODEM_KIT = ROOT / 'kits' / KIT / 'modem'
modem_flags = ('-I', str(MODEM_KIT)) + wifi_flags
compile_cpp(MODEM_KIT / 'AmethystModem.cpp', OUT / 'AmethystModem.o', modem_flags + touch_cpp_kept)
touch_objects.append(OUT / 'AmethystModem.o')
for stem in ('FatVolume', 'ModemEfs', 'ModemFiles', 'ModemQrtr', 'ModemRmtfs', 'ModemTftp'):
    compile_c(MODEM_KIT / (stem + '.c'), OUT / (stem + '.o'), modem_flags + touch_c_kept)
    touch_objects.append(OUT / (stem + '.o'))
# Read-only modem questions (package/modem/cell; nothing runs without /chosen amethyst-cell).
cell_flags = ('-I', str(MODEM_KIT / 'cell')) + modem_flags
compile_cpp(MODEM_KIT / 'cell/AmethystCell.cpp', OUT / 'AmethystCell.o', cell_flags + touch_cpp_kept)
compile_c(MODEM_KIT / 'cell/CellQuery.c', OUT / 'CellQuery.o', cell_flags + touch_c_kept)
touch_objects += [OUT / 'AmethystCell.o', OUT / 'CellQuery.o']
# The IPA (package/modem/ipa; nothing runs without /chosen amethyst-ipa). It needs the modem driver's headers and symbols.
MODEM_DIR = ROOT / 'kits' / KIT / 'modem'
if (MODEM_DIR / 'AmethystModem.cpp').is_file():
    IPA_KIT = MODEM_DIR / 'ipa'
    # The GPU archive links its own ArmSmmu4K: ours goes by other names.
    smmu_names = ('ArmSmmu4KBuild',
                 'ArmSmmu4KBuildUpper',
                 'ArmSmmu4KEncodeContext',
                 'ArmSmmu4KValidateContextReadback',
                 'ArmSmmu4KDisableOwnedContext',
                 'ArmSmmu4KInvalidateAllOwnedContext',
                 'ArmSmmu4KObserveOwnedContext',
                 'ArmSmmu4KProgramDisabledContext',
                 'ArmSmmu4KSyncContextTlb',
                 'ArmSmmu4KSyncContextTlbPages',
                 'ArmSmmu4KSynchronizeOwnedContext',
                 'ArmSmmu4KWriteContextTtbr0')
    ipa_flags = ('-I', str(IPA_KIT), '-I', str(MODEM_DIR), *(f'-D{n}=Aipa{n}' for n in smmu_names)) + wifi_flags
    compile_cpp(IPA_KIT / 'AmethystIpa.cpp', OUT / 'AmethystIpa.o', ipa_flags + touch_cpp_kept)
    touch_objects.append(OUT / 'AmethystIpa.o')
    for source_name in ('IpaCore.c', 'AmethystIpaSmmu.c', 'AmethystIpaFirmware.c', 'upstream/ArmSmmu4K.c', 'upstream/ArmSmmu4KContext.c',
                        'upstream/ArmSmmu4KProgram.c'):
        ipa_object = OUT / ('Ipa' + Path(source_name).stem + '.o')
        compile_c(IPA_KIT / source_name, ipa_object, ipa_flags + touch_c_kept)
        touch_objects.append(ipa_object)
    # One mobile data test (nothing runs without /chosen amethyst-data).
    compile_cpp(MODEM_DIR / 'cell/AmethystData.cpp', OUT / 'AmethystData.o', ('-I', str(IPA_KIT)) + cell_flags + touch_cpp_kept)
    compile_c(MODEM_DIR / 'cell/CellData.c', OUT / 'CellData.o', cell_flags + touch_c_kept)
    # The same session held for iOS as en8 (nothing runs without /chosen amethyst-cellnet).
    compile_cpp(MODEM_DIR / 'cell/AmethystCellNet.cpp', OUT / 'AmethystCellNet.o', ('-I', str(IPA_KIT)) + cell_flags + touch_cpp_kept)
    compile_c(MODEM_DIR / 'cell/CellNet.c', OUT / 'CellNet.o', cell_flags + touch_c_kept)
    touch_objects += [OUT / 'AmethystData.o', OUT / 'CellData.o', OUT / 'AmethystCellNet.o', OUT / 'CellNet.o']
# The CommCenter bridge (package/modem/bridge; nothing runs without /chosen amethyst-baseband=1). Its classes register late, like the
# keystore's: the thread that registers them is the one that has the modem driver's client.
BRIDGE_KIT = MODEM_DIR / 'bridge'
if (BRIDGE_KIT / 'AmethystBaseband.cpp').is_file():
    bridge_flags = ('-I', str(BRIDGE_KIT)) + cell_flags
    compile_cpp(BRIDGE_KIT / 'AmethystBaseband.cpp', OUT / 'AmethystBaseband.o', bridge_flags + touch_cpp_kept)
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystBaseband.cpp',
         OUT / 'AmethystBaseband.o', OUT / 'AmethystBaseband.late.o'])
    touch_objects.append(OUT / 'AmethystBaseband.late.o')
compile_c(WIFI_KIT / 'AsteroidsWifiFiles.c', OUT / 'AsteroidsWifiFiles.bsd.o', wifi_flags + touch_c_kept, recipe=('bsd', 'kern_exec.o.json'))
touch_objects.append(OUT / 'AsteroidsWifiFiles.bsd.o')
wifi_env = dict(os.environ, NW_KERNEL_TRIPLE=TRIPLE, NW_LLVM_BIN=str(llvm_wifi),
                NW_CLANG=run(['xcrun', '-f', 'clang'], text=True).strip())
wifi_build = subprocess.check_output(['python3', str(Path(__file__).resolve().with_name('build-ath11k-wifi.py')), str(WIFI), str(OUT / 'ath11k-wifi')],
                                     timeout=3600, text=True, env=wifi_env)
wifi_objects = [Path(line.split(' ', 1)[1]) for line in wifi_build.splitlines() if line.startswith('OBJ ')]
require(wifi_objects, 'build-ath11k-wifi.py built no objects')
touch_objects += wifi_objects
print(f'Wi-Fi: ath11k module {len(wifi_objects)} objects, board glue and WPSS thread')
# Audio (amethyst-audio; package/audio/AmethystAudioProbe.cpp): breezeczz's NativeIOA2Audio (drivers/NativeIOA2Audio, b96ef3d) publishes
# IOAudio2Device endpoints for audiomxd, bound here to the IOAudio2Family of this fileset: its iPad thunks are replaced by
# gen-ioa2-bindings-d94.py's, found by content in the D94 kernelcache. The speaker path behind it is asteroids' (same SoC) with amethyst's
# board steps: the GENI I2C core, the DSP packet router and graph commands, and the amplifiers (AmethystAmps.c). NATIVE_IOA2_AUDIO_DIR
# names another checkout of the driver.
IOA2 = Path(os.environ.get('NATIVE_IOA2_AUDIO_DIR') or (ROOT / 'kits' / KIT).resolve().parent / 'drivers/NativeIOA2Audio')
require((IOA2 / 'include/NativeIOA2Audio.h').is_file(), f'{IOA2}: the NativeIOA2Audio driver is missing')
AUDIO_KIT = ROOT / 'kits' / KIT / 'audio'
IOA2_OUT = OUT / 'native-ioa2-audio'
IOA2_OUT.mkdir(parents=True, exist_ok=True)
ioa2_include = ('-I', str(IOA2 / 'include'))
compile_c(IOA2 / 'src/NativeIOA2Core.c', IOA2_OUT / 'NativeIOA2Core.o', ('-Oz', '-ffreestanding') + ioa2_include + touch_c_kept)


def compile_cpp_asm(src, dst, extra=()):
    """compile_cpp to assembly (-S), for the driver's post-processing."""
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-c':
            cmd.append('-S')
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    if '-S' not in cmd:
        cmd.append('-S')
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


compile_cpp_asm(IOA2 / 'src/NativeIOA2Audio.cpp', IOA2_OUT / 'NativeIOA2Audio.raw.s', ('-Oz', '-mgeneral-regs-only') + ioa2_include + touch_cpp_kept)
run(['python3', IOA2 / 'scripts/patch_ioa2_asm.py', '--in', IOA2_OUT / 'NativeIOA2Audio.raw.s', '--out', IOA2_OUT / 'NativeIOA2Audio.s'])
print(run(['python3', Path(__file__).resolve().with_name('gen-ioa2-bindings-d94.py'), ROOT / 'kits/XnuPrelink', kernelcache,
           IOA2_OUT / 'NativeIOA2Audio.s', IOA2 / 'abi/ios27-24A446/IOAudio2Bindings.S', IOA2_OUT / 'IOAudio2Bindings-d94.S'], text=True), end='')
for stem, src in (('NativeIOA2Audio.late', IOA2_OUT / 'NativeIOA2Audio.s'), ('IOAudio2Bindings-d94', IOA2_OUT / 'IOAudio2Bindings-d94.S')):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', src, '-o', IOA2_OUT / (stem + '.o')])
audio_flags = ('-I', str(AUDIO_KIT), '-I', str(WIFI_KIT), '-I', str(TOUCH), '-I', str(ROOT / 'kits' / KIT)) + ioa2_include
compile_cpp(AUDIO_KIT / 'AmethystAudioProbe.cpp', OUT / 'AmethystAudioProbe.o', audio_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
touch_objects += [IOA2_OUT / 'NativeIOA2Core.o', IOA2_OUT / 'NativeIOA2Audio.late.o', IOA2_OUT / 'IOAudio2Bindings-d94.o',
                  OUT / 'AmethystAudioProbe.o']
# The vibration motor (amethyst-haptics; AmethystHapticsProbe.cpp): the Actuator's operations for the AW8697 / AW86927 / SIH6887.
compile_cpp(AUDIO_KIT / 'AmethystHapticsProbe.cpp', OUT / 'AmethystHapticsProbe.o', audio_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
touch_objects.append(OUT / 'AmethystHapticsProbe.o')
# The class iOS waits for before it starts its haptic engine; registered under the kext lock by AmethystHapticsProbe.cpp.
compile_cpp(AUDIO_KIT / 'AmethystHapticsReady.cpp', OUT / 'AmethystHapticsReady.o', audio_flags + touch_cpp_kept)
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystHapticsReady.cpp',
     OUT / 'AmethystHapticsReady.o', OUT / 'AmethystHapticsReady.late.o'])
touch_objects.append(OUT / 'AmethystHapticsReady.late.o')
for stem in ('GeniI2c', 'SoftI2c', 'ShengGpr', 'ShengAudioReach', 'AmethystAmps', 'AmethystGuard', 'AmethystMic', 'AmethystHaptics'):
    compile_c(AUDIO_KIT / (stem + '.c'), OUT / (stem + '.o'), audio_flags + touch_c_kept)
    touch_objects.append(OUT / (stem + '.o'))
print('Audio: NativeIOA2Audio bound to the D94 IOAudio2Family, speaker path and haptics built')
# Video (package/video, drivers/QcomIris): left out of the kernel unless AMETHYST_VIDEO=1 is set for the build, and even then nothing runs
# without /chosen amethyst-video (or avid=N). It uses the ArmSmmu4K objects of the GPU archive, so it needs the GPU link. The driver is
# GPL-2.0-only (drivers/QcomIris/ORIGIN.md). The H.264/HEVC encoder is built in; vt-encoder=0 hides it.
if os.environ.get('AMETHYST_VIDEO') == '1':
    VIDEO_KIT = ROOT / 'kits' / KIT / 'video'
    IRIS = (ROOT / 'kits' / KIT).resolve().parent / 'drivers/QcomIris'
    IRIS_OUT = OUT / 'qcom-iris'
    IRIS_OUT.mkdir(parents=True, exist_ok=True)
    print(run(['python3', IRIS / 'tools/fetch-sources.py'], text=True), end='')
    iris_linux = IRIS / 'deps/linux/drivers/media/platform/qcom/iris'
    # Same version as the objects in the GPU archive (build-amethyst-adreno-archive.py HELPER_PINS), or the structures would not match.
    SMMU4K = Path(os.environ.get('ARM_SMMU_4K_DIR') or ROOT / 'kits/ArmSmmu4K')
    require((SMMU4K / 'ArmSmmu4KLive.h').is_file(), f'{SMMU4K}: set ARM_SMMU_4K_DIR to the ArmSmmu4K sources of the GPU archive')
    require(run(['git', '-C', SMMU4K, 'rev-parse', 'HEAD'], text=True).strip() == '83969cd874503e65997ff7639f7dcf3d0a92cd17' and
            not run(['git', '-C', SMMU4K, 'status', '--porcelain', '-uno'], text=True).strip(), f'{SMMU4K}: not the GPU archive\'s ArmSmmu4K 83969cd')
    video_flags = ('-DQCOM_IRIS_HEAP_TABLES=1', '-DQCOM_IRIS_ENABLE_ENCODER=1', '-DQCOM_IRIS_MAX_4K=1', '-DVT_BOARD_REGISTER=1', '-mgeneral-regs-only')
    for directory in (VIDEO_KIT, WIFI_KIT, ROOT / 'kits' / KIT, IRIS / 'include', IRIS / 'src', IRIS / 'kernel', IRIS / 'amethyst', IRIS / 'shim',
                      iris_linux, SMMU4K):
        video_flags += ('-I', str(directory))
    for src in (VIDEO_KIT / 'AmethystVideoSmmu.c', VIDEO_KIT / 'AmethystVideoStage.c', IRIS / 'amethyst/AmethystVideoCc.c',
                IRIS / 'amethyst/AmethystVideoTest.c', *sorted((IRIS / 'src').glob('*.c')), iris_linux / 'iris_vpu_buffer.c'):
        compile_c(src, IRIS_OUT / (src.stem + '.o'), video_flags + touch_c_kept)
        touch_objects.append(IRIS_OUT / (src.stem + '.o'))
    CAMERA_KIT = ROOT / 'kits' / KIT / 'camera'     # uses the video driver's SMMU code; nothing runs without /chosen amethyst-camera
    video_flags += ('-I', str(CAMERA_KIT))
    for src in (CAMERA_KIT / 'CameraClock.c', CAMERA_KIT / 'CameraRaw.c'):
        compile_c(src, IRIS_OUT / (src.stem + '.o'), video_flags + touch_c_kept)
        touch_objects.append(IRIS_OUT / (src.stem + '.o'))
    for src in (CAMERA_KIT / 'AmethystCamera.cpp', VIDEO_KIT / 'AmethystVideo.cpp', IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp', IRIS / 'kernel/VtParavirt.cpp'):
        compile_cpp(src, IRIS_OUT / (src.stem + '.o'), video_flags + touch_cpp_kept)
    # Registered under the kext lock when step 8 is reached (VtParavirt.cpp VT_BOARD_REGISTER).
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_VtParavirt.cpp',
         IRIS_OUT / 'VtParavirt.o', IRIS_OUT / 'VtParavirt.late.o'])
    touch_objects += [IRIS_OUT / (stem + '.o') for stem in ('AmethystCamera', 'AmethystVideo', 'IrisMedia', 'VtHost', 'VtParavirt.late')]
    print('Video: QcomIris for SM7635 built (off without its switch)')
else:
    compile_c(ROOT / 'kits' / KIT / 'video/AmethystVideoOff.c', OUT / 'AmethystVideoOff.o', touch_c_kept)
    touch_objects.append(OUT / 'AmethystVideoOff.o')
# USB (amethyst-usb; package/usb/AmethystUsb.cpp): the port as a serial device with the kernel log, or Apple's device stack (usb=5).
USB_KIT = ROOT / 'kits' / KIT / 'usb'
usb_flags = ('-I', str(USB_KIT), '-I', str(WIFI_KIT), '-I', str(ROOT / 'kits' / KIT))
compile_cpp(USB_KIT / 'AmethystUsb.cpp', OUT / 'AmethystUsb.o', usb_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
touch_objects.append(OUT / 'AmethystUsb.o')
for stem in ('UsbHw', 'UsbGadget'):
    compile_c(USB_KIT / (stem + '.c'), OUT / (stem + '.o'), usb_flags + touch_c_kept)
    touch_objects.append(OUT / (stem + '.o'))
# The subclass of this fileset's AppleUSBXDCI (scripts/usb-xdci-24A446-d94ap.json, gen-usb27-abi-d94.py), checked like NativeHidInput above:
# from UniXNU-sheng's build script (BSD-2-Clause-Patent).
usb_abi = json.loads(Path(__file__).resolve().with_name('usb-xdci-24A446-d94ap.json').read_text())
require(usb_abi['kernelcache_sha256'] == hid_abi['kernelcache_sha256'], 'USB ABI for this kernelcache')
usb_slots = [(int(t_, 16), int(d_, 16)) for t_, d_ in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure = {i for i, (t_, _) in enumerate(usb_slots) if t_ == slots[214][0]}
require(usb_pure == {179, 267, 268, 269, 270, 277, 278}, 'AppleUSBXDCI abstract slots')
USB_OUT = OUT / 'usb'
USB_OUT.mkdir(parents=True, exist_ok=True)
usb_names = {179: 'KEEP_CONFIGURATIONS', 227: 'DESIRED_POWER', 267: 'TRANSPORT_ACTIVE', 268: 'POWER_ON', 269: 'POWER_OFF', 270: 'PARAMETERS',
             275: 'CONTROLLER_RESET', 277: 'PERIODIC_USAGE', 278: 'PERIODIC_SET'}
usb_header = '// Generated from usb-xdci-24A446-d94ap.json; opaque private storage only.\n#pragma once\n#include <IOKit/IOService.h>\n'
usb_header += ''.join(f'#define XDCI_{macro} {usb_methods[slot]["name"]}\n' for slot, macro in usb_names.items())
usb_header += f"""class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool terminate(IOOptionBits options=0) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
"""
for i in range(168, len(usb_slots)):
    m_ = usb_methods[i]
    usb_header += f' virtual {m_["returns"]} {m_["name"]}({m_["parameters"]}){"=0" if i in usb_pure else ""};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)
usb_obj = USB_OUT / 'AmethystUsbApple.o'
compile_cpp(USB_KIT / 'AmethystUsbApple.cpp', usb_obj, ('-I', str(USB_OUT)) + usb_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
usb_raw = usb_obj.read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV17AmethystUsbDevice'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + slide) == usb_slots[i][0] + slide, f'{name}: one original address')
    else:
        require(i < 168 or 'AmethystUsbDevice' in name, f'{usb_vt} slot {i} ({name}) is an original or an owned method')
usb_by_diversity = {}
for i, (_, d_) in enumerate(usb_slots):
    usb_by_diversity.setdefault(d_, []).append(i)
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    matches = usb_by_diversity.get(discriminator(name[1:]), [])
    require(len(matches) == 1 and matches[0] not in usb_pure, f'{name}: one concrete original AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[matches[0]][0] + slide
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in ('__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI'):
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / (stem + '.S'), '-o', USB_OUT / (stem + '.o')])
usb_late = USB_OUT / 'AmethystUsbApple.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystUsbApple.cpp', usb_obj, usb_late])
touch_objects += [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o']
if os.environ.get('AMETHYST_VIDEO') != '1':   # the choice of a free SMMU bank, shared with the video driver
    compile_c(ROOT / 'kits' / KIT / 'video/AmethystVideoSmmu.c', USB_OUT / 'AmethystVideoSmmu.o', touch_c_kept)
    touch_objects.append(USB_OUT / 'AmethystVideoSmmu.o')
print(f'USB: {len(usb_bindings)} original AppleUSBXDCI bindings, {usb_vt} matches the original diversities')
# ModemShared.h's rail votes (package/modem/ModemCore.c), which AmethystWpssRemote.cpp keeps for the video hardware too.
compile_c(ROOT / 'kits' / KIT / 'modem/ModemCore.c', OUT / 'ModemCore.o', ('-I', str(ROOT / 'kits' / KIT / 'modem')) + wifi_flags + touch_c_kept)
touch_objects.append(OUT / 'ModemCore.o')
# Bluetooth (bt=N; package/bluetooth/AmethystBluetooth.cpp): drivers/QcaBluetooth, with Linux's btqca.c fetched at its locked commit and checked by
# hash (QBT_LINUX_TREE names a local tree). BSD flags: the UART.SK front end uses kernel control and sysctls. BluetoothFirmware.c is built by
# the core's build-sheng-source-storage.py.
QBT = Path(os.environ.get('QCA_BLUETOOTH_DIR') or (ROOT / 'kits' / KIT).resolve().parent / 'drivers/QcaBluetooth')
require((QBT / 'include/qbt.h').is_file(), f'{QBT}: the QcaBluetooth driver is missing')
run(['python3', QBT / 'tools/prepare-linux.py'])
BT_KIT = ROOT / 'kits' / KIT / 'bluetooth'
bt_flags = ('-DQBT_SOC_TYPE=QCA_WCN6750', '-Wno-sign-compare', '-Wno-misleading-indentation', '-Wno-dangling-else',
            *(f for d in ('include', 'src', 'shim', 'out/linux') for f in ('-I', str(QBT / d))), '-I', str(BT_KIT))
for source in (QBT / 'src/qbt_core.c', QBT / 'src/qbt_linux.c', QBT / 'src/qbt_geni.c', QBT / 'src/qbt_transport.c', QBT / 'out/linux/btqca.c',
               BT_KIT / 'AmethystBtUart.c'):
    compile_c(source, OUT / (source.stem + '.o'), bt_flags + touch_c_kept, recipe=('bsd', 'kern_exec.o.json'))
    touch_objects.append(OUT / (source.stem + '.o'))
compile_cpp(BT_KIT / 'AmethystBluetooth.cpp', OUT / 'AmethystBluetooth.o', bt_flags + ('-mgeneral-regs-only',) + touch_cpp_kept)
touch_objects.append(OUT / 'AmethystBluetooth.o')
print('Bluetooth: QcaBluetooth for the WCN6750 and the staged board driver built (off without bt=N)')
# AmethystBacklight registers under the kext lock (AmethystPanel.cpp OSKextRegisterBoardClasses) and runs its globalized initializer there.
backlight_late = OUT / 'AmethystBacklight.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystBacklight.cpp',
     OUT / 'AmethystBacklight.o', backlight_late])
touch_objects = [backlight_late if o == OUT / 'AmethystBacklight.o' else o for o in touch_objects]
input_objects = [hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', *touch_objects]
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
# Software AES behind the original IOAESAccelerator, so AppleImage4 finishes starting and IOKit goes quiet (AmethystAes.cpp).
AES_OUT = OUT / 'software-aes'
AES_OUT.mkdir(parents=True, exist_ok=True)
compile_cpp(ROOT / 'drivers/SoftwareAES/NativeAES.cpp', AES_OUT / 'NativeAES.o',
            ('-DNATIVE_AES_DARWIN26=1', '-Wno-missing-designated-field-initializers', '-mgeneral-regs-only') + touch_cpp_kept)
print(run(['python3', Path(__file__).resolve().with_name('bind-aes27-d94.py'), ROOT / 'kits/XnuPrelink', kernelcache, AES_OUT / 'NativeAES.o',
           AES_OUT], text=True), end='')
for stem in ('aes-bindings', 'aes-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
     AES_OUT / 'NativeAES.o', AES_OUT / 'NativeAES.late.o'])
compile_cpp(ROOT / 'kits' / KIT / 'AmethystAes.cpp', OUT / 'AmethystAes.o', touch_cpp_kept)
compile_c(ROOT / 'kits' / KIT / 'ScanSysctl.c', OUT / 'ScanSysctl.o', touch_c_kept, ('bsd', 'kern_sysctl.o.json'))
input_objects += [AES_OUT / 'NativeAES.late.o', AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o', OUT / 'AmethystAes.o', OUT / 'ScanSysctl.o']
# The credential manager stand-in (package/acm; /chosen amethyst-acm=1). Its classes register late, like the keystore's.
ACM = ROOT / 'kits' / KIT / 'acm'
compile_c(ACM / 'AcmStore.c', OUT / 'AcmStore.o', touch_c_kept)
for stem in ('AmethystAcm', 'AcmStart'):
    compile_cpp(ACM / (stem + '.cpp'), OUT / (stem + '.o'), ('-mgeneral-regs-only',) + touch_cpp_kept)
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_AmethystAcm.cpp',
     OUT / 'AmethystAcm.o', OUT / 'AmethystAcm.late.o'])
input_objects += [OUT / 'AcmStore.o', OUT / 'AmethystAcm.late.o', OUT / 'AcmStart.o']
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o', OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', OUT / 'CpuFreqProbe.o', OUT / 'AmethystThermal.o', OUT / 'AmethystClock.o', OUT / 'AmethystTorch.o', OUT / 'AmethystChosen.o', keyevents_late, *input_objects])
sources = [ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp', ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
           ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp', ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
            ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h', ROOT / 'drivers/GopFramebuffer/NativeGpuTrace.h', source,
           ROOT / 'scripts' / ABI_PATH.name, AUDIO_KIT / 'AmethystAudioProbe.cpp', AUDIO_KIT / 'AmethystAmps.c',
           AUDIO_KIT / 'AmethystHapticsProbe.cpp', AUDIO_KIT / 'AmethystHapticsReady.cpp', AUDIO_KIT / 'AmethystHaptics.c']
(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={str(p.relative_to(ROOT)): sha(p) for p in sources}, generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'], compiled_object_sha256=sha(obj), archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()}, virtual_entries=len(slots), owned_entries=owned,
    inherited_native_entries=native, original_instructions_modified=False), indent=2) + '\n')
print(f'Built the owned Legacy backend on the iOS 27 class: {len(owned)} owned, {len(native)} native, {len(bindings)} original bindings')
