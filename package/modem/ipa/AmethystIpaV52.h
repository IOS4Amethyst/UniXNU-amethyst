/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* IPA v5.2 (SM7635 "volcano"/"milos", dataipa hw-ver 23) constants. Forked from the sdx70 port's QcomIpaV55.h.
 * Sources, checked by scripts/check-amethyst-ipa-host.py when the trees are present:
 *   D  dataipa ipa_v3 (IPA_5_2 tables; registers fall back to IPA_HW_v5_0 because v5_2 has no entries of its own)
 *   L  Linux drivers/net/ipa data/ipa_data-v5.2.c, reg/ipa_reg-v5.0.c, reg/gsi_reg-v5.0.c (facts only)
 *   T  techpack/data/volcano-ipa.dtsi, qcom/msm-arm-smmu-volcano.dtsi, qcom/volcano-reserved-memory.dtsi */
#ifndef AMETHYST_IPA_V52_H
#define AMETHYST_IPA_V52_H
#include <stddef.h>
#include <stdint.h>

/* Windows. ipa_base 0x3e00000 + cfg offset 0x140000 (T:24-31), SRAM L milos.dtsi:1989, GSI T:26. */
#define AIPA_REG_BASE 0x03f40000ull
#define AIPA_REG_SIZE 0x10000u
#define AIPA_SRAM_WINDOW 0x5000u /* follows the registers, at 0x3f50000 */
#define AIPA_GSI_BASE 0x03e04000ull
#define AIPA_GSI_SIZE 0xfc000u
#define AIPA_SMMU_BASE 0x15000000ull
#define AIPA_SMMU_SIZE 0x100000u
#define AIPA_IMEM 0x14683000u /* T:125-127 (v5.5: 0x14688000) */
#define AIPA_IMEM_SIZE 0x2000u
#define AIPA_SMEM_BASE 0x81d00000u
#define AIPA_SMEM_WINDOW 0x200000u
#define AIPA_SMEM_ITEM 497u
#define AIPA_SMEM_SIZE 0xb000u /* T:130 */
#define AIPA_SID_AP 0x4a0u     /* T:123 */
#define AIPA_IOVA 0x20000000u  /* T:124 */
/* RPMh IP0: commit, valid, lowest step. What Linux clk-rpmh sends before a rate is set, and the sdx70 port's value (QcomRpmh.h:53). */
#define AIPA_CLOCK_ON 0x60000001u
#define AIPA_CLOCK_OFF 0x40000000u

/* Endpoints and GSI channels: D ipa_utils.c:5240-5372, L ipa_data-v5.2.c:57-172. */
#define AIPA_EP_WAN_TX 2u
#define AIPA_EP_CMD_TX 9u
#define AIPA_EP_LAN_RX 11u
#define AIPA_EP_WAN_RX 18u
#define AIPA_CH_WAN_TX 5u
#define AIPA_CH_CMD_TX 6u
#define AIPA_CH_LAN_RX 7u
#define AIPA_CH_WAN_RX 9u
/* The pipes of D ipa_utils.c:8389-8421 on v5.2: USB 0, APPS_WAN 2, WLAN2 5, Q6_WAN 7, Q6_DL_NLO 10. */
#define AIPA_FILTER_PIPES ((1u << 0) | (1u << 2) | (1u << 5) | (1u << 7) | (1u << 10))
#define AIPA_FILTER_COUNT 5u
#define AIPA_WAN_FILTER_INDEX 1u /* pipe 2 is the second set bit */
#define AIPA_ROUTE_COUNT 19u
#define AIPA_MODEM_ROUTES 11u
#define AIPA_CMD_MODE ((AIPA_EP_LAN_RX << 4) | 3u) /* DMA mode to LAN RX: 0xb3 */

/* Registers: L ipa_reg-v5.0.c. The first block is where v5.0/v5.2 and v5.5 differ. */
#define AIPA_COMP_CFG 0x2cu
#define AIPA_ROUTE 0x38u
#define AIPA_SHARED_MEM 0x40u
#define AIPA_QSB_WRITES 0x54u
#define AIPA_QSB_READS 0x58u
#define AIPA_FLAVOR_0 0x0u
#define AIPA_CACHE_FLUSH 0x404u
#define AIPA_PROC_CTX_BASE 0x478u
#define AIPA_IDLE_CFG 0x4a8u
#define AIPA_TIMESTAMP 0x4acu
#define AIPA_DIVIDER 0x4b0u
#define AIPA_GRANULARITY 0x4b4u
#define AIPA_SRC_RSRC 0x500u
#define AIPA_DST_RSRC 0x600u
#define AIPA_ENDP(ep) (0x1000u + 0x80u * (ep))

#define AIPA_COMP_GSI_INORDER_DIS 0x180u
#define AIPA_IDLE_THRESHOLD 256u
#define AIPA_ROUTE_DEFAULT ((AIPA_EP_LAN_RX << 8) | AIPA_EP_LAN_RX)
#define AIPA_QSB_LIMIT 13u /* DDR 13 writes, 13 reads, 0 beats, no PCIe: D ipa_utils.c:1071, L data:47-53 */
/* v5.2 still has the DPL fields (LSB 4:0, SEL bit 7) that v5.5 dropped; DPL uses the tag shift. */
#define AIPA_TIMESTAMP_VALUE (14u | (1u << 7) | (14u << 8) | (24u << 16))
#define AIPA_GRANULARITY_VALUE (3u | (4u << 3) | (5u << 6) | (5u << 9))
#define AIPA_XO_DIVISOR 191u

/* Resource limits, groups 0-3 only: D ipa_utils.c:610-622, 804-813; L data:177-264. */
#define AIPA_RSRC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
static const uint32_t aipa_src_rsrc[5][2] = {
    { AIPA_RSRC(1, 7, 1, 7),     AIPA_RSRC(0, 5, 0, 0) },   /* packet contexts: UL, DL | URLLC */
    { AIPA_RSRC(8, 8, 8, 8),     AIPA_RSRC(8, 8, 0, 0) },   /* descriptor lists */
    { AIPA_RSRC(10, 10, 12, 12), AIPA_RSRC(12, 12, 0, 0) }, /* descriptor buffers */
    { AIPA_RSRC(0, 63, 0, 63),   AIPA_RSRC(0, 63, 0, 0) },  /* HPS DMA */
    { AIPA_RSRC(15, 15, 15, 15), AIPA_RSRC(12, 12, 0, 0) }, /* ACK entries */
};
static const uint32_t aipa_dst_rsrc[3][2] = {
    { AIPA_RSRC(3, 3, 3, 3),   AIPA_RSRC(0, 0, 23, 23) },   /* data sectors: UL, DL | unused, DRB_IP */
    { AIPA_RSRC(1, 2, 1, 2),   0u },                        /* DPS DMA */
    { AIPA_RSRC(1, 63, 1, 63), 0u },                        /* ULSO segments */
};

/* SRAM: D ipa_utils.c:6724-6817, L data:277-410. */
#define AIPA_V4_FILTER_HASH 0x288u
#define AIPA_V4_FILTER 0x308u
#define AIPA_V6_FILTER_HASH 0x388u
#define AIPA_V6_FILTER 0x408u
#define AIPA_V4_ROUTE_HASH 0x488u
#define AIPA_V4_ROUTE 0x528u
#define AIPA_V6_ROUTE_HASH 0x5c8u
#define AIPA_V6_ROUTE 0x668u
#define AIPA_HEADER 0x708u
#define AIPA_HEADER_MODEM_SIZE 0x240u
#define AIPA_HEADER_SIZE 0x420u /* modem 0x240 + AP 0x1e0 */
#define AIPA_PROC_CTX 0xb40u
#define AIPA_PROC_CTX_MODEM_SIZE 0xb20u
#define AIPA_PROC_CTX_SIZE 0xd20u /* modem 0xb20 + AP 0x200 */
#define AIPA_QUOTA 0x1868u
#define AIPA_QUOTA_SIZE 0x60u
#define AIPA_FNR 0x1cd0u
#define AIPA_FNR_SIZE 0xba0u
#define AIPA_FNR_Q6_FIRST 128u /* D ipa_i.h:98-101 */
#define AIPA_FNR_Q6_COUNT 52u
#define AIPA_DROP 0x2870u
#define AIPA_DROP_SIZE 0x20u
#define AIPA_MODEM 0x2898u
#define AIPA_MODEM_SIZE 0xd48u
#define AIPA_PDN 0x3ee8u
#define AIPA_SRAM_END 0x3fe8u

/* FLAVOR_0 bits 7:0 are the pipe count: endpoint 18 has to exist. SHARED_MEM_SIZE: size 15:0 and base 31:16 in 8-byte units. The layout ends at 0x3fe8, so v5.5's
 * "at least 0x5000" does not apply. A non-zero base would shift every offset (Linux and dataipa add it); nothing here was tested
 * with one, so it is refused. */
static inline int aipa_hw_valid(uint32_t flavor, uint32_t shared)
{
    const uint32_t bytes = (shared & 0xffffu) * 8u;
    return flavor && flavor != UINT32_MAX && (flavor & 0xffu) > AIPA_EP_WAN_RX && !(shared >> 16) &&
           bytes >= AIPA_SRAM_END;
}

/* Regions with two canary words before them. STATS_FILTER_ROUTE has none on v5.2 (L data: canary_count 0): the word before it
 * belongs to the tethering statistics. */
static const uint16_t aipa_guards[] = {
    AIPA_V4_FILTER_HASH, AIPA_V4_FILTER, AIPA_V6_FILTER_HASH, AIPA_V6_FILTER, AIPA_V4_ROUTE_HASH, AIPA_V4_ROUTE,
    AIPA_V6_ROUTE_HASH, AIPA_V6_ROUTE, AIPA_HEADER, AIPA_PROC_CTX, AIPA_QUOTA, AIPA_MODEM, AIPA_PDN,
};
#define AIPA_GUARDS (sizeof(aipa_guards) / sizeof(aipa_guards[0]))
#define AIPA_GUARD_WORD 0xdeadbeefu

/* GSI, execution environment 0 (AP): L gsi_reg-v5.0.c, the same file for v5.0, v5.2 and v5.5. */
enum {
    AgStatus = 0x25000, AgChCmd = 0x25008, AgEvCmd = 0x25010, AgChannels = 0x25040, AgEvents = 0x25050,
    AgTypeMask = 0x25088, AgChIrq = 0x25090, AgChMask = 0x25094, AgChClear = 0x25098, AgEvIrq = 0x2509c, AgEvMask = 0x250a0,
    AgEvClear = 0x250a4, AgGlobIrq = 0x25200, AgErrorLog = 0x25240,
};
#define AIPA_CH_CTX(ch) (0x14000u + 0x80u * (ch))
#define AIPA_EV_CTX(ev) (0x1c000u + 0x80u * (ev))
#define AIPA_CH_DB(ch) (0x24000u + 8u * (ch))
#define AIPA_EV_DB(ev) (0x24800u + 8u * (ev))
#define AIPA_RING_BYTES 4096u

enum { AipaCmdTx, AipaLanRx, AipaWanTx, AipaWanRx, AipaRings };
struct aipa_ring {
    uint32_t channel, endpoint, event, tx;
    uint32_t transfer_base, event_base; /* device addresses */
    uint32_t transfer[4], completion[4];
    uint32_t qos;
};
static inline int aipa_ring(struct aipa_ring *r, unsigned index, unsigned channels, unsigned events)
{
    static const uint8_t map[AipaRings][3] = {
        { AIPA_CH_CMD_TX, AIPA_EP_CMD_TX, 1 }, { AIPA_CH_LAN_RX, AIPA_EP_LAN_RX, 0 },
        { AIPA_CH_WAN_TX, AIPA_EP_WAN_TX, 1 }, { AIPA_CH_WAN_RX, AIPA_EP_WAN_RX, 0 },
    };
    if (!r || index >= AipaRings || channels > 32u || events > 32u || channels <= map[index][0] || events <= index) return -1;
    r->channel = map[index][0];
    r->endpoint = map[index][1];
    r->event = index;
    r->tx = map[index][2];
    r->transfer_base = AIPA_IOVA + 0x2000u * index;
    r->event_base = r->transfer_base + AIPA_RING_BYTES;
    r->transfer[0] = 0x10000002u | r->tx << 7;
    r->transfer[1] = index << 24 | AIPA_RING_BYTES;
    r->transfer[2] = r->transfer_base;
    r->transfer[3] = 0;
    r->completion[0] = 0x10000082u;
    r->completion[1] = AIPA_RING_BYTES;
    r->completion[2] = r->event_base;
    r->completion[3] = 0;
    /* Smart prefetch with threshold 3 on the WAN channels, escape buffer only on the others (both sources). */
    const int wan = index == AipaWanTx || index == AipaWanRx;
    r->qos = 1u << 24 | (wan ? 2u << 10 | 3u << 16 : 1u << 10) | (index == AipaCmdTx ? 15u : 1u);
    return 0;
}
static inline unsigned aipa_gsi_state(uint32_t context) { return context >> 20 & 15u; }

#endif
