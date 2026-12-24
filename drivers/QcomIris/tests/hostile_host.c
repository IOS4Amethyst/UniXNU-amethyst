/* SPDX-License-Identifier: GPL-2.0-only */
/* sources: src/IrisHfi.c src/IrisSystem.c */
/* Messages a broken or hostile firmware could leave in the queues. Every message is parsed from a heap block of exactly its size, so
 * AddressSanitizer sees any read past it, and every walk is bounded. argv[1] runs one case only. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomIrisHfi.h"
#include "QcomIrisSystem.h"

static uint32_t rng = 0x1234567;
static uint32_t rnd(void) {rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng;}

/* Walks the message as the session and system handlers do; returns the packets seen. */
static unsigned walk(const uint8_t *bytes, uint32_t size)
{
    uint8_t *m = malloc(size);
    memcpy(m, bytes, size);
    unsigned n = 0;
    if (qcom_iris_hfi_valid(m, size)) {
        volatile uint32_t sink = 0;
        for (const struct qcom_iris_hfi_packet *p = qcom_iris_hfi_next(m, NULL); p; p = qcom_iris_hfi_next(m, p)) {
            assert(++n <= size / 32 && "the walk ends");
            assert((const uint8_t *)p + p->size <= m + size && "a packet inside its message");
            if (qcom_iris_hfi_payload_valid(p)) for (uint32_t i = 0; i < (p->size - 32) / 4; ++i) sink += p->payload[i];
        }
        struct qcom_iris_system_event e;
        qcom_iris_system_handle(m, &e);
        assert(!e.version[sizeof e.version - 1]);
    }
    free(m);
    return n;
}
struct message {struct qcom_iris_hfi_header h; struct qcom_iris_hfi_packet p[3]; uint32_t tail[8];};
static struct message two(void)
{
    struct message m;
    memset(&m, 0, sizeof m);
    m.h.size = 32 + 64; m.h.num_packets = 2;
    m.p[0].size = m.p[1].size = 32; m.p[0].type = m.p[1].type = HFI_CMD_INIT; m.p[0].flags = m.p[1].flags = HFI_FW_FLAGS_SUCCESS;
    return m;
}

static uint8_t *region;
static struct qcom_iris_queues q;
static volatile struct qcom_iris_queue_header *head(unsigned id) {return &((volatile struct qcom_iris_queue_table *)q.base)->q_hdr[id];}
static uint8_t *queue(unsigned id) {return region + sizeof(struct qcom_iris_queue_table) + id * QCOM_IRIS_IFACEQ_QUEUE_SIZE;}
static void fresh(void) {memset(region, 0xa5, QCOM_IRIS_QUEUE_BYTES); qcom_iris_queues_init(&q, NULL);}

int main(int argc, char **argv)
{
    const int only = argc > 1 ? atoi(argv[1]) : 0;
    region = malloc(QCOM_IRIS_QUEUE_BYTES);
    q = (struct qcom_iris_queues){region, 0x10000000};
    if (!only || only == 1) {   /* a good message still parses */
        struct message m = two();
        assert(walk((uint8_t *)&m, m.h.size) == 2);
    }
    if (!only || only == 2) {   /* a packet size that wraps 32 bits */
        struct message m = two();
        m.p[1].size = 0xffffffe0u;
        assert(walk((uint8_t *)&m, m.h.size) == 0);
    }
    if (!only || only == 3) {   /* bytes after the counted packets: a zero-sized "packet" the walk would never leave */
        struct message m = two();
        m.h.num_packets = 1; m.p[1].size = 0;
        walk((uint8_t *)&m, m.h.size);
    }
    if (!only || only == 4) {   /* and one that points far outside */
        struct message m = two();
        m.h.num_packets = 1; m.p[1].size = 0x100000;
        walk((uint8_t *)&m, m.h.size);
    }
    if (!only || only == 5) {   /* a queue packet longer than what the writer has written */
        uint8_t out[QCOM_IRIS_CORE_PKT_SIZE];
        fresh();
        *(uint32_t *)queue(QcomIrisMsgQ) = 4096;
        head(QcomIrisMsgQ)->write_idx = 16;
        assert(qcom_iris_queue_read(&q, QcomIrisMsgQ, out, sizeof out) == -1);
        assert(qcom_iris_queue_read(&q, QcomIrisMsgQ, out, sizeof out) == 0);   /* skipped to the writer, not read again and again */
    }
    if (!only || only == 6) {   /* a packet size that is not a multiple of four */
        uint8_t out[QCOM_IRIS_CORE_PKT_SIZE];
        fresh();
        *(uint32_t *)queue(QcomIrisMsgQ) = 65;
        head(QcomIrisMsgQ)->write_idx = 32;
        assert(qcom_iris_queue_read(&q, QcomIrisMsgQ, out, sizeof out) == -1);
    }
    if (!only || only == 7) {   /* indices whose byte form wraps, and indices outside the queue */
        uint8_t out[QCOM_IRIS_CORE_PKT_SIZE];
        fresh();
        head(QcomIrisMsgQ)->write_idx = 0x40000000u;
        assert(qcom_iris_queue_read(&q, QcomIrisMsgQ, out, sizeof out) == -1);
        fresh();
        head(QcomIrisMsgQ)->read_idx = QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4;
        assert(qcom_iris_queue_read(&q, QcomIrisMsgQ, out, sizeof out) == -1);
        head(QcomIrisCmdQ)->read_idx = 0x40000000u;
        assert(qcom_iris_queue_write(&q, out, 64) == -1);
    }
    if (!only || only == 8) {   /* random messages: header plausible, packet sizes and counts anything */
        unsigned valid = 0;
        for (unsigned round = 0; round < 200000; ++round) {
            uint8_t b[256];
            const uint32_t size = 64 + (rnd() % 49) * 4;
            for (uint32_t i = 0; i < size; i += 4) {const uint32_t w = rnd() % 3 ? (rnd() % 24) * 4 : rnd(); memcpy(b + i, &w, 4);}
            struct qcom_iris_hfi_header *h = (struct qcom_iris_hfi_header *)b;
            h->size = rnd() % 4 ? size : rnd() % 300;
            h->num_packets = rnd() % 8;
            valid += walk(b, size) != 0;
        }
        assert(valid > 100);
    }
    if (!only || only == 10) {   /* debug text of 29 bytes across the end of its queue */
        uint8_t out[64] = {0}, in[32] = {29};
        fresh();
        memcpy(in + 16, " text:abcdefg", 13);
        memcpy(queue(QcomIrisDbgQ) + QCOM_IRIS_IFACEQ_QUEUE_SIZE - 20, in, 20);
        memcpy(queue(QcomIrisDbgQ), in + 20, 12);
        head(QcomIrisDbgQ)->read_idx = QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4 - 5;
        head(QcomIrisDbgQ)->write_idx = 3;
        assert(qcom_iris_queue_read(&q, QcomIrisDbgQ, out, sizeof out) == 29 && !memcmp(out, in, 29) && head(QcomIrisDbgQ)->read_idx == 3);
    }
    if (!only || only == 9) {   /* random queue state */
        uint8_t *out = malloc(QCOM_IRIS_CORE_PKT_SIZE);
        for (unsigned round = 0; round < 20000; ++round) {
            volatile struct qcom_iris_queue_header *h = head(QcomIrisMsgQ);
            if (!(round % 64)) fresh();
            h->write_idx = rnd() % 5 ? rnd() % (QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4) : rnd();
            h->read_idx = rnd() % 5 ? rnd() % (QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4) : rnd();
            if (h->read_idx < QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4) ((uint32_t *)queue(QcomIrisMsgQ))[h->read_idx] = rnd() % 3 ? (rnd() % 1200) * 4 : rnd();
            const int n = qcom_iris_queue_read(&q, QcomIrisMsgQ, out, QCOM_IRIS_CORE_PKT_SIZE);
            assert(n <= (int)QCOM_IRIS_CORE_PKT_SIZE);
            assert(h->read_idx < QCOM_IRIS_IFACEQ_QUEUE_SIZE / 4 || n == -1);
        }
        free(out);
    }
    free(region);
    printf("hostile: ok\n");
    return 0;
}
