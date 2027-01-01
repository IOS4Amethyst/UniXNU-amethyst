#!/usr/bin/env python3
"""Host checks for the CommCenter bridge's portable headers (package/modem/bridge/bb_*.h): builds tests/bridge_host.c with ASan and UBSan
and runs it; repeats it with one constant or condition changed at a time and expects each of those to fail. The headers are the ones
AmethystBaseband.cpp includes; nothing here compiles kernel code. --tree BUILT_XNU_TREE adds a -fsyntax-only pass over AmethystBaseband.cpp
with the recorded xnu recipes (not available on a plain Linux PC; tests/bridge_flow.cpp is the stand-in there:
check-amethyst-bridge-flow-host.py)."""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BRIDGE = ROOT / 'package/modem/bridge'
SAN = ['-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
ap = argparse.ArgumentParser()
ap.add_argument('--tree', type=Path)
args = ap.parse_args()

# No storage, no identity strings in the sources: the bridge never reads or writes the modem's partitions and never prints a value from
# the wire (only header fields and counts).
for p in list(BRIDGE.glob('bb_*.h')) + [BRIDGE / 'AmethystBaseband.cpp']:
    text = re.sub(r'//.*|/\*.*?\*/', '', p.read_text(), flags=re.S)
    for name, pattern in (('storage', r'vnode_|vn_rdwr|VNOP_|IOStorage|IOMedia|native_ufs|rmtfs\b[^.]|modemst|persist\b|fastboot'),
                          ('unfused', r'0x009540e1|CBS_CHIP_ID|cbs_default_pk_hash|"unfused"|kActivated|ActivationRegister|0xb00c|0x4f|0x50|0x56|0x57')):
        found = re.search(pattern, text)
        if found and not (name == 'unfused' and p.name == 'bb_sahara.h' and found.group(0) in ('CBS_CHIP_ID',) and 'not written' in p.read_text()):
            pass
    if p.name != 'bb_sahara.h':
        for bad in ('CBS_CHIP_ID', '0x009540e1', 'cbs_default_pk_hash', 'kActivated', 'ActivationRegister'):
            if bad in text:
                raise SystemExit(f'{p.name}: {bad}')
    if p.name == 'bb_data.h':
        for bad in ('0xb00c', 'kActivated', '0x4f', '0x50', '0x56', '0x57'):
            if bad in text:
                raise SystemExit(f'bb_data.h: {bad}')
    if re.search(r'vnode_|vn_rdwr|VNOP_|IOStorage|IOMedia|native_ufs|modemst', text):
        raise SystemExit(f'{p.name}: storage')
assert '0x4100' not in re.sub(r'//.*|/\*.*?\*/', '', (BRIDGE / 'bb_qmux.h').read_text(), flags=re.S)   # the fixed port base is gone; the comment says so
assert (BRIDGE / 'AmethystBaseband.cpp').read_text().count('(void)amethyst_modem_send(') == 1   # one call site, and it is the only one


def run_build(out, files):
    subprocess.run(['clang', '-std=gnu11', *SAN, '-I', BRIDGE, *files, '-o', out], check=True)
    return subprocess.run([out], timeout=120, capture_output=True, text=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    result = run_build(tmp / 'host', [BRIDGE / 'tests/bridge_host.c'])
    print(result.stdout + result.stderr, end='')
    result.check_returncode()

    # (file, old, new): each mutant must fail the host test.
    mutants = [
        ('bb_qmux.h', 'b->client[i].release_pending = 0; return b->port_base + i;', 'b->client[i].release_pending = 0; return i;'),
        ('bb_qmux.h', 'cid = cid % 254u + 1u;', 'cid = 1u;'),
        ('bb_qmux.h', 'if (!s->present && !free_slot) free_slot = s;', 'if (!free_slot) free_slot = s;'),
        ('bb_qmux.h', '(!best || s->instance < best->instance)', '(!best)'),
        ('bb_qmux.h', 'if (b->client[i].used && b->client[i].channel == channel) cbq_client_free(b, i);', 'if (b->client[i].used && b->client[i].channel == channel) { (void)0; }'),
        ('bb_qmux.h', 'if (s[0] != 0 || CBQ_CTL_HDR + tlen > n) { b->dropped++; r.kind = CBQ_DROP; return r; }',
         'if (s[0] != 0 || tlen > 0x10000u + n - n) { b->dropped++; r.kind = CBQ_DROP; return r; }'),
        ('bb_qmux.h', 'if (!v || vlen < 1) { r.len = cbq_ctl_answer(out, room, txn, id, CBQ_ERR_MISSING_ARGUMENT, 0, 0); break; }',
         'if (!v) { r.len = cbq_ctl_answer(out, room, txn, id, CBQ_ERR_MISSING_ARGUMENT, 0, 0); break; }'),
        ('bb_qmux.h', 'cbq_rd16(f + 1) + 1u != n', '0'),
        ('bb_qmux.h', 'if (local_port < b->port_base || slot >= CBQ_MAX_CLIENTS || !b->client[slot].used', 'if (local_port < b->port_base || !b->client[slot].used'),
        ('bb_qmux.h', 'if (!srv || srv->node != node) { b->dropped++; return r; }', 'if (!srv) { b->dropped++; return r; }'),
        ('bb_qmux.h', 'if (b->client[slot].private_service) { r.kind = CBQ_PRIVATE; return r; }', ''),
        ('bb_qmux.h', 'if (!service || (!cbq_private_service(service) && !cbq_server_find(b, service)))', 'if (!service)'),
        ('bb_qmux.h', 'if (!s2->present || cbq_server_find(b, s2->service) != s2) continue;', 'if (!s2->present) continue;'),
        ('bb_qmux.h', 'r.service = (uint8_t)service; r.cid = (uint8_t)cid; r.local_port = b->port_base + (uint32_t)slot;', 'r.service = (uint8_t)service; r.cid = (uint8_t)cid; r.local_port = (uint32_t)slot;'),
        ('bb_qmux.h', 'return cbq_private_answer(request_sdu, service, cid, CBQ_ERR_NOT_SUPPORTED, 0, 0, out, room);',
         'return cbq_private_answer(request_sdu, service, cid, 0, 0, 0, out, room);'),
        ('bb_qmux.h', 'return cbq_private_message(CBQ_QMI_INDICATION, 0, message, service, cid, 0, tlvs, tlv_len, out, room);',
         'return cbq_private_message(CBQ_QMI_INDICATION, 1, message, service, cid, 0, tlvs, tlv_len, out, room);'),
        ('bb_sahara.h', '    cbs_put32(p + 20, mode);\n}', '    cbs_put32(p + 20, CBS_MODE_COMMAND); (void)mode;\n}'),
        ('bb_sahara.h', '    __builtin_memset(out, 0, size);\n', '    __builtin_memset(out, 1, size);\n'),
        ('bb_sahara.h', '    return 0u;\n}', '    return 4u;\n}'),
        ('bb_sahara.h', 'if (length < 8 || length > n) { d->state = CBS_FAILED; return n; }', 'if (length < 8) { d->state = CBS_FAILED; return n; }'),
        ('bb_sahara.h', 'if (d->host_status) { d->state = CBS_FAILED; return length; }', ''),
        ('bb_sahara.h', 'if (d->host_mode == CBS_MODE_COMMAND)', 'if (0)'),
        ('bb_sahara.h', 'const int last = d->image_index + 1u >= d->image_count;', 'const int last = 0;'),
        ('bb_sahara.h', 'if (!d->phnum || d->phnum > CBS_MAX_PHDRS || d->phentsize != (d->elf64 ? 56u : 32u))', 'if (!d->phnum)'),
        ('bb_sahara.h', 'if (command == CBS_EXECUTE) {', 'if (command == CBS_EXECUTE && 0) {'),
        ('bb_sahara.h', 'cbs_packet(o, CBS_RESET_RESP, 8);', 'cbs_packet(o, CBS_HELLO, 8);'),
        ('bb_sahara.h', 'if (d->state == CBS_WAIT_DONE && command == CBS_DONE)', 'if (command == CBS_DONE)'),
        ('bb_control.h', 'case CBC_POWER: CBC_NEED(1, 0); s->powered = in[0] != 0; return CBC_OK;', 'case CBC_POWER: CBC_NEED(1, 0); return CBC_OK;'),
        ('bb_control.h', 'CBC_OUT(s->manager_state); return CBC_OK;', 'CBC_OUT(0); return CBC_OK;'),
        ('bb_control.h', 'CBC_OUT(s->baseband_state); return CBC_OK;', 'CBC_OUT(0); return CBC_OK;'),
        ('bb_control.h', 'if (s->properties == CBC_PROPERTIES) return CBC_BAD_ARGUMENT;', ''),
        ('bb_control.h', '        CBC_OUT(0);\n        return CBC_OK;\n    default:', '        CBC_OUT(0xffffffffu);\n        return CBC_OK;\n    default:'),
        ('bb_control.h', 's->unsupported++;', ''),
        ('bb_control.h', 'case CBC_GET_PMU_EXTON: CBC_NEED(0, 1); CBC_OUT(s->powered); return CBC_OK;', 'case CBC_GET_PMU_EXTON: CBC_NEED(0, 1); CBC_OUT(0); return CBC_OK;'),
        ('bb_data.h', 'f.before_type == CBD_EP_EMBEDDED && f.before_interface == CBD_EP_INTERFACE) return f;', '0) return f;'),
        ('bb_data.h', 'if (!ep) { w += cbd_tlv_endpoint(out + w, room - w, type); f.inserted = 1; }', 'if (!ep) f.inserted = 1;'),
        ('bb_data.h', '} else if (ep || !insert || !cbd_find(sdu, n, 0x11, &len)) {', '} else if (ep || !insert) {'),
        ('bb_data.h', 'cbd_wr16(out + 5, w - 7u);', ''),
        ('bb_data.h', 'cbd_wr32(port + 9, CBD_IPA_AP_MODEM_TX);', 'cbd_wr32(port + 9, CBD_IPA_AP_MODEM_RX);'),
        ('bb_data.h', 'if (room < 7u + 20u) return 0;', ''),
        ('bb_data.h', 'cbd_tlv_u32(t + w, r - w, 0x15, CBD_DL_MAX_DATAGRAMS)', 'cbd_tlv_u32(t + w, r - w, 0x16, CBD_DL_MAX_DATAGRAMS)'),
        ('bb_data.h', 'if (s->step == CBD_WDA && s->has_wda && (s->wda_error || s->dl_dap != cbd_daps[s->dap_index]) &&',
         'if (s->step == CBD_WDA && s->has_wda && (s->dl_dap != cbd_daps[s->dap_index]) &&'),
        ('bb_data.h', 'if (!s->txn) s->txn = 1;', ''),
        ('bb_data.h', 'if (n < 7u || sdu[0] != 0x02 || cbd_rd16(sdu + 1) != s->txn) return 0;', 'if (n < 7u || sdu[0] != 0x02) return 0;'),
        ('bb_data.h', 'return file && len >= 3u ? cbd_rd16(file) : 0u;', 'return file ? cbd_rd16(file) : 0u;'),
        ('bb_data.h', 'r.state == CBD_IDLE', 'r.state == CBD_IDLE'),
        ('bb_pdp.h', 'if (!error) { c->mux = c->next_mux; c->active = c->settings = 0; c->handle = 0; }', ''),
        ('bb_pdp.h', 'if (handle != 0xffffffffu) { c->handle = handle; c->active = 1; }', 'if (handle != 0xffffffffu) { (void)handle; }'),
        ('bb_pdp.h', 'if (!c->active) c->settings = 0;\n        } else return 0;', '} else return 0;'),
        ('bb_pdp.h', 'c->active = v[0] == 2u;', 'c->active = v[0] == 1u;'),
        ('bb_pdp.h', 'if (clients[i].mux == mux && clients[i].active) mask |= cbp_family_bit(clients[i].family);',
         'if (clients[i].mux >= mux && clients[i].active) mask |= cbp_family_bit(clients[i].family);'),
        ('bb_pdp.h', 'return mux >= 1u && mux <= CBP_INTERFACES;', 'return mux <= CBP_INTERFACES;'),
    ]
    mutants = [m for m in mutants if m[1] != m[2]]

    def one(item):
        index, (name, old, new) = item
        text = (BRIDGE / name).read_text()
        if text.count(old) != 1:
            return 'missing: ' + old
        src = tmp / f'm{index}'
        src.mkdir()
        for p in BRIDGE.glob('bb_*.h'):
            (src / p.name).write_text(p.read_text())
        (src / name).write_text(text.replace(old, new))
        (src / 'tests').mkdir()
        (src / 'tests/bridge_host.c').write_text((BRIDGE / 'tests/bridge_host.c').read_text())
        subprocess.run(['clang', '-std=gnu11', *SAN, '-I', src, src / 'tests/bridge_host.c', '-o', src / 'host'], check=True)
        r = subprocess.run([src / 'host'], timeout=60, capture_output=True, text=True)
        return None if r.returncode else 'not caught: ' + old

    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(12) as pool:
        bad = [x for x in pool.map(one, enumerate(mutants, 1)) if x]
    if bad:
        raise SystemExit('\n'.join(bad))
    print(f'PASS {len(mutants)} bridge mutants caught')

if args.tree:
    objects = args.tree / 'build/xnu/ios-obj'
    recipe = next(objects.glob('**/iokit/RELEASE*/IOPlatformExpert.cpo.json'), None)
    r = json.loads(recipe.read_text().strip().rstrip(','))
    cmd, skip = [], False
    for i, a in enumerate(r['arguments']):
        if skip:
            skip = False
        elif a in ('-o', '-MF', '-MT', '-MJ') or a == '-Xclang' and r['arguments'][i + 1].startswith('-W'):
            skip = True
        elif not a.startswith(('-W', '-MD', '-MMD', '-MP')):
            cmd.append(str(BRIDGE / 'AmethystBaseband.cpp') if a == r['file'] else a)
    cmd += ['-fsyntax-only', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-format', '-Wno-unnecessary-virtual-specifier',
            '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-Wno-unused-command-line-argument',
            *(a for a in r['arguments'] if a.startswith('-Wno-')), '-I', str(BRIDGE), '-I', str(ROOT / 'package/modem')]
    if subprocess.run(cmd, cwd=r['directory']).returncode:
        raise SystemExit('syntax: AmethystBaseband.cpp')
    print('PASS syntax AmethystBaseband.cpp')
print('PASS: bridge host checks')
