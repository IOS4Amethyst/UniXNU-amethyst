/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The bottom microphone of amethyst: AMIC1 of the WCD9378 codec -> ADC1 -> codec SoundWire data port 1 -> port 1 channel 1 (SWR_MIC0) of the VA
 * macro's SoundWire master -> TX macro decimator 3 -> codec DMA TX3 (amethyst's mixer_paths_overlay_static.xml "speaker-mic": TX SMIC MUX3 =
 * SWR_MIC0, DEC3, MIC BIAS1, ADC1 volume 6, TX_DEC3 volume 102; resourcemanager: CODEC_DMA-LPAIF_RXTX-TX-3, 48 kHz 16-bit).
 *
 * The sequence is rootstockos/UniXNU-asteroids a3683b0 package/AsteroidsAudioProbe.cpp (same SoC and codec, records on that phone; its
 * lessons T41-T96 are kept as comments), with amethyst's decimator, pin drive and gains. Pure code over MicIo: the host test
 * (tests/mic_host.c) runs it against a register model. It has not run on this phone.
 *
 * The microphone is powered only between mic_on and mic_off. mic_init leaves the bias, the ADC and the decimator off. */
#ifndef AMETHYST_MIC_H
#define AMETHYST_MIC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Register windows. Addresses: volcano-audio.dtsi, amethyst-audio-codec.dtsi (VA SoundWire master 0x33b0000, TX macro 0x3220000, VA macro
 * 0x33f0000, LPI pins 0x3440000, their slew register 0x34da000), volcano-pinctrl.dtsi:1662-1672 (codec reset gpio162). */
enum {MicTx = 0, MicVa, MicSwr, MicLpi, MicSlew, MicReset, MicWindows};
#define MIC_TX_PHYS 0x03220000ull
#define MIC_VA_PHYS 0x033f0000ull
#define MIC_SWR_PHYS 0x033b0000ull
#define MIC_LPI_PHYS 0x03440000ull
#define MIC_SLEW_PHYS 0x034da000ull
#define MIC_RESET_GPIO 162u

typedef struct {
    uint32_t (*rd)(void *ctx, unsigned window, uint32_t offset);
    void (*wr)(void *ctx, unsigned window, uint32_t offset, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    void *ctx;
} MicIo;

#define MIC_DECIMATOR 3u
#define MIC_CHANNEL_MASK (1u << MIC_DECIMATOR)  /* the codec DMA reads the decimators its channel mask names */

enum {
    MicOk = 0, MicErrVersion = -1, MicErrNoCodec = -2, MicErrCodec = -3, MicErrPort = -4, MicErrPower = -5, MicErrBus = -6,
};
typedef struct {
    MicIo io;
    uint8_t dev, id;
    uint32_t wr, rd, status, fifo;      /* command FIFO registers of this execution environment */
    uint32_t version, link, slaves, id_low, id_high, part;
    uint32_t timeouts;                  /* codec reads without an answer */
    uint32_t act_ps;                    /* SmartMIC0's power state after the last mic_on (0 on) */
    uint8_t ready, on;
    uint8_t dec, input;                 /* mic_select */
} Mic;

/* The codec out of reset. The caller has voted its rails (ldob7, ldob8) before. */
void mic_reset(Mic *m);
/* The rest, once the DSP holds the LPASS macro and digital codec votes and the VA and TX core clocks: pins, macros, SoundWire, codec. */
int mic_init(Mic *m);
/* Ports, bias, ADC and decimator on; the decimator stays muted until mic_unmute, 300 ms later. */
int mic_on(Mic *m);
void mic_unmute(Mic *m);
/* While off: the TX decimator (0..7) and its SoundWire input (1 SWR_MIC0 .. 12 SWR_MIC11); mic_init sets 3 and 1, stock's. mic_input: the
 * input while on, for the test's sweep. */
int mic_select(Mic *m, unsigned dec, unsigned input);
void mic_input(Mic *m, unsigned input);
/* Reads only, while recording. regs: TX macro 0x0, 0x4, SMIC mux, path; VA macro 0x0, 0x4, 0x80; master 0x4, 0x101c, 0x1044, 0x104c, 0x200,
 * 0x14, 0x1090; clock pin; slew. codec: SCP frame shape bank 0 and 1, DP1 interrupt status, prepare status, channel enable bank 0 and 1,
 * interval bank 1, offset bank 1, SmartMIC0 usage, micbias, power state, ADC1 gain, TX sequencer, sleep control, bias, CH12 mux. 0xee: no answer. */
void mic_snapshot(Mic *m, uint32_t regs[16], uint8_t codec[16]);
/* Decimator, ADC and bias off. */
int mic_off(Mic *m);

#ifdef __cplusplus
}
#endif
#endif
