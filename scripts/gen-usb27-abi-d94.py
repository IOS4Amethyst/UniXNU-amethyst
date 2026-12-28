#!/usr/bin/env python3
"""Write the AppleUSBXDCI ABI fixture for the iOS 27 (24A446) iPhone17,2 kernelcache: scripts/usb-xdci-24A446-d94ap.json.

usb-xdci-24A446.ipad.json is UniXNU-sheng's fixture of the iPad fileset. The class is found by content, not by address: the only
vtable whose 280 authenticated entries carry exactly the iPad diversities, which come from the method names and are the same across
builds. The slots that share one target (the abstract ones and their stubs) must be the same as on the iPad. getMetaClass (slot 7)
gives gMetaClass; constructor and destructor sit as far before it as on the iPad and are checked by their instructions. The generated
method names and signatures are the iPad's: they depend on the diversities only.
usage: gen-usb27-abi-d94.py XNUPRELINK_DIR KERNELCACHE
"""
import hashlib, json, struct, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, sys.argv[1])
from kc_image import Image
raw = Path(sys.argv[2]).read_bytes()
assert hashlib.sha256(raw).hexdigest() == 'fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95'
BASE = 0xfffffff007004000
ipad = json.loads((HERE / 'usb-xdci-24A446.ipad.json').read_text())
idiv = [int(d, 16) for _, d in ipad['slots']]
N = len(idiv)
auth = {a: v for a, v in Image(raw).fixups().items() if v[1] == 1}
found = [a for a in sorted(auth) if auth[a][3] == idiv[0] and all((a + 8 * i) in auth and auth[a + 8 * i][3] == idiv[i] for i in range(N))
         and not auth.get(a + 8 * N)]
assert len(found) == 1, [hex(a) for a in found]
VT = found[0]
slots = [[hex(auth[VT + 8 * i][0]), hex(auth[VT + 8 * i][3])] for i in range(N)]


def shared(table):
    targets = [t for t, _ in table]
    common = max(set(targets), key=targets.count)
    return [i for i, t in enumerate(targets) if t == common]


assert shared(slots) == shared(ipad['slots']) and len(shared(slots)) == 7
w = lambda a: struct.unpack_from('<I', raw, a - BASE)[0]  # noqa: E731
sx = lambda v, b: v - (1 << b) if v >> (b - 1) else v  # noqa: E731


def adrp(a):
    x = w(a); assert x & 0x9f000000 == 0x90000000
    return (a & ~0xfff) + sx(((x >> 29) & 3) | (((x >> 5) & 0x7ffff) << 2), 21) * 4096


def addimm(a):
    x = w(a); assert x & 0xff800000 == 0x91000000
    return (x >> 10) & 0xfff


meta = auth[VT + 8 * 7][0]
assert w(meta) == 0xd503245f and w(meta + 12) == 0xd65f03c0                         # bti c; adrp; add; ret
gmeta = adrp(meta + 4) + addimm(meta + 8)
ref = {k: int(v, 16) - int(ipad['slots'][7][0], 16) for k, v in ipad['bindings'].items()}
c2, d2 = (meta + ref[k] for k in ('__ZN12AppleUSBXDCIC2EPK11OSMetaClass', '__ZN12AppleUSBXDCID2Ev'))
assert w(c2) == 0xd503245f and w(c2 + 4) == 0xd503237f and w(c2 + 16) >> 26 == 0x25   # bti c; pacibsp; ...; bl base C2
assert adrp(c2 + 20) + addimm(c2 + 24) + addimm(c2 + 28) == VT                        # vptr = ZTV + 16
assert w(d2) == 0xd503245f and w(d2 + 4) >> 26 == 0x05                                # bti c; b base D2
# The metaclass initializer passes the class name in x1 and the instance size in w3.
name = raw.find(b'\0AppleUSBXDCI\0') + 1 + BASE
size = int(ipad['instance_size'], 16)
movz = 0x52800003 | size << 5
init = [a for a in range(meta - 0x20000, meta + 0x20000, 4)
        if w(a) & 0x9f00001f == 0x90000001 and w(a + 4) & 0xff800000 == 0x91000000 and adrp(a) + addimm(a + 4) == name]
assert init and all(movz in [w(a + 4 * k) for k in range(-6, 10)] for a in init), [hex(a) for a in init]
abi = {'kernelcache_sha256': hashlib.sha256(raw).hexdigest(), 'collection_slide': '0x0', 'vtable': hex(VT), 'instance_size': hex(size),
       'slots': slots, 'methods': ipad['methods'],
       'bindings': {'__ZN12AppleUSBXDCIC2EPK11OSMetaClass': hex(c2), '__ZN12AppleUSBXDCID2Ev': hex(d2),
                    '__ZN12AppleUSBXDCI10gMetaClassE': hex(gmeta), '__ZTV12AppleUSBXDCI': hex(VT - 16)}}
out = HERE / 'usb-xdci-24A446-d94ap.json'
out.write_text(json.dumps(abi, indent=1) + '\n')
print('wrote', out.name, {k: v for k, v in abi['bindings'].items()}, 'initializers', [hex(a) for a in init])
