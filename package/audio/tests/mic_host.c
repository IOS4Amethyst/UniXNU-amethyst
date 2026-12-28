/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host checks for AmethystMic.c against a model of the SoundWire master's command FIFO, the codec's paged registers and the macros. It
 * proves the sequence and its bounds, not that the phone's hardware agrees. */
#include <stdio.h>
#include <string.h>
#include "AmethystMic.h"
static int failures;
#define CHECK(c) do {if (!(c)) {fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++;}} while (0)

typedef struct {
    uint32_t tx[0x400], va[0x400], swr[0x4000], lpi[0x4000], slew, reset[2];
    uint8_t scp[0x200];                 /* unpaged codec registers */
    struct {uint32_t reg; uint8_t value;} paged[256];
    unsigned npaged;
    uint32_t fifo[4];
    unsigned nfifo, broadcast, pages, bad;
    uint64_t us;
    int present, answers, stuck_ps, full, stale;
    uint8_t micb_max;
} Model;
static uint8_t *cell(Model *m, uint32_t reg)
{
    for (unsigned i = 0; i < m->npaged; ++i) if (m->paged[i].reg == reg) return &m->paged[i].value;
    if (m->npaged == 256) {m->bad++; return &m->paged[0].value;}
    m->paged[m->npaged].reg = reg;
    m->paged[m->npaged].value = 0;
    return &m->paged[m->npaged++].value;
}
static uint8_t *codec_reg(Model *m, uint16_t reg)
{
    if (reg & 0x8000) return cell(m, (uint32_t)m->scp[0x48] << 23 | (uint32_t)m->scp[0x49] << 15 | (reg & 0x7fff));
    if (reg >= 0x200) {m->bad++; return &m->scp[0];}
    return &m->scp[reg];
}
static uint8_t *paged(Model *m, uint32_t reg) {return cell(m, reg);}
static uint32_t rd(void *ctx, unsigned w, uint32_t o)
{
    Model *m = ctx;
    switch (w) {
    case MicTx: return m->tx[o / 4];
    case MicVa: return m->va[o / 4];
    case MicLpi: return m->lpi[o / 4];
    case MicSlew: return m->slew;
    case MicReset: return m->reset[o / 4];
    case MicSwr:
        if (o == 0x14) return m->swr[4 / 4] == 3 && m->swr[0x18 / 4] == 1 && m->swr[0x1044 / 4] == 4 && m->va[2] == 1 ? 1 : 0;
        if (o == 0x1090) return m->present && (m->reset[1] & 2) && (rd(ctx, MicSwr, 0x14) & 1) ? 1u << 2 : 0;
        if (o == 0x328) return m->nfifo << 16 | (m->full ? 8u << 8 : 0);
        if (o == 0x334) {
            if (!m->nfifo) {m->bad++; return 0;}
            const uint32_t v = m->fifo[0];
            m->nfifo--;
            memmove(m->fifo, m->fifo + 1, sizeof m->fifo - sizeof m->fifo[0]);
            return v;
        }
        return m->swr[o / 4];
    }
    m->bad++;
    return 0;
}
static void wr(void *ctx, unsigned w, uint32_t o, uint32_t v)
{
    Model *m = ctx;
    switch (w) {
    case MicTx: m->tx[o / 4] = v; return;
    case MicVa: m->va[o / 4] = v; return;
    case MicLpi: m->lpi[o / 4] = v; return;
    case MicSlew: m->slew = v; return;
    case MicReset: m->reset[o / 4] = v; return;
    case MicSwr: break;
    default: m->bad++; return;
    }
    m->swr[o / 4] = v;
    const uint8_t dev = v >> 20 & 0xf, id = v >> 16 & 0xf, value = (uint8_t)(v >> 24);
    if (o == 0x31c) {
        if (dev == 15) {m->broadcast++; if (id != 0xf || (v & 0xffff) != 0x70 || value != m->swr[0x101c / 4]) m->bad++; m->scp[0x70] = value; return;}
        if (dev != 1 || id == 0xf) {m->bad++; return;}
        if (!m->answers) return;
        const uint16_t reg = (uint16_t)v;
        *codec_reg(m, reg) = value;
        if (reg == 0x48) m->pages++;
        if (reg == 0x105) m->scp[0x104] = value;
        if (reg & 0x8000) {
            const uint32_t full = (uint32_t)m->scp[0x48] << 23 | (uint32_t)m->scp[0x49] << 15 | (reg & 0x7fff);
            if (full == 0x41000108) *paged(m, 0x41080100) = m->stuck_ps ? 3 : value;
            if (full == 0x41000098 && value > m->micb_max) m->micb_max = value;
        }
    } else if (o == 0x320) {
        if (!m->answers || m->nfifo == 4) return;
        if (m->stale) {m->stale--; m->fifo[m->nfifo++] = (uint32_t)((id + 5) & 0xf) << 8; return;}
        m->fifo[m->nfifo++] = *codec_reg(m, (uint16_t)v) | (uint32_t)id << 8;
    } else if (o == 0x308) m->nfifo = 0;
}
static void delay(void *ctx, uint32_t n) {((Model *)ctx)->us += n;}
static void sleep_ms(void *ctx, uint32_t n) {((Model *)ctx)->us += 1000ull * n;}

static Model model;
static Mic fresh(void)
{
    memset(&model, 0, sizeof model);
    model.present = model.answers = 1;
    model.swr[0] = 0x01070000;
    model.swr[0x538 / 4] = 0x17000000;      /* device 1: manufacturer 0x0217 */
    model.swr[0x53c / 4] = 0x0002;
    model.tx[(0x400 + 0x80 * 3) / 4] = 0x04;
    Mic m = {.io = {rd, wr, delay, sleep_ms, &model}};
    return m;
}

int main(void)
{
    const unsigned path = (0x400 + 0x80 * 3) / 4, mux = (0x100 + 8 * 3) / 4;
    Mic m = fresh();
    mic_reset(&m);
    CHECK(model.reset[0] == 0x13c0 && model.reset[1] == 2);
    CHECK(mic_init(&m) == MicOk && m.ready && !m.on && m.dev == 1 && !m.timeouts);
    CHECK(model.lpi[0] == 0x44 && model.lpi[0x1000 / 4] == 0x46 && model.lpi[0x2000 / 4] == 0x46 && model.lpi[0xe000 / 4] == 0x46);
    CHECK(model.slew == 0x55);
    CHECK(model.broadcast == 1 && !model.bad && model.pages > 40);
    /* nothing that could hear is on after the bring-up */
    CHECK(!(model.tx[path] & 0x20) && *paged(&model, 0x41000098) == 0 && *paged(&model, 0x410000a0) == 0 && model.micb_max == 0);
    /* on: muted first, the stock bias and gains, decimator 3 only */
    CHECK(mic_on(&m) == MicOk && m.on && m.act_ps == 0);
    CHECK(model.tx[path] == 0x34 && model.tx[mux] == 1 && model.tx[mux + 1] == 1 && model.tx[path + 3] == 18 && (model.tx[path + 1] & 0x60) == 0x40);
    CHECK(*paged(&model, 0x41000098) == 5 && model.micb_max == 5 && (*paged(&model, 0x4018000e) & 0x1f) == 6);
    for (unsigned d = 0; d < 8; ++d) if (d != 3) CHECK(!model.tx[(0x400 + 0x80 * d) / 4]);
    mic_unmute(&m);
    CHECK(model.tx[path] == 0x24);
    CHECK(mic_on(&m) == MicOk && model.tx[path] == 0x24);
    /* off: muted, clock off, input unselected, sequencer down, bias off; and on again */
    CHECK(mic_off(&m) == MicOk && !m.on && (model.tx[path] & 0x30) == 0x10 && !model.tx[mux]);
    CHECK(*paged(&model, 0x41000098) == 0 && *paged(&model, 0x41080100) == 3 && *paged(&model, 0x410000a0) == 0);
    mic_unmute(&m);
    CHECK(model.tx[path] & 0x10);
    CHECK(mic_off(&m) == MicOk && mic_on(&m) == MicOk && mic_off(&m) == MicOk && !model.bad);
    /* another decimator and input, only while off; the old ones stay off. The snapshot only reads. */
    CHECK(mic_select(&m, 1, 1) == MicOk && mic_on(&m) == MicOk && mic_select(&m, 3, 1) == MicErrBus);
    CHECK(model.tx[(0x400 + 0x80) / 4] == 0x34 && model.tx[(0x100 + 8) / 4] == 1 && !(model.tx[path] & 0x20) && !model.tx[mux]);
    mic_input(&m, 5);
    CHECK(model.tx[(0x100 + 8) / 4] == 5 && mic_off(&m) == MicOk && !(model.tx[(0x400 + 0x80) / 4] & 0x20));
    CHECK(mic_select(&m, 8, 1) == MicErrBus && mic_select(&m, 3, 0) == MicErrBus && mic_select(&m, 3, 1) == MicOk && mic_on(&m) == MicOk);
    mic_unmute(&m);
    {
        uint32_t regs[16];
        uint8_t codec[16];
        mic_snapshot(&m, regs, codec);
        CHECK(regs[2] == 1 && regs[3] == 0x24 && regs[8] == 0xf && regs[14] == 0x44 && regs[15] == 0x55);
        CHECK(codec[1] == 0xf && codec[4] == 1 && codec[5] == 1 && codec[8] == 3 && codec[9] == 5 && codec[10] == 0 && (codec[11] & 0x1f) == 6);
        CHECK(model.tx[path] == 0x24 && m.on && !m.timeouts);
    }
    CHECK(mic_off(&m) == MicOk && !model.bad);
    /* the sequencer never comes up: reported, and everything off again */
    model.stuck_ps = 1;
    CHECK(mic_on(&m) == MicErrPower && !m.on && *paged(&model, 0x41000098) == 0 && !(model.tx[path] & 0x20) && m.act_ps == 3);
    /* the bus dies while recording: bounded, muted, not ready again */
    model.stuck_ps = 0;
    CHECK(mic_on(&m) == MicOk);
    model.full = 1;
    uint64_t t = model.us;
    CHECK(mic_off(&m) == MicErrBus && !m.ready && (model.tx[path] & 0x30) == 0x10 && model.us - t < 100000);
    CHECK(mic_on(&m) == MicErrNoCodec);
    /* a stale answer is dropped, not taken for data */
    m = fresh();
    mic_reset(&m);
    model.stale = 1;
    CHECK(mic_init(&m) == MicErrCodec && m.timeouts == 1 && !m.ready);
    /* no codec, a codec that never answers, another master: all bounded */
    m = fresh();
    mic_reset(&m);
    model.present = 0;
    CHECK(mic_init(&m) == MicErrNoCodec && model.us < 1500000 && mic_on(&m) == MicErrNoCodec);
    m = fresh();
    mic_reset(&m);
    model.answers = 0;
    CHECK(mic_init(&m) == MicErrCodec && model.us < 1500000 && !m.ready);
    m = fresh();
    model.swr[0] = 0x02000000;
    CHECK(mic_init(&m) == MicErrVersion);
    if (!failures) puts("PASS: microphone sequence (bring-up silent, on, unmute, off, failures bounded)");
    return failures ? 1 : 0;
}
