// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which FocalTech touch controller answers on the bus. Amethyst phones carry one of two controllers on the same SPI engine, rails, reset
// and interrupt: Goodix GT9916R or FocalTech FT3683G (BluedMC-Amethyst sm7635-devicetrees, amethyst-sm7635-xiaomi-touch.dtsi). Identity
// only: the FocalTech event path is not written. Register numbers, framing and the 0x5672 id are facts from the phone's Android driver
// (sm7635-modules xiaomi/focaltech_touch, GPL-2.0); no code is taken from it.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { FocalTechRegChipHigh=0xa3, FocalTechRegChipLow=0x9f, FocalTechReadCrc=0xa0, FocalTechPrefix=7,
       FocalTechFrameBytes=FocalTechPrefix+1+2, FocalTechFt3683g=0x5672 };
// One register: address, read+CRC flag, length (big endian), three turnaround bytes, the value, its CRC.
static inline size_t focaltech_read_frame(uint8_t address,uint8_t *tx,size_t capacity) {
    if(!tx || capacity<FocalTechFrameBytes)return 0;
    memset(tx,0,FocalTechFrameBytes);
    tx[0]=address;tx[1]=FocalTechReadCrc;tx[3]=1;
    return FocalTechFrameBytes;
}
static inline uint16_t focaltech_crc(const uint8_t *data,size_t bytes) {
    uint16_t crc=0xffff;
    for(size_t i=0;i<bytes;++i) {
        crc^=data[i];
        for(unsigned bit=0;bit<8;++bit)crc=uint16_t(crc&1?(crc>>1)^0x8408:crc>>1);
    }
    return crc;
}
// The status byte must be clear and the CRC (low byte first) must match: a silent or foreign chip gives neither.
static inline bool focaltech_reply(const uint8_t *rx,size_t bytes,uint8_t *value) {
    if(!rx || !value || bytes!=FocalTechFrameBytes || (rx[3]&0xa0))return false;
    const uint16_t crc=focaltech_crc(rx+FocalTechPrefix,1);
    if(rx[FocalTechPrefix+1]!=uint8_t(crc) || rx[FocalTechPrefix+2]!=uint8_t(crc>>8))return false;
    *value=rx[FocalTechPrefix];
    return true;
}
