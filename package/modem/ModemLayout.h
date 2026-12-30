/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Physical ranges and numbers of the amethyst modem (SM7635). DT = android_kernel_xiaomi_sm7635-devicetrees, qcom/. RES = its
 * volcano-reserved-memory.dtsi, V = its volcano.dtsi. UEFI = amethystPkg/Library/MemoryMapLib/MemoryMapLib.c. */
#ifndef AMETHYST_MODEM_LAYOUT_H
#define AMETHYST_MODEM_LAYOUT_H
#include <stdint.h>

#define MODEM_BASE 0x8ac00000ull        /* RES:115-118 mpss_region */
#define MODEM_SIZE 0x0e600000ull
#define MODEM_SMEM_BASE 0x81d00000ull   /* RES:77-82 */
#define MODEM_SMEM_SIZE 0x200000ull
#define MODEM_PAS 4u                    /* qcom_q6v5_pas.c volcano_mpss_resource: modem.mdt, pas_id 4, crash item 421 */
#define MODEM_REMOTE_PID 1u             /* V:1167 qcom,remote-pid */
#define MODEM_ITEM_SMP2P_IN 435u        /* V:1159 qcom,smem = <435>, <428> */
#define MODEM_ITEM_SMP2P_OUT 428u
#define MODEM_ITEM_CRASH 421u
#define MODEM_ITEM_GLINK_DESC 478u      /* qcom_glink_smem.c */
#define MODEM_ITEM_GLINK_TX 479u
#define MODEM_ITEM_GLINK_RX 480u
#define MODEM_GLINK_FIFO 0x4000u        /* qcom_glink_smem.c:274 SZ_16K */
#define MODEM_ITEM_IPA 497u             /* dataipa ipa.c SMEM_IPA_FILTER_TABLE */
#define MODEM_ITEM_IPA_BYTES 0xb000u    /* DT techpack/data/volcano-ipa.dtsi:130 qcom,ipa-q6-smem-size = <45056> */
#define MODEM_WDOG_SPI 264u             /* V:2373 */
#define MODEM_LEVEL_TURBO 384u          /* V:2357-2360 cx and mx (VDD_MODEM_LEVEL = mss.lvl) at RPMH_REGULATOR_LEVEL_TURBO */

/* slave-kernel bits, V:2373-2378 */
#define MODEM_BIT_FATAL (1u << 0)
#define MODEM_BIT_READY (1u << 1)
#define MODEM_BIT_HANDOVER (1u << 2)
#define MODEM_BIT_STOP_ACK (1u << 3)
#define MODEM_BIT_SHUTDOWN_ACK (1u << 7)

/* RMTFS shared buffer: 2.5 MiB (V:2016-2021), which Android allocates at run time. GUESS: placed in cdsp_region (RES:140, 0x9db00000 +
 * 0xf00000), whose processor iOS never starts, one 16 KiB page in. Nobody else may map this region. */
#define MODEM_RMTFS_PA 0x9db04000ull
#define MODEM_RMTFS_SIZE 0x280000ull
/* Image metadata and the assign call's arguments, below 4 GiB because the driver sets dma_phys_below_32b for this image. GUESS: placed in
 * camera_region (RES:165, 0x9eb00000 + 0x800000), which iOS has no driver for. */
#define MODEM_META_PA 0x9eb00000ull
#define MODEM_META_SIZE 0x40000ull
#define MODEM_ASSIGN_PA 0x9eb40000ull
#define MODEM_ASSIGN_SIZE 0x4000ull

/* The Wi-Fi DMA window: today's (inside the modem's carveout) and the one that leaves it. 0x84800000 is the end of qdss_apps_region
 * (RES:109, 0x82800000 + 0x2000000); no stock region and no UEFI descriptor lies between it and the carveout. */
#define WIFI_WINDOW_DEFAULT 0x8ac00000ull
#define WIFI_WINDOW_DEFAULT_BYTES (230ull << 20)
#define WIFI_WINDOW_CLEAR 0x84800000ull
#define WIFI_WINDOW_CLEAR_BYTES 0x6400000ull

static inline int modem_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    if (!an || !bn) return 0;
    return a < b ? b - a < an : a - b < bn;
}
/* A range that would share memory with anything the modem driver uses. */
static inline int modem_owns(uint64_t pa, uint64_t bytes)
{
    return modem_overlap(pa, bytes, MODEM_BASE, MODEM_SIZE) || modem_overlap(pa, bytes, MODEM_RMTFS_PA, MODEM_RMTFS_SIZE) ||
           modem_overlap(pa, bytes, MODEM_META_PA, MODEM_META_SIZE) || modem_overlap(pa, bytes, MODEM_ASSIGN_PA, MODEM_ASSIGN_SIZE);
}
#endif
