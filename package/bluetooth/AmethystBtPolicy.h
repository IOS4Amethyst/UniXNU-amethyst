/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The decisions of amethyst's Bluetooth bring-up that need no hardware: when it may start next to Wi-Fi, which firmware files it accepts, and
 * where its address comes from. Pure functions; host-tested by tests/bt_host.c. */
#ifndef AMETHYST_BT_POLICY_H
#define AMETHYST_BT_POLICY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* bt=N. Each stage includes the ones before it. 0 (or no argument): nothing runs. */
enum {
    AmethystBtOff = 0,
    AmethystBtSurvey = 1,     /* reads and logs; writes no register */
    AmethystBtEngine = 2,     /* UART clock, DMA and the UART's internal loopback; the chip's enable line and pins are not touched */
    AmethystBtIdentify = 3,   /* BT_EN high, the version command at 115200, BT_EN low again */
    AmethystBtFirmware = 4,   /* firmware download, the address, an HCI reset; the radio stays on with nobody using it */
    AmethystBtStack = 5,      /* the UART.SK transport for bluetoothd */
};

/* May Bluetooth start? The WCN6750's rails are voted by the Wi-Fi driver and by nobody else, so Bluetooth only runs behind a Wi-Fi that is up and
 * past its own power, SMMU and interrupt set-up. wpss: native_wpss_stats[0] (7 ready). wlan: native_wlan_stats[0] (7 interface up, negative
 * failed). rails: native_wlan_stats[1] (bits 0-2 SMPB3, SMPB1, SMPB2 voted; 0x100 the S1J supply failed). wl_en: GPIO 44 as read. audio_busy:
 * the audio and haptics start-up, which changes the same clock vote register, is still running. */
enum {AmethystBtWait = 1, AmethystBtGo = 0, AmethystBtNoWifi = -1, AmethystBtNoRails = -2, AmethystBtNoWlanEnable = -3};
static inline int amethyst_bt_gate(unsigned wifi_mode, int wpss, int wlan, int rails, bool wl_en, bool audio_busy)
{
    if (wifi_mode < 5 || wpss < 0 || wlan < 0) return AmethystBtNoWifi;
    if (wpss < 7 || wlan < 7 || audio_busy) return AmethystBtWait;
    if ((rails & 7) != 7 || (rails & 0x100)) return AmethystBtNoRails;
    return wl_en ? AmethystBtGo : AmethystBtNoWlanEnable;
}

static inline bool amethyst_bt_hex2(const char *p)
{
    for (unsigned i = 0; i < 2; ++i) if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return false;
    return true;
}
/* The names btqca.c asks for on a WCN6750: qca/msbtfwNN.mbn, qca/msbtfwNN.tlv, qca/msnvNN.bin. */
enum {AmethystBtFileNone = 0, AmethystBtFileElf = 1, AmethystBtFilePatch = 2, AmethystBtFileNvm = 3};
static inline int amethyst_bt_file_kind(const char *name)
{
    if (!name || strncmp(name, "qca/", 4)) return AmethystBtFileNone;
    name += 4;
    const size_t n = strnlen(name, 32);
    if (n == 12 && !memcmp(name, "msbtfw", 6) && amethyst_bt_hex2(name + 6)) {
        if (!memcmp(name + 8, ".mbn", 4)) return AmethystBtFileElf;
        if (!memcmp(name + 8, ".tlv", 4)) return AmethystBtFilePatch;
    }
    if (n == 10 && !memcmp(name, "msnv", 4) && amethyst_bt_hex2(name + 4) && !memcmp(name + 6, ".bin", 4)) return AmethystBtFileNvm;
    return AmethystBtFileNone;
}
static inline uint32_t amethyst_bt_le32(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
/* Is the file what its name says? Checked before a byte goes to the controller; btqca.c walks the NVM's tags with its own bounds checks. */
#define AMETHYST_BT_FILE_MAX (1024u * 1024u)
static inline bool amethyst_bt_file_ok(int kind, const uint8_t *d, size_t n)
{
    if (!d || n < 16 || n > AMETHYST_BT_FILE_MAX) return false;
    if (kind == AmethystBtFileElf) return n >= 52 && d[0] == 0x7f && d[1] == 'E' && d[2] == 'L' && d[3] == 'F' && (d[4] == 1 || d[4] == 2);
    const uint32_t head = amethyst_bt_le32(d), length = head >> 8;
    if (kind == AmethystBtFilePatch) return (head & 0xff) == 1 && n >= 4 + 36 && length <= n - 4;
    if (kind == AmethystBtFileNvm) {
        if ((head & 0xff) == 2) return length && length <= n - 4;
        if ((head & 0xff) != 4) return false;
        const uint32_t inner = amethyst_bt_le32(d + 4);
        return (inner & 0xff) == 2 && (inner >> 8) && (inner >> 8) <= n - 8;
    }
    return false;
}

/* The fallback address, for a controller with none of its own: made from a number that belongs to this phone. A locally administered address,
 * outside the reserved inquiry range. False for an empty seed: then Bluetooth does not start. */
static inline bool amethyst_bt_address(const uint8_t *seed, size_t n, uint8_t out[6])
{
    static const char domain[] = "amethyst-bluetooth";
    bool any = false;
    uint64_t h = 0xcbf29ce484222325ull;
    if (!seed || !n) return false;
    for (size_t i = 0; i < sizeof domain - 1; ++i) h = (h ^ (uint8_t)domain[i]) * 0x100000001b3ull;
    for (size_t i = 0; i < n; ++i) {any |= seed[i] != 0; h = (h ^ seed[i]) * 0x100000001b3ull;}
    if (!any) return false;
    for (unsigned i = 0; i < 6; ++i) out[i] = (uint8_t)(h >> (8 * i));
    out[0] = (uint8_t)((out[0] & 0xfc) | 2);
    if (out[3] == 0x9e && out[4] == 0x8b) out[4] ^= 0x10;
    if (!(out[3] | out[4] | out[5])) out[5] = 1;
    return true;
}
/* The chip serial number in SMEM item 137 (struct socinfo, field "serial_num", from format version 10 on), read as aligned words. */
#define AMETHYST_SOCINFO_ITEM 137u
#define AMETHYST_SOCINFO_SERIAL 96u
static inline bool amethyst_bt_socinfo_ok(uint32_t format, uint32_t bytes)
{
    return (format & 0xffff) >= 10 && !(format >> 16) && bytes >= AMETHYST_SOCINFO_SERIAL + 4;
}
#endif
