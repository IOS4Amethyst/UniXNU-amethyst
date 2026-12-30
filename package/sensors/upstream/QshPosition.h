#ifndef FUXI_QSH_POSITION_H
#define FUXI_QSH_POSITION_H
#include "SensorsPb.h"
/* Position event 1024. Keep coordinates private. Units require a live fix. */
typedef struct {
    uint64_t utc;
    int32_t lat, lon;
    uint32_t present, values[8];
} QshPosition;
static int qsh_position_decode(const uint8_t *data, uint32_t len, QshPosition *out)
{
    if (!data || !len || !out) return -1;
    SpbIn in;
    QshPosition pos = {0};
    uint32_t tag, wire;
    int next;
    spb_in(&in,data,len);
    while ((next=spb_next(&in,&tag,&wire))>0) {
        if (tag>11) {
            if (spb_skip(&in,wire)) return -1;
            continue;
        }
        if (!tag || (pos.present & (1u<<tag))) return -1;
        pos.present |= 1u<<tag;
        if (tag==1) {
            if (spb_varint_value(&in,wire,&pos.utc)) return -1;
        } else if (tag<=3) {
            uint64_t n;
            if (spb_varint_value(&in,wire,&n) || n>UINT32_MAX) return -1;
            int32_t v=(int32_t)(n>>1) ^ -(int32_t)(n&1);
            if (tag==2) pos.lat=v; else pos.lon=v;
        } else if (spb_fixed32_value(&in,wire,&pos.values[tag-4])) return -1;
    }
    if (next<0 || !pos.utc || (pos.present & 14)!=14) return -1;
    *out=pos;
    return 0;
}
#endif
