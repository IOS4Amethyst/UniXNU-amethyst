#!/usr/bin/env python3
"""Run the display driver's own retirement methods with a fake swap queue: a failed retirement must not stop later frames.

usage: test-gop-retire.py <pinned GopFramebuffer directory>
The pinned source must show the fault and the patched one must not, so the test also proves the patch is needed."""
from pathlib import Path
import shutil, subprocess, sys, tempfile

upstream = Path(sys.argv[1]).resolve()
fixes = sorted((Path(__file__).resolve().parents[1] / 'patches/gop-framebuffer').glob('*.patch'))
assert fixes, 'no display patches'

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>
struct OriginalLegacySwapRequest {};
static unsigned argument;
static void PE_parse_boot_argn(const char *,unsigned *value,unsigned long) {*value=argument;}
static void native_legacy_retirement_observed(void *) {}
struct IOMobileFramebufferLegacy {int completed=0;void completeCurrentSwap() {++completed;}};
struct Display : IOMobileFramebufferLegacy {
    bool transferred=true,activates=true;int kicks=0,removed=0;
    const OriginalLegacySwapRequest *head=nullptr;
    void stat(unsigned) {}
    void note(unsigned,int,const OriginalLegacySwapRequest *) {}
    bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *) {return activates;}
    const OriginalLegacySwapRequest *pendingSwapRequest() {return head;}
    void removeValidated(const OriginalLegacySwapRequest *) {++removed;}
    void kickSwapQueue() {++kicks;}
@METHODS@
};
int main() {
    OriginalLegacySwapRequest gone,next;int bad=0;
    auto expect=[&](const char *name,bool ok) {if(!ok){printf("  FAULT %s\n",name);++bad;}};
    {Display d;argument=0;d.finishTransfer(&gone,true);expect("a normal retirement completes, releases and kicks once",d.completed==1 && !d.transferred && d.kicks==1);}
    {Display d;d.activates=false;d.head=&next;d.finishTransfer(&gone,true);expect("a lost request releases the queue and starts the next frame",!d.transferred && d.kicks==1 && !d.completed && d.removed==1);}
    {Display d;d.activates=false;d.finishTransfer(&gone,true);expect("a lost request with an empty queue releases it without a kick",!d.transferred && !d.kicks);}
    {Display d;d.activates=false;d.head=&gone;d.finishTransfer(&gone,true);expect("the lost request itself is not kicked again",!d.transferred && !d.kicks);}
    {Display d;argument=0;d.head=&next;d.finishTransfer(&gone,false);expect("retirement disabled by boot arguments keeps the latch",d.transferred && !d.kicks && !d.completed);}
    return bad;
}
"""

def run(source, label):
    text = source.read_text()
    start = text.find('    bool retirementEnabled(')
    if start < 0: start = text.index('    bool retireSwap(')
    end = text.index('#if defined(NATIVE_LEGACY_CANCEL_SWAPS)', start)
    with tempfile.TemporaryDirectory() as work:
        code, binary = Path(work) / 't.cpp', Path(work) / 't'
        code.write_text(HARNESS.replace('@METHODS@', text[start:end]))
        subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined', '-o', binary, code], check=True)
        result = subprocess.run([binary], stdout=subprocess.PIPE, text=True)
    print(f'{label}: {result.returncode} fault(s)'); print(result.stdout, end='')
    return result.returncode

with tempfile.TemporaryDirectory() as work:
    copy = Path(work) / 'src'
    shutil.copytree(upstream, copy, ignore=shutil.ignore_patterns('.git'))
    before = run(copy / 'NativeLegacyDisplay.cpp', 'pinned')
    for fix in fixes:
        subprocess.run(['patch', '-p1', '--fuzz=0', '--batch', '--forward', '-i', fix], cwd=copy, check=True, stdout=subprocess.DEVNULL)
    after = run(copy / 'NativeLegacyDisplay.cpp', 'patched')
if before != 3 or after != 0:
    raise SystemExit('FAIL')
print('PASS: the pinned source stops after a failed retirement, the patched one does not')
