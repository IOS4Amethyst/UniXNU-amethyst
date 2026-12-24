/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* amethyst's Bluetooth UART: QUPv3 wrapper 1 SE4 (qupv3_se11_4uart). From rootstockos/UniXNU-asteroids a3683b0 package/AsteroidsGeniUart.* (same
 * SoC), which came from UniXNU-sm8550-common; the vote no longer turns the wrapper's shared clocks off. Addresses checked against
 * volcano-qupv3.dtsi:396-404 and :602, gcc-volcano.c:1095 and :2649, volcano-pinctrl.dtsi:1153. */
#ifndef AMETHYST_BT_UART_H
#define AMETHYST_BT_UART_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AMETHYST_BT_UART_BASE 0x00890000ull
#define AMETHYST_BT_QUP_BASE 0x008c0000ull
#define AMETHYST_BT_UART_INTID 618u        /* GIC SPI 586 */
#define AMETHYST_BT_SID 0x23u
#define AMETHYST_GCC_VOTE 0x52010u         /* wrapper 1: core 0, s_ahb 1, m_ahb 2, core_2x 3, SE4 8. Audio (SE5) and haptics (SE0) use it too */
#define AMETHYST_GCC_GPLL0_VOTE 0x52020u   /* bit 0; locked: 0x0 bit 31 */
#define AMETHYST_GCC_S4_RCG 0x1e3c8u
#define AMETHYST_GCC_S4_CBCR 0x1e3bcu      /* bit 31: the branch is off */
#define AMETHYST_BT_VOTE_BITS (0xfu | 1u << 8)
struct amethyst_bt_gcc {
    void *context;
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
    void (*delay_us)(void *, unsigned);
};
/* May the UART's registers be read? With a clock off the read would hang the bus. Reads the GCC only. */
bool amethyst_bt_uart_clocked(const struct amethyst_bt_gcc *);
/* On: GPLL0 and the wrapper and SE4 votes, each written only when a bit is missing. Off: SE4 only; the wrapper stays for audio and haptics. */
int amethyst_bt_uart_clock(const struct amethyst_bt_gcc *, bool on);
/* The UART's source for a baud rate at 16 samples a bit, with the engine stopped. 115200 or 3200000. */
int amethyst_bt_uart_source(const struct amethyst_bt_gcc *, uint32_t baud, uint32_t *hz);
#ifdef __cplusplus
}
#endif
#endif
