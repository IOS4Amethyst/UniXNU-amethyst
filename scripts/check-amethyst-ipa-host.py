#!/usr/bin/env python3
"""Host checks for the IPA v5.2 driver (package/modem/ipa): builds tests/ipa_host.c with ASan and UBSan and runs it; then repeats it with one
constant changed at a time and expects each of those to fail; refuses storage calls and partition names in the sources; with --refs DIR
(holding x-omnipha and modules) also compares the constants with Linux and dataipa."""
import argparse
import re
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
IPA, WIFI = ROOT / 'package/modem/ipa', ROOT / 'package/wifi'
SOURCES = ['tests/ipa_host.c', 'IpaCore.c', 'AmethystIpaSmmu.c', 'AmethystIpaFirmware.c', 'upstream/ArmSmmu4K.c', 'upstream/ArmSmmu4KContext.c',
           'upstream/ArmSmmu4KProgram.c']
FORBIDDEN = r'(?i)modemst|\bfsg\b|\bfsc\b|persist|rmtfs|vnode|vn_rdwr|VNOP_|IOStorage|IOMedia|native_ufs|native_ram_block|fastboot'
# file, text, replacement
MUTANTS = [('IpaCore.c', 'int s = a->stage + 1;', 'int s = AipaSmmu;'), ('IpaCore.c', 'i < sizeof b && i < n;', 'i < sizeof b;'),
           ('IpaCore.c', 'if (a->rx_bad < AipaBadFrames)', 'if (1)'), ('IpaCore.c', 'if (n == 4 && !(p[0] | p[1] | p[2] | p[3]))', 'if (n >= 4 && !p[0])'), ('IpaCore.c', '{ ++a->rx_empty; return; }', '{ ++a->rx_empty; }'), ('IpaCore.c', 'n < 4 ? AipaBadTail : AipaBadHeader', 'AipaBadHeader')] + [
    ('AmethystIpaV52.h', f'#define {name} {old}', f'#define {name} {new}') for name, old, new in [
        ('AIPA_COMP_CFG', '0x2cu', '0x48u'), ('AIPA_ROUTE', '0x38u', '0x54u'), ('AIPA_SHARED_MEM', '0x40u', '0x5cu'),
        ('AIPA_QSB_WRITES', '0x54u', '0x70u'), ('AIPA_QSB_READS', '0x58u', '0x74u'), ('AIPA_QSB_LIMIT', '13u', '12u'),
        ('AIPA_IMEM', '0x14683000u', '0x14688000u'), ('AIPA_SID_AP', '0x4a0u', '0x4a2u'), ('AIPA_EP_CMD_TX', '9u', '14u'),
        ('AIPA_EP_LAN_RX', '11u', '16u'), ('AIPA_EP_WAN_RX', '18u', '24u'), ('AIPA_CH_WAN_TX', '5u', '11u'), ('AIPA_CH_CMD_TX', '6u', '12u'),
        ('AIPA_CH_WAN_RX', '9u', '1u'), ('AIPA_FILTER_COUNT', '5u', '8u'), ('AIPA_WAN_FILTER_INDEX', '1u', '2u'),
        ('AIPA_V4_FILTER_HASH', '0x288u', '0x1288u'), ('AIPA_V4_FILTER', '0x308u', '0x310u'), ('AIPA_V6_ROUTE', '0x668u', '0x660u'),
        ('AIPA_HEADER', '0x708u', '0x700u'), ('AIPA_PROC_CTX', '0xb40u', '0xb48u'), ('AIPA_QUOTA', '0x1868u', '0x1870u'),
        ('AIPA_FNR', '0x1cd0u', '0x2cd0u'), ('AIPA_DROP', '0x2870u', '0x3870u'), ('AIPA_MODEM', '0x2898u', '0x28a0u'),
        ('AIPA_MODEM_SIZE', '0xd48u', '0xd50u'), ('AIPA_PDN', '0x3ee8u', '0x3ef0u'), ('AIPA_SRAM_END', '0x3fe8u', '0x5000u'),
        ('AIPA_PROC_CTX_BASE', '0x478u', '0x47cu')]
] + [
    ('AmethystIpaV52.h', '(1u << 5) | (1u << 7)', '(1u << 6) | (1u << 7)'),
    ('AmethystIpaV52.h', '14u | (1u << 7) | ', ''),
    ('AmethystIpaV52.h', 'AIPA_RSRC(0, 0, 23, 23)', 'AIPA_RSRC(23, 23, 0, 0)'),
    ('AmethystIpaV52.h', 'AIPA_V6_ROUTE_HASH, AIPA_V6_ROUTE, AIPA_HEADER', 'AIPA_V6_ROUTE_HASH, AIPA_V6_ROUTE, AIPA_FNR, AIPA_HEADER'),
    ('AmethystIpaTables.h', '((uint64_t)AIPA_IOVA + AIPA_AT_ZERO)', '((uint64_t)0x10001)'),
    ('AmethystIpaTables.h', 'size << 28', 'size << 24'),
    ('AmethystIpaTables.h', '= 0x30600;', '= 0x20600;'),
    ('AmethystIpaSmmu.h', 'AIPA_SMMU_RESERVED_TOP 8u', 'AIPA_SMMU_RESERVED_TOP 0u'),
    ('AmethystIpaSmmu.c', '& ~(smr >> 16)', ''),
    ('AmethystIpaSmmu.c', 'end = (smem_pa + AIPA_SMEM_SIZE + 4095u)', 'end = (smem_pa + AIPA_SMEM_SIZE + 0x100000u)'),
    ('IpaCore.c', '{ 1, 0x38, 1 }', '{ 1, 0x38, 0 }'),
    ('IpaCore.c', 'n % (AIPA_RING_BYTES / 16)', 'n % 512'),
    ('IpaCore.c', 'length > n - 4', 'length > n + 65536'),
    ('AmethystIpaFirmware.h', '0x9ea90000ull', '0x9ea80000ull'),
]


def build(tree, out):
    return subprocess.run(['nice', '-n', '10', 'clang', '-std=gnu11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-const-variable',
                           '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', tree, '-I', WIFI,
                           *(tree / s for s in SOURCES), WIFI / 'QcomMdt.c', '-o', out], capture_output=True, text=True)


def number(text, pattern):
    found = re.search(pattern, text, re.S)
    if not found:
        raise SystemExit(f'reference pattern not found: {pattern}')
    return int(found.group(1), 0)


def compare(refs):
    header = (IPA / 'AmethystIpaV52.h').read_text()
    core = (IPA / 'IpaCore.c').read_text()
    linux = refs / 'x-omnipha/drivers/net/ipa'
    regs, data, gsi = ((linux / p).read_text() for p in ('reg/ipa_reg-v5.0.c', 'data/ipa_data-v5.2.c', 'reg/gsi_reg-v5.0.c'))
    vendor = refs / 'modules/qcom/opensource/dataipa/drivers/platform/msm/ipa/ipa_v3'
    hal, utils = (vendor / 'ipahal/ipahal_reg.c').read_text(), (vendor / 'ipa_utils.c').read_text()
    count = 0

    def same(name, value, source):
        nonlocal count
        mine = number(header, rf'#define {name} (0x[0-9a-f]+|\d+)u')
        if mine != value:
            raise SystemExit(f'{name}: {mine:#x} here, {value:#x} in {source}')
        count += 1
    for name, reg, vreg in [('AIPA_COMP_CFG', 'COMP_CFG', 'IPA_COMP_CFG'), ('AIPA_ROUTE', 'ROUTE', 'IPA_ROUTE'), ('AIPA_SHARED_MEM', 'SHARED_MEM_SIZE', 'IPA_SHARED_MEM_SIZE'),
                            ('AIPA_QSB_WRITES', 'QSB_MAX_WRITES', 'IPA_QSB_MAX_WRITES'), ('AIPA_QSB_READS', 'QSB_MAX_READS', 'IPA_QSB_MAX_READS'),
                            ('AIPA_CACHE_FLUSH', 'FILT_ROUT_CACHE_FLUSH', None), ('AIPA_PROC_CTX_BASE', 'LOCAL_PKT_PROC_CNTXT', None),
                            ('AIPA_IDLE_CFG', 'IDLE_INDICATION_CFG', None), ('AIPA_TIMESTAMP', 'TIMERS_XO_CLK_DIV_CFG|QTIME_TIMESTAMP_CFG', None)]:
        if '|' in reg:
            reg = 'QTIME_TIMESTAMP_CFG'
        same(name, number(regs, rf'REG(?:_FIELDS)?\({reg}, \w+,\s*(0x[0-9a-f]+)'), 'Linux')
        if vreg:
            same(name, number(hal, rf'\[IPA_HW_v5_0\]\[{vreg}\] = \{{[^}}]*?(0x[0-9a-fA-F]+)'), 'dataipa')
    for name, client, vendor_client in [('WAN_TX', 'AP_MODEM_TX', 'APPS_WAN_PROD'), ('CMD_TX', 'AP_COMMAND_TX', 'APPS_CMD_PROD'),
                                        ('LAN_RX', 'AP_LAN_RX', 'APPS_LAN_CONS'), ('WAN_RX', 'AP_MODEM_RX', 'APPS_WAN_CONS')]:
        block = rf'\[IPA_ENDPOINT_{client}\] = \{{.*?'
        same('AIPA_CH_' + name, number(data, block + r'channel_id\s*= (\d+)'), 'Linux')
        same('AIPA_EP_' + name, number(data, block + r'endpoint_id\s*= (\d+)'), 'Linux')
        found = re.search(rf'\[IPA_5_2\]\[IPA_CLIENT_{vendor_client}\] = \{{.*?\{{ *(\d+), *(\d+),', utils, re.S)
        same('AIPA_EP_' + name, int(found[1]), 'dataipa')
        same('AIPA_CH_' + name, int(found[2]), 'dataipa')
    for name, region in [('AIPA_V4_FILTER_HASH', 'V4_FILTER_HASHED'), ('AIPA_V4_FILTER', 'V4_FILTER'), ('AIPA_V6_FILTER_HASH', 'V6_FILTER_HASHED'),
                         ('AIPA_V6_FILTER', 'V6_FILTER'), ('AIPA_V4_ROUTE_HASH', 'V4_ROUTE_HASHED'), ('AIPA_V4_ROUTE', 'V4_ROUTE'),
                         ('AIPA_V6_ROUTE_HASH', 'V6_ROUTE_HASHED'), ('AIPA_V6_ROUTE', 'V6_ROUTE'), ('AIPA_HEADER', 'MODEM_HEADER'),
                         ('AIPA_PROC_CTX', 'MODEM_PROC_CTX'), ('AIPA_QUOTA', 'STATS_QUOTA_MODEM'), ('AIPA_FNR', 'STATS_FILTER_ROUTE'),
                         ('AIPA_DROP', 'STATS_DROP'), ('AIPA_MODEM', 'MODEM'), ('AIPA_PDN', 'PDN_CONFIG')]:
        same(name, number(data, rf'IPA_MEM_{region},\s*\.offset\s*= (0x[0-9a-f]+)'), 'Linux')
    part = re.search(r'ipa_5_2_mem_part = \{(.*?)\n\};', utils, re.S)[1]
    for name, field in [('AIPA_V4_FILTER_HASH', 'v4_flt_hash_ofst'), ('AIPA_V4_FILTER', 'v4_flt_nhash_ofst'), ('AIPA_V6_ROUTE', 'v6_rt_nhash_ofst'),
                        ('AIPA_HEADER', 'modem_hdr_ofst'), ('AIPA_PROC_CTX', 'modem_hdr_proc_ctx_ofst'), ('AIPA_MODEM', 'modem_ofst'),
                        ('AIPA_MODEM_SIZE', 'modem_size'), ('AIPA_DROP', 'stats_drop_ofst'), ('AIPA_FNR', 'stats_fnr_ofst'), ('AIPA_SRAM_END', 'end_ofst')]:
        same(name, number(part, rf'\.{field}\s*= (0x[0-9a-fA-F]+)'), 'dataipa')
    guarded = set(re.findall(r'IPA_MEM_(\w+),\s*\.offset\s*= 0x[0-9a-f]+,\s*\.size\s*= 0x[0-9a-f]+,\s*\.canary_count\s*= 2', data))
    mine = re.search(r'aipa_guards\[\] = \{(.*?)\}', header, re.S)[1].count('AIPA_')
    if len(guarded) != mine:
        raise SystemExit(f'{mine} guarded regions here, {len(guarded)} in Linux')
    if number(regs, r'ENDP_INIT_RSRC_GRP, \w+,\s*(0x[0-9a-f]+)') != 0x1038 or '{ 1, 0x38, 1 }' not in core:
        raise SystemExit('ENDP_INIT_RSRC_GRP')
    for text in ('0x00014000 + 0x12000 * GSI_EE_AP', '0x0001c000 + 0x12000 * GSI_EE_AP', '0x00025000 + 0x12000 * GSI_EE_AP'):
        if text not in gsi:
            raise SystemExit(f'gsi_reg-v5.0.c: {text} not found')
    print(f'PASS: {count} constants equal the references')


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--refs', type=Path)
parser.add_argument('--firmware', type=Path, help='directory with the phone\'s ipa_fws.mdt and ipa_fws.bNN')
parser.add_argument('--no-mutants', action='store_true')
options = parser.parse_args()
for path in sorted(p for p in IPA.rglob('*') if p.suffix in ('.c', '.h', '.cpp') and p.parent.name != 'tests'):
    hit = re.search(FORBIDDEN, path.read_text())
    if hit:
        raise SystemExit(f'{path.name}: "{hit.group(0)}": the IPA driver has no business with storage')
kernel = (IPA / 'AmethystIpa.cpp').read_text()
if kernel.count('aipa_start(&') != 2 or '{SmmuTableLock table; (void)aipa_start(&s.core, AipaSmmu);}' not in kernel or kernel.count('aipa_smmu_route'):
    raise SystemExit('the stream-table step must run under SmmuTableLock, and the other steps outside it')
if options.refs:
    compare(options.refs)
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    result = build(IPA, out / 'ipa')
    if result.returncode:
        raise SystemExit(result.stderr)
    subprocess.run([out / 'ipa'], check=True, timeout=300)
    if options.firmware:
        subprocess.run([out / 'ipa', options.firmware.resolve()], check=True, timeout=60)
    def mutant(item):   # in a tree of its own; returns the failure or None
        index, (name, old, new) = item
        tree, program = out / f'tree{index}', out / f'mutant{index}'
        shutil.copytree(IPA, tree)
        text = (tree / name).read_text()
        if text.count(old) < 1:
            raise SystemExit(f'mutant text not found in {name}: {old}')
        (tree / name).write_text(text.replace(old, new, 1))
        result = build(tree, program)
        if result.returncode:
            raise SystemExit(f'mutant does not build: {old}\n{result.stderr[:800]}')
        code = subprocess.run([program], capture_output=True, timeout=300).returncode
        shutil.rmtree(tree)
        program.unlink()
        return f'{name}: {old} -> {new}' if code == 0 else None

    with ThreadPoolExecutor(6) as pool:
        survivors = [s for s in pool.map(mutant, enumerate([] if options.no_mutants else MUTANTS)) if s]
    if survivors:
        raise SystemExit('not caught:\n' + '\n'.join(survivors))
    if not options.no_mutants:
        print(f'PASS: {len(MUTANTS)} mutants caught')
print('PASS: IPA host checks')
