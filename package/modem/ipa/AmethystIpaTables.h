/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SRAM table images, immediate commands and the INIT_DRIVER request for IPA v5.2. Forked from the sdx70 port's QcomIpaTables.h,
 * QcomIpaPublish.h and QcomIpaQmi.h.
 *
 * AP DMA arena (device address AIPA_IOVA + offset):
 *   0x0000 four rings, 0x2000 each   0x8000 command payloads   0x9000 zero page   0xa000 table images   0xb000 WAN list pointers
 *   0xc000 four rule lists           0x10000 TX frames         0x20000 RX buffers */
#ifndef AMETHYST_IPA_TABLES_H
#define AMETHYST_IPA_TABLES_H
#include "AmethystIpaV52.h"
#include "upstream/coachz_ipa_qmi.h"

enum {
    AIPA_AT_PAYLOAD = 0x8000, AIPA_AT_ZERO = 0x9000, AIPA_AT_ROUTES = 0xa000, AIPA_AT_FILTERS = 0xa100, AIPA_AT_POINTERS = 0xb000,
    AIPA_AT_RULES = 0xc000, AIPA_AT_TX = 0x10000, AIPA_AT_RX = 0x20000,
    AIPA_INIT_COMMANDS = 7, AIPA_WAN_COMMANDS = 5, AIPA_SLOTS = 1 + AIPA_INIT_COMMANDS + AIPA_WAN_COMMANDS,
};
/* An empty list is a zero word in system memory, as Linux does (ipa_table.c zero rule; 128-byte aligned, bit 0 clear). dataipa and
 * the v5.5 port instead point at SRAM offset 0x1000, which on v5.2 lies inside the modem's processing contexts (0xb40-0x1660):
 * once the modem writes a context there, every "empty" list would be read as rules. */
#define AIPA_EMPTY_LIST ((uint64_t)AIPA_IOVA + AIPA_AT_ZERO)

struct aipa_command { uint32_t opcode; uint64_t data[3]; };
enum { AipaOpV4Filter = 3, AipaOpV6Filter = 4, AipaOpV4Route = 7, AipaOpV6Route = 8, AipaOpHeader = 9, AipaOpRegWrite = 12, AipaOpDma = 19 };

static inline struct aipa_command aipa_dma_to_sram(uint32_t sram, uint32_t bytes, uint32_t from)
{
    const struct aipa_command c = { AipaOpDma, { (uint64_t)sram << 32 | bytes << 16, from, 0 } };
    return c;
}
/* The seven commands that clear the modem's SRAM and install empty tables. */
static inline int aipa_tables(uint64_t *arena, size_t bytes, struct aipa_command cmd[AIPA_INIT_COMMANDS])
{
    static const uint16_t at[4][2] = {
        { AIPA_V4_ROUTE_HASH, AIPA_V4_ROUTE }, { AIPA_V6_ROUTE_HASH, AIPA_V6_ROUTE },
        { AIPA_V4_FILTER_HASH, AIPA_V4_FILTER }, { AIPA_V6_FILTER_HASH, AIPA_V6_FILTER },
    };
    static const uint8_t op[4] = { AipaOpV4Route, AipaOpV6Route, AipaOpV4Filter, AipaOpV6Filter };
    if (!arena || !cmd || bytes < AIPA_AT_TX || ((uintptr_t)arena & 7u)) return -1;
    for (unsigned i = AIPA_AT_ZERO / 8; i < AIPA_AT_POINTERS / 8; ++i) arena[i] = 0;
    for (unsigned i = 0; i < AIPA_ROUTE_COUNT; ++i) arena[AIPA_AT_ROUTES / 8 + i] = AIPA_EMPTY_LIST;
    arena[AIPA_AT_FILTERS / 8] = AIPA_FILTER_PIPES; /* v5: not shifted, no global-table bit (D ipahal_fltrt.c:30-34) */
    for (unsigned i = 1; i <= AIPA_FILTER_COUNT; ++i) arena[AIPA_AT_FILTERS / 8 + i] = AIPA_EMPTY_LIST;
    const struct aipa_command header = { AipaOpHeader, { AIPA_EMPTY_LIST, (uint64_t)AIPA_HEADER << 12 | AIPA_HEADER_SIZE, 0 } };
    cmd[0] = header;
    cmd[1] = aipa_dma_to_sram(AIPA_PROC_CTX, AIPA_PROC_CTX_SIZE, (uint32_t)AIPA_EMPTY_LIST);
    cmd[2] = aipa_dma_to_sram(AIPA_MODEM, AIPA_MODEM_SIZE, (uint32_t)AIPA_EMPTY_LIST);
    for (unsigned i = 0; i < 4; ++i) {
        const uint64_t size = 8u * (i < 2 ? AIPA_ROUTE_COUNT : AIPA_FILTER_COUNT + 1u);
        const uint64_t from = AIPA_IOVA + (i < 2 ? AIPA_AT_ROUTES : AIPA_AT_FILTERS);
        const struct aipa_command c = { op[i], { from, size | (uint64_t)at[i][0] << 12 | size << 28 | (uint64_t)at[i][1] << 40, from } };
        cmd[3 + i] = c;
    }
    return 0;
}

/* SRAM word that points at pipe 2's list: v4, v4 hashed, v6, v6 hashed (the order of marble_ipa_rule_tables). */
static inline uint32_t aipa_wan_pointer(unsigned i)
{
    static const uint16_t base[4] = { AIPA_V4_FILTER, AIPA_V4_FILTER_HASH, AIPA_V6_FILTER, AIPA_V6_FILTER_HASH };
    return i < 4 ? base[i] + 8u * (1u + AIPA_WAN_FILTER_INDEX) : 0;
}
/* Flush the filter cache, then swap in pipe 2's four lists, each with one 8-byte copy. */
static inline int aipa_wan_commands(uint64_t *arena, size_t bytes, const unsigned used[4], struct aipa_command cmd[AIPA_WAN_COMMANDS])
{
    if (!arena || !used || !cmd || bytes < AIPA_AT_TX || ((uintptr_t)arena & 7u)) return -1;
    for (unsigned i = 0; i < 4; ++i)
        if (used[i] > 4088u || (used[i] & 7u) || arena[(AIPA_AT_RULES + 4096u * i + used[i]) / 8]) return -2;
    const struct aipa_command flush = { AipaOpRegWrite, { UINT64_C(16) << 32 | AIPA_CACHE_FLUSH << 16, 16, 0 } };
    cmd[0] = flush;
    for (unsigned i = 0; i < 4; ++i) {
        arena[AIPA_AT_POINTERS / 8 + i] = used[i] ? AIPA_IOVA + AIPA_AT_RULES + 4096u * i : AIPA_EMPTY_LIST;
        cmd[1 + i] = aipa_dma_to_sram(aipa_wan_pointer(i), 8, AIPA_IOVA + AIPA_AT_POINTERS + 8u * i);
    }
    return 0;
}
/* Slot 0 is the test command, 1-7 the tables, 8-12 the one WAN publication. */
static inline int aipa_command_tre(uint32_t *arena, size_t bytes, unsigned slot, const struct aipa_command *cmd)
{
    if (!arena || !cmd || bytes < AIPA_AT_TX || slot >= AIPA_SLOTS) return -1;
    const unsigned payload = AIPA_AT_PAYLOAD + 32u * slot;
    for (unsigned i = 0; i < 3; ++i) {
        arena[payload / 4 + 2 * i] = (uint32_t)cmd->data[i];
        arena[payload / 4 + 2 * i + 1] = (uint32_t)(cmd->data[i] >> 32);
    }
    arena[4 * slot] = AIPA_IOVA + payload;
    arena[4 * slot + 1] = 0;
    arena[4 * slot + 2] = cmd->opcode;
    arena[4 * slot + 3] = 0x30600; /* immediate command, interrupt on both ends of the transfer */
    return 0;
}

/* INIT_DRIVER (0x21). Fields and the values left out: D ipa_qmi_service.c:593-797. TLV 0x18 is for a restarted modem only. */
#define AIPA_INIT_BYTES 189u
static inline size_t aipa_init_driver(uint8_t *out, size_t room, uint16_t txn, uint32_t smem_pa)
{
    const uint32_t last = AIPA_MODEM_ROUTES - 1u;
    if (!out || !txn || (smem_pa & 7u) || smem_pa < AIPA_SMEM_BASE || smem_pa > AIPA_SMEM_BASE + AIPA_SMEM_WINDOW - AIPA_SMEM_SIZE)
        return 0;
    struct ci_buf b = { out, room, 0, 0 };
    ci_header(&b, CI_QMI_REQUEST, txn, CI_INIT_DRIVER);
    ci_tlv_u32(&b, 0x10, CI_PLATFORM_MSM_ANDROID);
    ci_tlv_pair(&b, 0x11, AIPA_HEADER, AIPA_HEADER + AIPA_HEADER_MODEM_SIZE - 1u);
    ci_tlv_pair(&b, 0x12, AIPA_V4_ROUTE, last);
    ci_tlv_pair(&b, 0x13, AIPA_V6_ROUTE, last);
    ci_tlv_u32(&b, 0x14, AIPA_V4_FILTER);
    ci_tlv_u32(&b, 0x15, AIPA_V6_FILTER);
    ci_tlv_pair(&b, 0x16, AIPA_MODEM, AIPA_MODEM_SIZE);
    ci_tlv_u32(&b, 0x17, AIPA_EP_WAN_RX);
    ci_tlv_pair(&b, 0x19, AIPA_PROC_CTX, AIPA_PROC_CTX + AIPA_PROC_CTX_MODEM_SIZE - 1u);
    ci_tlv_pair(&b, 0x1b, AIPA_V4_ROUTE_HASH, last);
    ci_tlv_pair(&b, 0x1c, AIPA_V6_ROUTE_HASH, last);
    ci_tlv_u32(&b, 0x1d, AIPA_V4_FILTER_HASH);
    ci_tlv_u32(&b, 0x1e, AIPA_V6_FILTER_HASH);
    ci_tlv_u32(&b, 0x1f, AIPA_QUOTA);
    ci_tlv_u32(&b, 0x20, AIPA_QUOTA_SIZE);
    ci_tlv_u32(&b, 0x21, AIPA_DROP);
    ci_tlv_u32(&b, 0x22, AIPA_DROP_SIZE);
    ci_u8(&b, 0x23); ci_u16(&b, 10);
    ci_u32(&b, AIPA_FNR); ci_u32(&b, 16u * AIPA_FNR_Q6_COUNT);
    ci_u8(&b, AIPA_FNR_Q6_FIRST); ci_u8(&b, AIPA_FNR_Q6_FIRST + AIPA_FNR_Q6_COUNT - 1u);
    ci_tlv_pair(&b, 0x24, 0, AIPA_SMEM_SIZE);
    ci_tlv_pair(&b, 0x25, smem_pa, 2048);
    return ci_finish(&b);
}
#endif
