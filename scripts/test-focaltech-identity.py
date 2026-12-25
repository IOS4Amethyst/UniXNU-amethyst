#!/usr/bin/env python3
"""Host check of FocalTechIdentity.h: the request frame, the CRC, and replies of silent, foreign and FT3683G chips."""
import pathlib, shutil, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
code = r'''
#include "FocalTechIdentity.h"
#include <cassert>
#include <cstdio>
int main() {
    uint8_t tx[FocalTechFrameBytes], rx[FocalTechFrameBytes] = {}, v = 0x55;
    assert(!focaltech_read_frame(0xa3, tx, sizeof tx - 1) && focaltech_read_frame(0xa3, tx, sizeof tx) == 10);
    const uint8_t want[10] = {0xa3, 0xa0, 0, 1};
    assert(!memcmp(tx, want, 10));
    assert(focaltech_crc((const uint8_t *)"123456789", 9) == 0x6f91);   // CRC-16/MCRF4XX check value: the same polynomial, start, no final xor
    assert(!focaltech_reply(rx, 10, &v) && v == 0x55);                  // silent low
    memset(rx, 0xff, 10); assert(!focaltech_reply(rx, 10, &v));         // silent high
    memset(rx, 0, 10); memcpy(rx, "BERLIN", 6); assert(!focaltech_reply(rx, 10, &v));
    const uint8_t id[2] = {0x56, 0x72}; unsigned got = 0;
    for (uint8_t b : id) {
        memset(rx, 0, 10); rx[7] = b; const uint16_t c = focaltech_crc(&b, 1); rx[8] = uint8_t(c); rx[9] = uint8_t(c >> 8);
        assert(focaltech_reply(rx, 10, &v) && v == b); got = got << 8 | v;
        rx[8] ^= 1; assert(!focaltech_reply(rx, 10, &v)); rx[8] ^= 1;
        rx[3] = 0x80; assert(!focaltech_reply(rx, 10, &v));
        rx[3] = 0; assert(!focaltech_reply(rx, 9, &v));
    }
    assert(got == FocalTechFt3683g); puts("PASS: FocalTech identity");
}
'''
with tempfile.TemporaryDirectory() as d:
    p = pathlib.Path(d) / 't.cpp'; p.write_text(code)
    subprocess.run([shutil.which('clang++'), '-std=c++17', '-Wall', '-Werror', '-fsanitize=address,undefined', '-I', str(root / 'package/touch'), str(p), '-o', d + '/t'], check=True)
    subprocess.run([d + '/t'], check=True)
