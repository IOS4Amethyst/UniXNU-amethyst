#!/usr/bin/env python3
"""Host checks for the amethyst USB log gadget (package/usb): builds package/usb/tests/usb_host.c with ASan and UBSan and runs it.

With --refs <dir holding dt/ and kernel files> it also compares the board values with the stock device tree and drivers: the directory
must have qcom/volcano-usb.dtsi and qcom/amethyst-sm7635.dtsi (--refs) and phy-msm-snps-eusb2.c, gcc-volcano.c (--kernel)."""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
USB, WIFI = ROOT / 'package/usb', ROOT / 'package/wifi'


def need(ok, what):
    if not ok:
        sys.exit(f'source check failed: {what}')


def check_refs(refs, kernel):
    usb = (Path(refs) / 'volcano-usb.dtsi').read_text()
    board = (Path(refs) / 'amethyst-sm7635.dtsi').read_text()
    ours, code = (USB / 'UsbHw.h').read_text(), (USB / 'UsbHw.c').read_text()
    need('reg = <0xa600000 0x100000>' in usb and 'USB_CTL_PA 0x0a600000ull' in ours, 'controller base')
    need('iommus = <&apps_smmu 0x040 0x0>' in usb and 'USB_SID 0x40u' in ours, 'SMMU stream')
    need('reg = <0x88e3000 0x154>' in usb and 'USB_PHY_PA 0x088e3000ull' in ours, 'PHY base')
    need('qcom,core-clk-rate-hs = <66666667>' in usb, 'high speed core clock')
    table = re.search(r'repeater_tune\[12\] = \{([^}]*)\}', code).group(1)
    tune = [int(v, 0) for v in table.split(',')]
    seqs = re.findall(r'param-override-seq\s*=\s*([^;]*);', board)
    pairs = [[int(v, 0) for v in re.findall(r'0x[0-9a-fA-F]+', s)] for s in seqs]
    stock = [dict(zip(p[1::2], p[0::2])) for p in pairs]
    need(any(all(s.get(0x50 + i) == v for i, v in enumerate(tune)) for s in stock), f'repeater tuning {stock}')
    if kernel:
        gcc = (Path(kernel) / 'gcc-volcano.c').read_text()
        for name, reg in (('gcc_usb30_prim_master_clk', 0x39018), ('gcc_usb30_prim_sleep_clk', 0x39024),
                          ('gcc_usb30_prim_mock_utmi_clk', 0x39028), ('gcc_cfg_noc_usb3_prim_axi_clk', 0x3908c),
                          ('gcc_aggre_usb3_prim_axi_clk', 0x39090)):
            m = re.search(r'clk_branch ' + name + r' = \{.*?enable_reg = (0x[0-9a-f]+)', gcc, re.S)
            need(m and int(m.group(1), 16) == reg, name)
        need(re.search(r'F\(66666667, P_GCC_GPLL0_OUT_EVEN, 4\.5, 0, 0\)', gcc), '66.67 MHz table entry')
        need(re.search(r'\[GCC_USB30_PRIM_BCR\] = \{ 0x39000', gcc) and re.search(r'\[GCC_QUSB2PHY_PRIM_BCR\] = \{ 0x12000', gcc), 'resets')
    print('stock values match')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--refs')
    parser.add_argument('--kernel')
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'usb_host'
        subprocess.run([args.cc, '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-I{USB}', f'-I{WIFI}', str(USB / 'tests/usb_host.c'), str(USB / 'UsbHw.c'),
                        str(USB / 'UsbGadget.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=120)
    if args.refs:
        check_refs(args.refs, args.kernel)


if __name__ == '__main__':
    main()
