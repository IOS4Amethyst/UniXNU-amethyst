#!/usr/bin/env python3
"""Check a finished build of scripts/build-bluetooth-userspace.py on the PC: test-bluetooth-userspace.py RUNTIME ORIGINAL_BLUETOOTHD

Signatures and imports are checked in the files. Then the compiled arm64e library and the changed daemon run together in an instruction emulator
(unicorn): the library's own start-up, capability publication for this radio's kind of controller, failure replies, and the daemon's calls into the
library through the pointers it left. BlueTool runs from main() to its answer for every kind of request. Pointer authentication is modelled as no-ops, so signing keys and discriminators are NOT covered."""
import hashlib, importlib.util, json, struct, sys
from pathlib import Path
from unicorn import Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_PROT_ALL
from unicorn.arm64_const import *   # noqa: F403

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'drivers/QcaBluetooth/tools'))
import native_ios27 as n   # noqa: E402
spec = importlib.util.spec_from_file_location('adhoc_sign', root / 'scripts/adhoc-sign.py')
signer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(signer)
checks = 0


def check(value, what):
    global checks
    checks += 1
    if not value:
        raise SystemExit('FAIL: ' + what)


def imports(data):
    """[(name, library ordinal)] and {GOT address: name} from the chained fixups."""
    off = next(struct.unpack_from('<I', data, o + 8)[0] for c, _, o in signer.cmds(data) if c == 0x80000034)
    _, starts, names_at, symbols, count, form, _ = struct.unpack_from('<7I', data, off)
    check(form == 1, 'chained import format')
    names = []
    for i in range(count):
        v = struct.unpack_from('<I', data, off + names_at + 4 * i)[0]
        at = off + symbols + (v >> 9)
        names.append((data[at:data.index(b'\0', at)].decode(), v & 255))
    segs = [struct.unpack_from('<QQQQ', data, o + 24) for c, _, o in signer.cmds(data) if c == 0x19]
    slots, total = {}, struct.unpack_from('<I', data, off + starts)[0]
    base = next(s[0] for s in segs if s[2] == 0 and s[3])
    for k in range(total):
        delta = struct.unpack_from('<I', data, off + starts + 4 + 4 * k)[0]
        if not delta:
            continue
        h = off + starts + delta
        _, page, ptr, segment, _, pages = struct.unpack_from('<IHHQIH', data, h)
        check(ptr in (1, 12) and page == 16384, 'fixup page format')
        fileoff = next(s[2] for s in segs if s[0] == base + segment)
        for q in range(pages):
            first = struct.unpack_from('<H', data, h + 22 + 2 * q)[0]
            while first != 0xffff:
                va, raw = base + segment + q * page + first, struct.unpack_from('<Q', data, fileoff + q * page + first)[0]
                if raw >> 62 & 1:
                    slots[va] = names[raw & (0xffffff if ptr == 12 else 0xffff)][0]
                else:
                    slots[va] = raw
                step = raw >> 51 & 0x7ff
                if not step:
                    break
                first += step * 8
    return names, slots


def symbols(data):
    st = next(struct.unpack_from('<4I', data, o + 8) for c, _, o in signer.cmds(data) if c == 2)
    out = {}
    for i in range(st[1]):
        name, kind, sect, _, value = struct.unpack_from('<IBBHQ', data, st[0] + 16 * i)
        if sect and not kind & 0xe0:
            out[data[st[2] + name:data.index(b'\0', st[2] + name)].decode()] = value
    return out


STACK, STOP, STUBS, SCRATCH = 0x7000000000, 0x7100000000, 0x7200000000, 0x7300000000


class Machine:
    """The daemon at `slide` and the library at `lib`, with every import a named stop."""

    def __init__(self, daemon, library, slide, lib):
        self.daemon, self.slide, self.lib = daemon, slide, lib
        uc = self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM64_MAX)
        for data, shift in ((daemon, slide), (library, lib)):
            for c, _, o in signer.cmds(data):
                if c == 0x19:
                    va, size, off, length = struct.unpack_from('<QQQQ', data, o + 24)
                    if length or size and va:
                        if data[o + 8:o + 18] == b'__PAGEZERO':
                            continue
                        uc.mem_map(va + shift, (size + 0x3fff) & ~0x3fff, UC_PROT_ALL)
                        uc.mem_write(va + shift, bytes(data[off:off + length]))
        for at in (STACK, STOP, STUBS, SCRATCH):
            uc.mem_map(at, 0x10000, UC_PROT_ALL)
        self.symbols = symbols(library)
        self.names = {}
        _, slots = imports(library)
        for i, (va, what) in enumerate(sorted(slots.items())):
            if library is not daemon:
                check(isinstance(what, str), 'the library has no rebases')
            self.names[STUBS + 16 * i] = what
            uc.mem_write(va + lib, struct.pack('<Q', STUBS + 16 * i))
        uc.mem_write(STUBS + 0x8000, struct.pack('<Q', 0x1122334455667788))   # ___stack_chk_guard's value
        self.guard = next(va for va, w in slots.items() if w == '___stack_chk_guard')
        uc.mem_write(self.guard + lib, struct.pack('<Q', STUBS + 0x8000))
        self.calls, self.hooks = [], {}
        uc.hook_add(UC_HOOK_CODE, self.step)
        # The real daemon's function addresses the library calls; hooked by address below.
        self.sets, self.submit_error, self.fail, self.advanced, self.flag = {}, 0, [], [], None

    def reg(self, r):
        return self.uc.reg_read(r)

    def ret(self, value=None):
        if value is not None:
            self.uc.reg_write(UC_ARM64_REG_X0, value)
        self.uc.reg_write(UC_ARM64_REG_PC, self.reg(UC_ARM64_REG_X30))

    def step(self, uc, pc, size, _):
        if pc in self.names:
            name = self.names[pc]
            self.calls.append(name)
            answers = {'__dyld_get_image_header': 0x100000000 + self.slide, '__dyld_get_image_vmaddr_slide': self.slide, '_os_log_create': SCRATCH + 0x100,
                       '_os_log_type_enabled': 1, '__os_log_impl': 0}
            check(name in answers, f'unexpected call of {name}')
            self.ret(answers[name])
        elif pc - self.slide in self.hooks:
            self.hooks[pc - self.slide]()

    def run(self, at, *arguments):
        for r, v in zip((UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2), arguments):
            self.uc.reg_write(r, v)
        self.uc.reg_write(UC_ARM64_REG_SP, STACK + 0xff00)
        self.uc.reg_write(UC_ARM64_REG_X30, STOP)
        try:
            self.uc.emu_start(at, STOP, count=2000000)
        except UcError as e:
            raise SystemExit(f'FAIL: {e} at {self.reg(UC_ARM64_REG_PC):#x} (daemon {self.reg(UC_ARM64_REG_PC) - self.slide:#x})')
        check(self.reg(UC_ARM64_REG_PC) == STOP and self.reg(UC_ARM64_REG_SP) == STACK + 0xff00, 'returned with its stack in place')

    def read(self, va, size):
        return bytes(self.uc.mem_read(va + self.slide, size))

    def write(self, va, data):
        self.uc.mem_write(va + self.slide, data)


def scenario(daemon, library, slide, lib, *, commands, features, sets, status=0, submit_error=0, kind=1):
    m = Machine(daemon, library, slide, lib)
    m.write(n.NATIVE_STATE, b'\xff' * n.NATIVE_STATE_BYTES)
    m.run(m.symbols['_initialize'] + lib)
    publish, prepare = struct.unpack('<QQ', m.read(n.NATIVE_STATE, 16))
    check((publish, prepare) == (m.symbols['_publish'] + lib, m.symbols['_prepare'] + lib), 'start-up leaves the two pointers')
    check(m.read(n.NATIVE_STATE + 16, n.NATIVE_STATE_BYTES - 16) == bytes(n.NATIVE_STATE_BYTES - 16), 'start-up clears the rest')
    image = {}
    for k in range(n.DESCRIPTOR_COUNT):
        op, bits = struct.unpack('<HH', m.read(n.DESCRIPTORS + 24 * k + 2, 4))
        image.setdefault(op, bits)
    support = bytearray(n.SUPPORT_BYTES)
    for op in commands:
        check(image[op] >> 8 < n.SUPPORT_BYTES, 'descriptor bit')
        support[image[op] >> 8] |= image[op] & 255
    m.write(n.SUPPORT_TABLE, bytes(support))
    m.write(n.LE_FEATURES, struct.pack('<Q', features))
    model, callback, advanced, failed, flags = SCRATCH + 0x1000, [], [], [], {}
    m.hooks[n.MODEL_GETTER] = lambda: m.ret(model)
    m.hooks[n.NATIVE_BINDINGS['ADVANCE']] = lambda: (advanced.append(m.reg(UC_ARM64_REG_X0) & 0xffffffff), m.ret())
    m.hooks[n.NATIVE_BINDINGS['CHAIN_FAIL']] = lambda: (failed.append(m.reg(UC_ARM64_REG_X1) & 0xffffffff), m.ret())
    m.hooks[n.COMMAND_SUBMIT] = lambda: (callback.append((m.reg(UC_ARM64_REG_X0), m.reg(UC_ARM64_REG_X1))), m.ret(submit_error))
    for name in ('SET_EXT_ADV', 'SET_SPEC_ADV', 'SET_ADV_HANDLES', 'SET_ENH_CONNECTION', 'SET_EXT_SCAN', 'SET_EXT_SCAN_HCI', 'SET_CODED_SCAN', 'SET_PERIODIC_ADV',
                 'SET_PERIODIC_SYNC'):
        m.hooks[n.NATIVE_BINDINGS[name]] = lambda name=name: (flags.__setitem__(name, m.reg(UC_ARM64_REG_X0) & 0xffffffff), m.ret())
    # Enter where the daemon enters: its LE features callback, right after the hook that records the arguments.
    entry, site, register = ((0x10032a91c, 0x10032aa08, 0), (0x10032a784, 0x10032a8ec, 1))[kind]
    m.write(n.NATIVE_STATE + 64, struct.pack('<IIQ', status, kind, SCRATCH + 0x2000))
    m.uc.reg_write(UC_ARM64_REG_X30, STOP)
    trampoline = int(REPORT['patch']['entries']['publish'], 16)
    m.run(trampoline + slide)
    if callback:
        check(callback == [(n.NATIVE_BINDINGS['ID_ADV_SETS'], m.symbols['_advertising_complete'] + lib)], 'one query of the advertising sets')
        if not submit_error:
            m.run(callback[0][1], 0, sets)
    getter = {}
    for name in n.MODEL_CAPABILITIES:
        m.run(int(REPORT['patch']['entries']['get_' + name], 16) + slide)
        getter[name] = m.reg(UC_ARM64_REG_X0) & 0xffffffff
    broadcaster = SCRATCH + 0x3000
    m.run(prepare, broadcaster)
    mode = struct.unpack('<I', m.uc.mem_read(broadcaster + n.ADV_MODE, 4))[0]
    return getter, flags, advanced, failed, mode


def blue_tool(data, slide):
    """main() to the listener, a peer, and each kind of request. Blocks are entered the way libxpc does: the invoke pointer at +16."""
    m = Machine(data, data, slide, slide + 0x100000000)   # the second copy is unused; its imports are the same list
    uc, names, text = m.uc, {}, {}
    _, slots = imports(data)
    for i, (va, what) in enumerate(sorted(slots.items())):
        if isinstance(what, str):
            uc.mem_write(va + slide, struct.pack('<Q', STUBS + 0x4000 + 16 * i))
            names[STUBS + 0x4000 + 16 * i] = what
        else:   # a rebase: plain or authenticated, target in the low bits
            uc.mem_write(va + slide, struct.pack('<Q', 0x100000000 + (what & 0xffffffff) + slide if what >> 63 else (what & 0xffffff) + 0x100000000 + slide))
    of = {w: a for a, w in names.items()}
    uc.mem_write(of['___stack_chk_guard'], struct.pack('<Q', 0x5566778899aabbcc))
    peer, message, arguments, reply = (SCRATCH + 0x4000 + 0x100 * k for k in range(4))
    string = lambda at: bytes(uc.mem_read(at, 128)).split(b'\0')[0].decode() if at else None
    state = {'handlers': [], 'reply': None, 'sent': 0, 'errno': 0, 'result': 0, 'reads': [], 'strings': 0, 'request': {}}
    m.names = {}

    def put(value):
        at = SCRATCH + 0x5000 + 64 * (state['strings'] % 32)
        state['strings'] += 1
        uc.mem_write(at, value.encode() + b'\0')
        return at

    def step(_, pc, size, __):
        if pc not in names:
            return
        name, x = names[pc], [uc.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)]
        out = 0
        if name in ('_os_log_create', '_dispatch_queue_create'):
            out = SCRATCH + 0x100
        elif name == '_xpc_connection_create_mach_service':
            check(string(x[0]) == 'com.apple.BlueTool' and x[2] == 1, 'the listener')
            out = SCRATCH + 0x200
        elif name == '_xpc_connection_set_event_handler':
            state['handlers'].append((x[0], bytes(uc.mem_read(x[1], 48))))
        elif name == '_xpc_get_type':
            out = of['__xpc_type_connection'] if x[0] == peer else of['__xpc_type_dictionary'] if x[0] == message or x[0] == arguments else SCRATCH
        elif name == '_xpc_dictionary_create_reply':
            state['reply'], out = {}, reply
        elif name == '_xpc_dictionary_get_string':
            v = state['request'].get(string(x[1]))
            out = put(v) if v else 0
        elif name == '_xpc_dictionary_get_value':
            out = arguments if 'script' in state['request'] else 0
        elif name == '_xpc_dictionary_get_remote_connection':
            out = peer
        elif name == '_strcmp':
            out = string(x[0]) != string(x[1])
        elif name == '_sysctlbyname':
            state['reads'].append(string(x[0]))
            check(uc.reg_read(UC_ARM64_REG_X4) == 0 and x[3] == 0, 'only reads')
            if string(x[0]) == 'kern.qbt_firmware':
                uc.mem_write(x[1], b'label')
            elif state['errno']:
                out = 0xffffffffffffffff
            else:
                uc.mem_write(x[1], struct.pack('<i', state['result']))
                uc.mem_write(x[2], struct.pack('<Q', 4))
        elif name == '___error':
            out = SCRATCH + 0x300
            uc.mem_write(out, struct.pack('<i', state['errno']))
        elif name == '_xpc_dictionary_set_int64':
            state['reply'][string(x[1])] = x[2]
        elif name == '_xpc_dictionary_set_string':
            state['reply'][string(x[1])] = string(x[2])
        elif name == '_xpc_connection_send_message':
            check(x[1] == reply and x[0] == peer, 'the reply goes to the sender')
            state['sent'] += 1
        elif name == '_dispatch_main':
            uc.reg_write(UC_ARM64_REG_SP, STACK + 0xff00)
            uc.reg_write(UC_ARM64_REG_PC, STOP)
            return
        elif name in ('_memset', '_bzero'):
            uc.mem_write(x[0], (bytes([x[1] & 255]) if name == '_memset' else b'\0') * (x[2] if name == '_memset' else x[1]))
            out = x[0]
        elif name not in ('_xpc_connection_resume', '_xpc_connection_set_target_queue', '_xpc_release', '_os_log_type_enabled', '__os_log_impl'):
            check(False, f'unexpected call of {name}')
        m.ret(out)
    uc.hook_add(UC_HOOK_CODE, step)
    start = next(struct.unpack_from('<Q', data, o + 8)[0] for c, _, o in signer.cmds(data) if c == 0x80000028)

    def call(block, argument):
        at = SCRATCH + 0x6000
        uc.mem_write(at, block)
        m.run(struct.unpack_from('<Q', block, 16)[0], at, argument)
    m.run(0x100000000 + start + slide)
    check(len(state['handlers']) == 1, 'one listener handler')
    call(state['handlers'][0][1], peer)
    check(len(state['handlers']) == 2 and state['handlers'][1][0] == peer, 'one handler for the peer')
    handler = state['handlers'][1][1]
    for request, error, result, want, read in (
            ({'kMsgId': 'RunBuiltinScript', 'script': 'boot'}, 0, 0, 0, 'kern.qbt_power_on'), ({'kMsgId': 'RunBuiltinScript', 'script': 'init'}, 0, 5, 1, 'kern.qbt_power_on'),
            ({'kMsgId': 'RunBuiltinScript', 'script': 'boot'}, 1, 0, 0, 'kern.qbt_power_on'), ({'kMsgId': 'RunBuiltinScript', 'script': 'boot'}, 35, 0, 1, 'kern.qbt_power_on'),
            ({'kMsgId': 'RunBuiltinScript', 'script': 'deepsleep'}, 0, 50, 0, 'kern.qbt_boot'), ({'kMsgId': 'RunBuiltinScript', 'script': 'other'}, 0, 0, 1, None),
            ({'kMsgId': 'RunCommand'}, 0, 0, 1, None), ({}, 0, 0, 1, None)):
        state.update(request=request, errno=error, result=result, sent=0, reads=[])
        call(handler, message)
        check(state['sent'] == 1 and state['reply']['result'] == want, f'{request} answers {want}')
        check([r for r in state['reads'] if r != 'kern.qbt_firmware'] == ([read] if read else []), f'{request} reads {read}')
        check((state['reply'].get('firmware') == 'label') == (not want), 'the firmware label')
    state.update(sent=0)
    call(handler, SCRATCH + 0x4800)
    check(state['sent'] == 0, 'an error object gets no reply')


ALL = [0x2035, 0x2036, 0x2037, 0x2038, 0x2039, 0x203a, 0x203b, 0x203c, 0x203d, 0x2041, 0x2042, 0x203e, 0x203f, 0x2040, 0x2044, 0x2045, 0x2046, 0x2043, 0x2030, 0x2032]

if __name__ == '__main__':
    runtime, original = Path(sys.argv[1]), Path(sys.argv[2]).read_bytes()
    REPORT = json.loads((runtime / 'report.json').read_text())
    daemon, tool, library = ((runtime / p).read_bytes() for p in ('bluetooth-bin/bluetoothd', 'bluetooth-bin/BlueTool', 'bluetooth-lib/QcaBTType0.dylib'))
    marker = json.loads((runtime / 'bluetooth-bin/QcaBluetooth.runtime').read_text())
    check(hashlib.sha256(original).hexdigest() == n.ORIGINAL_SHA256 == marker['native_input_sha256'], 'the original daemon')
    for name, data in (('bluetooth-bin/bluetoothd', daemon), ('bluetooth-bin/BlueTool', tool), ('bluetooth-lib/QcaBTType0.dylib', library)):
        check(marker['files'][name] == hashlib.sha256(data).hexdigest(), name + ' is the file the marker names')
        check(signer.resign(data)[1:] == (REPORT['files'][name]['cdhash'], []), name + ': every page hash fits')
        check(struct.unpack_from('<II', data, 4) == (0x100000c, 0x80000002), name + ': arm64e with the versioned ABI')
    check(struct.unpack_from('<I', library, 12)[0] == 6 and struct.unpack_from('<I', tool, 12)[0] == 2, 'file types')
    known = set((root / 'package/bluetooth/userland/libSystem.symbols').read_text().split())
    for data in (tool, library):
        check(all(name in known and ordinal == 1 for name, ordinal in imports(data)[0]), 'imports only libSystem')
    for slide in (0, 0x340000):
        blue_tool(tool, slide)
    for slide, lib in ((0, 0x200000000), (0x4c8000, 0x1a0000000)):
        full = dict(commands=ALL, features=1 << 12 | 1 << 13 | 1 << 11 | 1 << 8, slide=slide, lib=lib)
        run = lambda **k: scenario(daemon, library, **{**full, **k})
        for kind in (0, 1):
            g, f, adv, bad, mode = run(sets=4, kind=kind)
            check(g['ext_adv'] and g['ext_scan'] and g['enhanced_connection'] and g['coded_phy'] and g['phy_2m'] and g['adv_sets'] == 4, 'a full controller')
            check(f['SET_EXT_SCAN'] == 0 and f['SET_EXT_SCAN_HCI'] == 1 and f['SET_ADV_HANDLES'] == 4 and adv == [0] and not bad and mode == 0, 'published once')
        check(run(sets=99)[0]['adv_sets'] == 6, 'the count stays inside the daemon\'s array')
        g, f, adv, bad, mode = run(sets=0)
        check(not g['ext_adv'] and not g['periodic_adv'] and mode == 1 and adv == [0], 'no advertising sets')
        g, f, adv, bad, mode = run(sets=4, commands=[0x2043], features=0)
        check(g['enhanced_connection'] and not g['ext_adv'] and not g['ext_scan'] and mode == 1 and adv == [0], 'a plain controller')
        g, f, adv, bad, mode = run(sets=4, status=0x12)
        check(not any(g.values()) and adv == [0x12] and not bad, 'a failed feature reply is passed on')
        g, f, adv, bad, mode = run(sets=4, submit_error=0x66)
        check(not any(g.values()) and bad == [0x66] and not adv, 'a refused query fails the chain')
    print(f'Bluetooth user space: {checks} checks passed (emulated, pointer authentication not covered)')
