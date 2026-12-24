/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* amethyst (SM7635) USB 2 hardware steps for device mode: clocks, power domain, resets, the Synopsys eUSB2 PHY, the PMIC repeater and the
 * SMMU stream. No VBUS, charger, rail or RPMh access exists here: the registers written are listed in usb_hw_may_write / usb_rpt_may_write
 * and every write goes through those lists. The order of steps follows UniXNU/QcomDwc3 (BSD-2-Clause-Patent); the values are this board's.
 *
 * Sources (register facts only):  VU = volcano-usb.dtsi, GV = drivers/clk/qcom/gcc-volcano.c, DM = drivers/usb/dwc3/dwc3-msm-core.c,
 *   PH = drivers/usb/phy/phy-msm-snps-eusb2.c, RP = drivers/usb/repeater/repeater-qti-pmic-eusb2.c, AM = amethyst-sm7635.dtsi. */
#ifndef AMETHYST_USB_HW_H
#define AMETHYST_USB_HW_H
#include <stdint.h>
#include "SmmuBypass.h"
#ifdef __cplusplus
extern "C" {
#endif

enum usb_block {UsbGcc, UsbCtl, UsbPhy, UsbEud, UsbBlocks};
#define USB_GCC_PA 0x00100000ull   /* volcano.dtsi clock-controller@100000 */
#define USB_CTL_PA 0x0a600000ull   /* VU:7 */
#define USB_PHY_PA 0x088e3000ull   /* VU:101 */
#define USB_EUD_PA 0x088e2000ull   /* VU:102, read only here */
#define USB_SMMU_PA 0x15000000ull
#define USB_SID 0x40u              /* VU:64 iommus <&apps_smmu 0x040 0x0> */
#define USB_RPT_PPID 0x7fdu        /* pm7550ba.dtsi:52: SPMI SID 7, peripheral 0xfd00 */

struct usb_io {
    void *ctx;
    uint32_t (*rd)(void *ctx, enum usb_block block, uint32_t offset);
    void (*wr)(void *ctx, enum usb_block block, uint32_t offset, uint32_t value);   /* completes a barrier before returning */
    int (*rpt_rd)(void *ctx, uint8_t reg, uint8_t *value);                          /* the repeater's PMIC peripheral only */
    int (*rpt_wr)(void *ctx, uint8_t reg, uint8_t value);
    void (*delay_us)(void *ctx, uint32_t us);
};

/* GCC, GV: gcc_usb30_prim_* ; PWR/BCR GV gdsc table and volcano.dtsi:2937 */
enum {
    GccBcr = 0x39000, GccGdsc = 0x39004, GccMaster = 0x39018, GccSleep = 0x39024, GccMock = 0x39028, GccMasterCmd = 0x3902c,
    GccMasterCfg = 0x39030, GccMockCmd = 0x39044, GccMockCfg = 0x39048, GccCfgNoc = 0x3908c, GccAggre = 0x39090, GccPhyBcr = 0x12000
};
#define GCC_CBCR_ON 1u
#define GCC_CBCR_OFF_STATUS (1u << 31)
#define GDSC_COLLAPSE 1u
#define GDSC_PWR_ON (1u << 31)
#define RCG_UPDATE 1u
/* 66.67 MHz: GPLL0_EVEN (300 MHz, source 6) / 4.5, stock's qcom,core-clk-rate-hs; the table entry needs VDD_LOWER only (GV:1393-1424) */
#define USB_MASTER_CFG ((6u << 8) | 8u)

/* QSCRATCH, DM:104-134 */
enum {QsGeneral = 0xf8808, QsHsPhy = 0xf8810, QsSsPhy = 0xf8830};
#define QS_UTMI_SEL 1u
#define QS_PHYSTATUS_SW (1u << 3)
#define QS_CLK_DIS (1u << 8)
#define QS_VBUS_VALID (1u << 20)
#define QS_SESSVLD_SEL (1u << 28)

/* Results: 0, or a negative step code */
enum {
    UsbErrGdsc = -20, UsbErrRcg = -21, UsbErrClock = -22, UsbErrHalt = -23, UsbErrHostBusy = -24, UsbErrId = -25, UsbErrEud = -26,
    UsbErrPhy = -27, UsbErrRptBus = -28, UsbErrRptStatus = -29
};

int usb_hw_may_write(enum usb_block block, uint32_t offset);
int usb_rpt_may_write(uint8_t reg);
int usb_hw_powered(const struct usb_io *io);              /* the controller's registers can be read */

struct usb_survey {
    uint32_t gdsc, bcr, phy_bcr, master, sleep, mock, noc, aggre, master_cfg, mock_cfg;
    uint32_t powered, id, gctl, dcfg, dctl, dsts, phycfg, txfifo1, general, hsphy, eud, phy_common0, phy_cfg2;
    uint32_t smmu_matches, smmu_slot, smr, s2cr;
    uint8_t rpt[4]; int rpt_rc;                           /* 0x08 status, 0x46 enable, 0x51 and 0x5b tuning */
};
void usb_hw_survey(const struct usb_io *io, const struct smmu_io *smmu, struct usb_survey *out);   /* reads only */

int usb_hw_core_on(const struct usb_io *io, uint32_t *id);   /* halts a running controller, then domain, reset, clocks, UTMI mux */
int usb_hw_phy_on(const struct usb_io *io);                  /* repeater, then the PHY at a 19.2 MHz reference */
void usb_hw_phy_off(const struct usb_io *io);                /* releases D+ and D-: repeater off, PHY held in reset */
void usb_hw_session(const struct usb_io *io, int valid);     /* tells the controller a cable is present; drives nothing on the port */

/* The stream's pass-through mapping. takeover: also when another mapping (the boot loader's) holds this one stream; the controller must
 * be halted. Returns 0 or the reason. old_s2cr: what it replaced, 0xffffffff if nothing. */
const char *usb_smmu_attach(const struct smmu_io *io, uint64_t pa, uint64_t bytes, int takeover, uint32_t *slot, uint32_t *old_s2cr);
#ifdef __cplusplus
}
#endif
#endif
