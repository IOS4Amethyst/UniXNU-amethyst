#!/usr/bin/env python3
"""Host test of the [frame pacing] row: the code is cut out of package/LegacyDisplayProbe.cpp and fed with a fake clock."""
from pathlib import Path
import subprocess, tempfile

source = (Path(__file__).resolve().parents[1] / 'package/LegacyDisplayProbe.cpp').read_text()
begin = source.index('struct SwapEvent {')
code = source[begin:source.index('extern "C" unsigned native_legacy_swap_timeline', begin)]
test = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
static uint64_t now=1000000;static uint64_t probeNowUs(){return now;}
''' + code + r'''
static int bad;
#define HAS(t) do{if(!strstr(row,t)){printf("FAIL line %d: no \"%s\" in %s\n",__LINE__,t,row);++bad;}}while(0)
int main() {
    char row[640];
    if(native_legacy_frame_pacing(row,sizeof row) || row[0])++bad;   // nothing shown yet
    // 100 frames: submitted 6 ms after the last one retired, held 2 ms, shown after 4 ms, so 12 ms apart.
    for(int i=0;i<100;++i){now+=6000;native_legacy_swap_stage(0);now+=2000;native_legacy_swap_stage(1);now+=4000;native_legacy_swap_stage(2);}
    native_legacy_frame_pacing(row,sizeof row);
    HAS("gap ms <=17:99 <=25:0");HAS("idle:0 | held mean=2000us max=2000us, show mean=4000us max=4000us, empty mean=6000us max=6000us | copy ms <=17:100");
    // An idle screen counts as idle only.
    now+=3000000;native_legacy_swap_stage(0);now+=9000;native_legacy_swap_stage(1);now+=1000;native_legacy_swap_stage(2);
    native_legacy_frame_pacing(row,sizeof row);HAS("idle:1 | held mean=2000us max=2000us");
    // The next frame is submitted while this one is still held: it was never waited for.
    native_legacy_swap_stage(0);now+=1000;native_legacy_swap_stage(0);now+=1000;native_legacy_swap_stage(1);now+=4000;native_legacy_swap_stage(2);
    now+=1000;native_legacy_swap_stage(1);now+=4000;native_legacy_swap_stage(2);
    native_legacy_frame_pacing(row,sizeof row);HAS("held mean=2039us max=6000us");HAS("empty mean=5881us max=6000us");
    if(!native_legacy_frame_pacing(row,40) || strlen(row)>39)++bad;   // a short buffer is cut, not overrun
    if(!bad)puts("frame pacing ok");
    return bad!=0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    file = Path(folder) / 'pacing.cpp'
    file.write_text(test)
    subprocess.run(['clang++', '-std=c++20', '-Wall', '-Wextra', '-Wno-parentheses', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    file, '-o', Path(folder) / 'pacing'], check=True)
    subprocess.run([Path(folder) / 'pacing'], check=True)
