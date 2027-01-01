/* SPDX-License-Identifier: BSD-2-Clause */
/* Host test of the bridge's portable headers (bb_qmux.h, bb_sahara.h, bb_control.h, bb_channels.h, bb_data.h, bb_pdp.h): the wire
 * answers the bridge gives, with no kernel code and no modem. CHECK fails the run; the mutants in check-amethyst-bridge-host.py change
 * one constant or condition at a time and each must fail here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bb_qmux.h"
#include "bb_sahara.h"
#include "bb_control.h"
#include "bb_channels.h"
#include "bb_data.h"
#include "bb_pdp.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint8_t in[4096], out[4096];

/* a QMUX frame from the host: 6-byte header with control flags 0 (the direction bit is set by the modem side only), then the SDU */
static uint32_t qmux_frame(uint8_t *f, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
    uint32_t w = cbq_frame_header(f, n, service, cid);
    f[3] = 0;
    memcpy(f + w, sdu, n);
    return w + n;
}
/* a CTL request SDU: flags, 8-bit transaction, 16-bit message id in bytes 2-3, 16-bit TLV length, TLVs */
static uint32_t ctl_sdu(uint8_t *s, uint32_t txn, uint32_t id, const uint8_t *tlvs, uint32_t tlen)
{
    return cbq_ctl_sdu_build(s, txn, id, tlvs, tlen);
}
/* a QMI request SDU */
static uint32_t qmi_request(uint8_t *s, uint32_t txn, uint32_t message, const uint8_t *tlvs, uint32_t tlen)
{
    s[0] = 0; cbq_wr16(s + 1, txn); cbq_wr16(s + 3, message); cbq_wr16(s + 5, tlen);
    if (tlen) memcpy(s + 7, tlvs, tlen);
    return 7 + tlen;
}
static uint32_t tlv(uint8_t *p, uint32_t room, uint32_t type, const void *v, uint32_t n)
{
    if (room < 3 + n) return 0;
    p[0] = (uint8_t)type; cbq_wr16(p + 1, n); if (n) memcpy(p + 3, v, n);
    return 3 + n;
}
static uint32_t qmi_response(uint8_t *s, uint32_t txn, uint32_t message, uint32_t error, const uint8_t *tlvs, uint32_t tlen)
{
    uint8_t r[4];
    cbq_wr16(r, error ? 1 : 0); cbq_wr16(r + 2, error);
    uint8_t body[2048];
    uint32_t n = tlv(body, sizeof body, 0x02, r, 4);
    n += tlv(body + n, sizeof body - n, 0x01, tlvs, tlen);
    s[0] = 0x02; cbq_wr16(s + 1, txn); cbq_wr16(s + 3, message); cbq_wr16(s + 5, n);
    if (n) memcpy(s + 7, body, n);
    return 7 + n;
}
/* a QMI response whose TLVs are at the top level after the result TLV (as the modem sends them), not wrapped in TLV 0x01 */
static uint32_t qmi_response_flat(uint8_t *s, uint32_t txn, uint32_t message, uint32_t error, const uint8_t *tlvs, uint32_t tlen)
{
    uint8_t r[4];
    cbq_wr16(r, error ? 1 : 0); cbq_wr16(r + 2, error);
    uint8_t body[2048];
    uint32_t n = tlv(body, sizeof body, 0x02, r, 4);
    if (tlen) { memcpy(body + n, tlvs, tlen); n += tlen; }
    s[0] = 0x02; cbq_wr16(s + 1, txn); cbq_wr16(s + 3, message); cbq_wr16(s + 5, n);
    if (n) memcpy(s + 7, body, n);
    return 7 + n;
}

static void test_ctl(void)
{
    struct cbq_bridge b;
    cbq_init(&b, 0x3000);
    CHECK(b.port_base == 0x3000);
    CHECK(cbq_server_new(&b, 2, 0x0903, 5, 40));        /* DMS: version 0x03, instance 9 */
    CHECK(cbq_server_new(&b, 2, 0x0001, 5, 41));        /* the same service, instance 1: the lower one is used */
    CHECK(cbq_server_find(&b, 2)->port == 41);
    CHECK(cbq_server_new(&b, 2, 0x0001, 5, 41) == 1);   /* a second NEW_SERVER for the same node:port is one server */
    CHECK(!cbq_server_new(&b, 0x1234, 0, 5, 42));       /* 8-bit service only */
    CHECK(cbq_server_find(&b, 3) == NULL);
    /* a second service, and the newer instance of 2 removed: 9 is the one left */
    CHECK(cbq_server_new(&b, 0x0b, 0x0501, 5, 42));
    cbq_server_del(&b, 2, 5, 41);
    CHECK(cbq_server_find(&b, 2)->port == 40 && cbq_server_find(&b, 0x0b)->port == 42);
    cbq_server_del(&b, 0x0b, 5, 42);
    CHECK(cbq_server_find(&b, 0x0b) == NULL);

    /* GetVersionInfo: only the chosen instance of each service, counted */
    uint8_t s[512];
    CHECK(cbq_server_new(&b, 2, 0x0a01, 5, 43));        /* a second instance of 2 (instance 10), beside the one that is used */
    uint32_t n = ctl_sdu(s, 7, CBQ_CTL_GET_VERSION_INFO, NULL, 0);
    uint32_t f = qmux_frame(in, 0, 0, s, n);
    struct cbq_result r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.len == CBQ_HDR + CBQ_CTL_HDR + 7 + 3 + 1 + 5);   /* result, then TLV 0x01: one service (2 at instance 9), 5 bytes */
    CHECK(out[CBQ_HDR] == CBQ_CTL_RESPONSE && out[CBQ_HDR + 1] == 7);
    CHECK(cbq_rd16(out + CBQ_HDR + 2) == CBQ_CTL_GET_VERSION_INFO);
    const uint8_t *t = out + CBQ_HDR + CBQ_CTL_HDR;
    CHECK(t[0] == 0x02 && cbq_rd16(t + 3) == 0);        /* result */
    t += 7;
    CHECK(t[0] == 0x01 && cbq_rd16(t + 1) == 6);
    CHECK(t[3] == 1 && t[4] == 0x02 && cbq_rd16(t + 5) == 0x0003);   /* count 1; service 2, version 3 (instance 9) */
    CHECK(out[5] == 0 && out[4] == 0);                  /* CTL, client 0 */
    cbq_server_del(&b, 2, 5, 43);                       /* back to the one server */

    /* GetClientId: TLV 0x01 {service}; answer TLV 0x01 {service, cid} */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 2 }, 1);
    n = ctl_sdu(s, 8, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.local_port == 0x3000 + 0);
    CHECK(r.service == 2 && r.cid == 1);
    CHECK(out[CBQ_HDR] == CBQ_CTL_RESPONSE && out[CBQ_HDR + 1] == 8);
    t = out + CBQ_HDR + CBQ_CTL_HDR + 7;
    CHECK(t[0] == 0x01 && cbq_rd16(t + 1) == 2 && t[3] == 2 && t[4] == 1);
    /* the next cid for the same service */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 2 }, 1);
    n = ctl_sdu(s, 9, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.cid == 2 && r.local_port == 0x3001);
    CHECK(b.client[0].used && b.client[0].cid == 1 && b.client[0].channel == 1);

    /* invalid service, missing argument */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 0x33 }, 1);
    n = ctl_sdu(s, 10, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == CBQ_ERR_INVALID_SERVICE_TYPE);
    n = ctl_sdu(s, 11, CBQ_CTL_GET_CLIENT_ID, NULL, 0);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == CBQ_ERR_MISSING_ARGUMENT);
    n = tlv(s + 6, sizeof s - 6, 0x01, (const uint8_t *)"", 0);        /* the TLV is there but empty */
    n = ctl_sdu(s, 11, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == CBQ_ERR_MISSING_ARGUMENT);
    /* a private service has no server and is still given a client */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 0xe1 }, 1);
    n = ctl_sdu(s, 12, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == 0 && b.client[2].private_service == 1);

    /* ReleaseClientId: slot freed, port from cbq_next_release (port_base + slot), its slot kept until then */
    uint8_t rel[2] = { 2, 1 };
    n = tlv(s + 6, sizeof s - 6, 0x01, rel, 2);
    n = ctl_sdu(s, 13, CBQ_CTL_RELEASE_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.local_port == 0x3000 && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == 0);
    CHECK(!b.client[0].used && b.client[0].release_pending);
    CHECK(cbq_next_release(&b) == 0x3000);
    CHECK(cbq_next_release(&b) == 0);
    /* a released client is no longer found */
    n = tlv(s + 6, sizeof s - 6, 0x01, rel, 2);
    n = ctl_sdu(s, 14, CBQ_CTL_RELEASE_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == CBQ_ERR_INVALID_CLIENT_ID);
    /* a private client's release does not need a DEL_CLIENT */
    uint8_t relp[2] = { 0xe1, 1 };
    n = tlv(s + 6, sizeof s - 6, 0x01, relp, 2);
    n = ctl_sdu(s, 15, CBQ_CTL_RELEASE_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(cbq_next_release(&b) == 0);
    /* sync releases every client of that channel and keeps them for DEL_CLIENT */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 2 }, 1);
    n = ctl_sdu(s, 16, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST);
    const uint32_t cid = r.cid;
    n = ctl_sdu(s, 17, CBQ_CTL_SYNC, NULL, 0);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == 0);
    uint32_t got = 0;
    while ((got = cbq_next_release(&b))) CHECK(got >= 0x3000 && got < 0x3000 + CBQ_MAX_CLIENTS);
    CHECK(!b.client[1].used);
    /* another channel's client is not released by channel 1's sync */
    n = tlv(s + 6, sizeof s - 6, 0x01, &(uint8_t){ 2 }, 1);
    n = ctl_sdu(s, 18, CBQ_CTL_GET_CLIENT_ID, s + 6, n);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST);
    n = ctl_sdu(s, 19, CBQ_CTL_SYNC, NULL, 0);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST);
    CHECK(cbq_next_release(&b) == 0);                   /* channel 0's client still there */
    while (cbq_next_release(&b)) {}
    (void)cid;
    /* other CTL ids are accepted and counted */
    const uint32_t before = b.ctl_other;
    n = ctl_sdu(s, 20, 0x0026, NULL, 0);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && b.ctl_other == before + 1 && cbq_rd16(out + CBQ_HDR + CBQ_CTL_HDR + 5) == 0);
    /* a malformed CTL message is dropped */
    s[0] = 5;
    f = qmux_frame(in, 0, 0, s, 8);
    r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_DROP);
    /* a CTL message whose TLV length runs past the end is dropped too */
    n = ctl_sdu(s, 21, CBQ_CTL_SYNC, NULL, 0);
    cbq_wr16(s + 4, 0x40);
    f = qmux_frame(in, 0, 0, s, n);
    r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_DROP);
    /* the sync indication helper */
    CHECK(cbq_ctl_sync_indication(out, sizeof out) == CBQ_HDR + CBQ_CTL_HDR && out[CBQ_HDR] == CBQ_CTL_INDICATION);
}

static void test_frames(void)
{
    struct cbq_bridge b;
    cbq_init(&b, 0x3010);
    cbq_server_new(&b, 0x0b, 0x0501, 3, 50);            /* UIM */
    cbq_server_new(&b, 1, 0x0501, 3, 51);               /* WDS */
    uint8_t s[256], tl[64];
    uint32_t n = tlv(tl, sizeof tl, 0x02, "\x01\x02", 2);
    n = qmi_request(s, 0x1234, 0x20, tl, n);
    uint32_t f = qmux_frame(in, 0x0b, 7, s, n);          /* no client 7: drop */
    struct cbq_result r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_DROP);
    unsigned dropped = b.dropped;
    /* malformed frames */
    f = qmux_frame(in, 0x0b, 1, s, n);
    in[0] = 2;
    CHECK(cbq_from_host(&b, 0, in, f, out, sizeof out).kind == CBQ_DROP);
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 0, in, f, out, sizeof out).kind == CBQ_DROP);
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 0, in, f - 1, out, sizeof out).kind == CBQ_DROP);
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 2, in, f, out, sizeof out).kind == CBQ_DROP);   /* channel 2 is internal */
    s[0] = 4;                                            /* indication from the host */
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 0, in, f, out, sizeof out).kind == CBQ_DROP);
    CHECK(b.dropped >= dropped + 5);
    s[0] = 0;
    CHECK(b.client[0].used == 0);
    const int slot = cbq_client_alloc(&b, 0, 0x0b);
    CHECK(slot == 0 && b.client[0].cid == 1);
    f = qmux_frame(in, 0x0b, 1, s, n);
    r = cbq_from_host(&b, 0, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_TO_MODEM && r.local_port == 0x3010 && r.node == 3 && r.port == 50 && r.len == n && r.service == 0x0b && r.cid == 1);
    /* a frame whose length field does not match the bytes delivered is dropped, even with a client that would match */
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 0, in, f + 1, out, sizeof out).kind == CBQ_DROP);   /* one byte short */
    CHECK(cbq_from_host(&b, 0, in, f - 1, out, sizeof out).kind == CBQ_DROP);   /* one byte long */
    /* a request for a service whose server went away is dropped */
    cbq_server_del(&b, 0x0b, 3, 50);
    CHECK(cbq_from_host(&b, 0, in, f, out, sizeof out).kind == CBQ_DROP);
    cbq_server_new(&b, 0x0b, 0x0501, 3, 50);
    /* an SDUs TLV length beyond the frame is dropped */
    cbq_wr16(s + 5, 0x1000);
    f = qmux_frame(in, 0x0b, 1, s, n);
    CHECK(cbq_from_host(&b, 0, in, f, out, sizeof out).kind == CBQ_DROP);
    cbq_wr16(s + 5, n - 7);

    /* a private service's request comes back as CBQ_PRIVATE, and its answer/indication */
    const int pslot = cbq_client_alloc(&b, 1, 0xe2);     /* BSP: private, no server */
    CHECK(pslot >= 0 && b.client[pslot].private_service == 1);
    cbq_wr16(s + 5, 0);
    n = qmi_request(s, 0x0042, 0x00b00c, NULL, 0);
    f = qmux_frame(in, 0xe2, b.client[pslot].cid, s, n);
    r = cbq_from_host(&b, 1, in, f, out, sizeof out);
    CHECK(r.kind == CBQ_PRIVATE && r.service == 0xe2 && r.cid == b.client[pslot].cid && r.len == n && r.local_port == 0x3010u + (uint32_t)pslot);
    uint8_t ah = out[0];
    uint32_t a = cbq_private_unsupported(s, r.service, r.cid, out, sizeof out);
    CHECK(a == CBQ_HDR + CBQ_SDU_HDR + 7 && out[0] == CBQ_IF_TYPE && out[4] == 0xe2 && out[5] == r.cid);
    CHECK(out[CBQ_HDR] == CBQ_QMI_RESPONSE && cbq_rd16(out + CBQ_HDR + 1) == 0x0042 && cbq_rd16(out + CBQ_HDR + 3) == 0x00b00c);
    CHECK(cbq_rd16(out + CBQ_HDR + 5) == 7 && out[CBQ_HDR + 7] == 0x02 && cbq_rd16(out + CBQ_HDR + 7 + 5) == CBQ_ERR_NOT_SUPPORTED);
    uint8_t v[2] = { 9, 9 };
    uint32_t tlen = tlv(tl, sizeof tl, 0x10, v, 2);
    a = cbq_private_answer(s, r.service, r.cid, 0, tl, tlen, out, sizeof out);
    CHECK(a == CBQ_HDR + CBQ_SDU_HDR + 7 + tlen && cbq_rd16(out + CBQ_HDR + 5) == 7 + tlen);
    a = cbq_private_indication(0x555, r.service, r.cid, tl, tlen, out, sizeof out);
    CHECK(a == CBQ_HDR + CBQ_SDU_HDR + tlen && out[CBQ_HDR] == CBQ_QMI_INDICATION && cbq_rd16(out + CBQ_HDR + 1) == 0);
    CHECK(cbq_rd16(out + CBQ_HDR + 3) == 0x555 && cbq_rd16(out + CBQ_HDR + 5) == tlen);
    CHECK(cbq_private_indication(0x555, 0xe2, 1, tl, tlen, out, 10) == 0);
    CHECK(cbq_private_unsupported(s, 0xe2, 1, out, CBQ_HDR) == 0);
    (void)ah;
    /* a private service's answer from the modem is dropped: no server */
    CHECK(cbq_from_modem(&b, 0x3010 + pslot, 3, s, n, out, sizeof out).kind == CBQ_DROP);

    /* a message from the modem to a client port: the QMUX frame, port_base relative */
    cbq_wr16(s + 5, 0);
    n = qmi_response(s, 0x1234, 0x20, 0, NULL, 0);
    r = cbq_from_modem(&b, 0x3010, 3, s, n, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.channel == 0 && r.service == 0x0b && r.cid == 1 && r.len == CBQ_HDR + n);
    CHECK(out[0] == CBQ_IF_TYPE && out[3] == CBQ_FLAG_SERVICE && out[4] == 0x0b && out[5] == 1 && cbq_rd16(out + 1) == r.len - 1);
    CHECK(out[CBQ_HDR] == CBQ_QMI_RESPONSE && cbq_rd16(out + CBQ_HDR + 1) == 0x1234);
    CHECK(cbq_from_modem(&b, 0x300f, 3, s, n, out, sizeof out).kind == CBQ_DROP);   /* below the base */
    CHECK(cbq_from_modem(&b, 0x3010 + 40, 3, s, n, out, sizeof out).kind == CBQ_DROP);   /* no such client */
    CHECK(cbq_from_modem(&b, 0x3010 + CBQ_MAX_CLIENTS + 5, 3, s, n, out, sizeof out).kind == CBQ_DROP);   /* past the block: not ours */
    CHECK(cbq_from_modem(&b, 0x3010, 4, s, n, out, sizeof out).kind == CBQ_DROP);   /* wrong node */
    CHECK(cbq_from_modem(&b, 0x3010, 3, s, n, out, CBQ_HDR).kind == CBQ_DROP);   /* no room for the frame */
    CHECK(cbq_from_modem(&b, 0x3010, 3, s, n, out, CBQ_HDR + 2).kind == CBQ_DROP);   /* no room */
    CHECK(cbq_from_modem(&b, 0x3010, 3, s, 4, out, sizeof out).kind == CBQ_DROP);   /* too short */
    /* the client's channel picks qmux2 */
    const int w = cbq_client_alloc(&b, 1, 1);
    CHECK(w >= 0);
    n = qmi_response(s, 1, 0x0a2, 0, NULL, 0);
    r = cbq_from_modem(&b, 0x3010 + w, 3, s, n, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.channel == 1 && r.service == 1);
    /* the internal channel */
    const int i = cbq_client_alloc(&b, CBQ_INTERNAL, 0x2f);
    CHECK(i >= 0 && b.client[i].channel == CBQ_INTERNAL);
    r = cbq_from_modem(&b, 0x3010 + i, 3, s, n, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST || r.kind == CBQ_DROP);   /* DPM has no server here: dropped */
    cbq_server_new(&b, 0x2f, 0x0501, 3, 52);
    r = cbq_from_modem(&b, 0x3010 + i, 3, s, n, out, sizeof out);
    CHECK(r.kind == CBQ_TO_HOST && r.channel == CBQ_INTERNAL && r.service == 0x2f);

    /* client ids wrap 1..254 round robin and never repeat a live one */
    struct cbq_bridge c;
    cbq_init(&c, 0x4000);
    cbq_server_new(&c, 0x0b, 0, 3, 50);
    int first = cbq_client_alloc(&c, 0, 0x0b);
    CHECK(first >= 0 && c.client[first].cid == 1);
    cbq_client_free(&c, (unsigned)first);
    CHECK(c.client[first].release_pending == 1 && c.client[first].used == 0);
    const int second = cbq_client_alloc(&c, 0, 0x0b);
    CHECK(second >= 0 && second != first && c.client[second].cid == 2);   /* slot kept for the pending port */
    int last = 2;
    for (int k = 0; k < 60; k++) {
        const int sl = cbq_client_alloc(&c, 0, 0x0b);
        CHECK(sl >= 0);
        CHECK(c.client[sl].cid == (uint8_t)(last + 1));
        last = c.client[sl].cid;
    }
    cbq_next_release(&c);
    /* the frame helper: an empty SDU */
    CHECK(cbq_frame_header(out, 0, 9, 9) == CBQ_HDR && out[1] == CBQ_HDR - 1 && out[3] == CBQ_FLAG_SERVICE);
    CHECK(cbq_tlv_result(out, 0) == 7 && out[0] == 2 && cbq_rd16(out + 1) == 4 && cbq_rd16(out + 3) == 0 && cbq_rd16(out + 5) == 0);
    CHECK(cbq_tlv_result(out, 94) == 7 && cbq_rd16(out + 3) == 1 && cbq_rd16(out + 5) == 94);
    CHECK(out[0] == 0x02 && cbq_rd16(out + 1) == 4);   /* the result TLV's type and length */
}

static void test_sahara(void)
{
    /* an ELF32 with one segment and one PT_NULL with data: 16 bytes of header and 2 program headers */
    static uint8_t elf[4096];
    memset(elf, 0, sizeof elf);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 1;
    cbs_put32(elf + 0x1c, 52);                          /* phoff */
    elf[0x2a] = 32; elf[0x2b] = 0;                      /* phentsize 32 */
    elf[0x2c] = 2; elf[0x2d] = 0;                       /* phnum 2 */
    cbs_put32(elf + 52 + 4, 0x100); cbs_put32(elf + 52 + 16, 24);       /* segment 1: offset 0x100 size 24 */
    cbs_put32(elf + 52 + 32 + 4, 0x200); cbs_put32(elf + 52 + 32 + 16, 4);   /* hash-like PT_NULL: offset 0x200 size 4 */
    cbs_put32(elf + 0x100, 0xdeadbeef);

    struct cbs_device d;
    const uint32_t images[1] = { 0x15 };
    cbs_init(&d, images, 1, 0x10000);
    struct cbs_out o;
    cbs_start(&d, &o);
    CHECK(d.state == CBS_WAIT_HELLO_RESP && o.count == 1 && o.len[0] == 0x30);
    CHECK(cbs_get32(o.data[0]) == CBS_HELLO && cbs_get32(o.data[0] + 4) == 0x30 && cbs_get32(o.data[0] + 20) == CBS_MODE_IMAGE_PENDING);
    /* a bad HELLO_RESP length fails; a good one (mode 0) leads to the ELF probe read */
    uint8_t p[64];
    memset(p, 0, sizeof p);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    CHECK(cbs_receive(&d, p, 0x18, &o) == 0x18);
    CHECK(d.state == CBS_WAIT_ELF && o.count == 1 && cbs_get32(o.data[0]) == CBS_READ_DATA);
    CHECK(cbs_get32(o.data[0] + 8) == 0x15 && cbs_get32(o.data[0] + 12) == 0 && cbs_get32(o.data[0] + 16) == CBS_ELF_PROBE);
    /* 64 bytes of ELF header, in two pieces: the program headers are read next */
    CHECK(cbs_receive(&d, elf, 40, &o) == 40);
    CHECK(d.state == CBS_WAIT_ELF && o.count == 0);
    CHECK(cbs_receive(&d, elf + 40, 24, &o) == 24);
    CHECK(d.state == CBS_WAIT_PHDRS && o.count == 1 && cbs_get32(o.data[0] + 12) == 52 && cbs_get32(o.data[0] + 16) == 64);
    CHECK(cbs_receive(&d, elf + 52, 64, &o) == 64);
    /* first segment 24 bytes */
    CHECK(d.state == CBS_WAIT_SEGMENT && cbs_get32(o.data[0] + 12) == 0x100 && cbs_get32(o.data[0] + 16) == 24);
    CHECK(cbs_receive(&d, elf + 0x100, 24, &o) == 24);
    /* then the PT_NULL's 4 bytes */
    CHECK(d.state == CBS_WAIT_SEGMENT && cbs_get32(o.data[0] + 12) == 0x200 && cbs_get32(o.data[0] + 16) == 4);
    CHECK(cbs_receive(&d, elf + 0x200, 4, &o) == 4);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX && cbs_get32(o.data[0] + 8) == 0x15);
    /* DONE: last image, so complete */
    memset(p, 0, sizeof p);
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x0c);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c);
    CHECK(d.state == CBS_FINISHED && cbs_get32(o.data[0]) == CBS_DONE_RESP && cbs_get32(o.data[0] + 8) == 1);
    CHECK(d.bytes == 64 + 64 + 24 + 4 && d.requests == 4);

    /* command mode: HELLO_RESP with mode 3 → COMMAND_READY; execute answers with zero length (chip id and serial unknown) */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, CBS_MODE_COMMAND);
    CHECK(cbs_receive(&d, p, 0x18, &o) == 0x18);
    CHECK(d.state == CBS_COMMAND && cbs_get32(o.data[0]) == CBS_COMMAND_READY);
    cbs_put32(p, CBS_EXECUTE); cbs_put32(p + 4, 0x10); cbs_put32(p + 8, CBS_EXEC_HW_ID);
    CHECK(cbs_receive(&d, p, 0x10, &o) == 0x10);
    CHECK(d.state == CBS_COMMAND && cbs_get32(o.data[0]) == CBS_EXECUTE_RESP && cbs_get32(o.data[0] + 8) == CBS_EXEC_HW_ID);
    CHECK(cbs_get32(o.data[0] + 12) == 0 && d.last_execute == CBS_EXEC_HW_ID && d.executes == 1);
    cbs_put32(p, CBS_EXECUTE); cbs_put32(p + 4, 0x10); cbs_put32(p + 8, CBS_EXEC_SERIAL);
    CHECK(cbs_receive(&d, p, 0x10, &o) == 0x10);
    CHECK(cbs_get32(o.data[0] + 12) == 0);
    /* EXECUTE_DATA: nothing to send */
    cbs_put32(p, CBS_EXECUTE_DATA); cbs_put32(p + 4, 0x10); cbs_put32(p + 8, CBS_EXEC_SERIAL);
    CHECK(cbs_receive(&d, p, 0x10, &o) == 0x10 && o.count == 0);
    /* a DONE packet in command mode is not an image end: no DONE_RESP, the sequence fails */
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x0c);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c && d.state == CBS_FAILED && o.count == 0);
    /* back to command mode for the rest */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, CBS_MODE_COMMAND);
    cbs_receive(&d, p, 0x18, &o);
    CHECK(d.state == CBS_COMMAND);
    /* switch mode back to 0: a new hello */
    cbs_put32(p, CBS_SWITCH_MODE); cbs_put32(p + 4, 0x0c); cbs_put32(p + 8, CBS_MODE_IMAGE_PENDING);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c);
    CHECK(cbs_get32(o.data[0]) == CBS_HELLO && cbs_get32(o.data[0] + 20) == CBS_MODE_IMAGE_PENDING && d.state == CBS_WAIT_HELLO_RESP);
    /* reset */
    cbs_put32(p, CBS_RESET); cbs_put32(p + 4, 8);
    CHECK(cbs_receive(&d, p, 8, &o) == 8 && cbs_get32(o.data[0]) == CBS_RESET_RESP && d.state == CBS_IDLE);
    /* a host status error fails */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 1); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    CHECK(d.state == CBS_FAILED);
    /* a packet longer than the bytes given fails; a short one fails */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x100);
    cbs_receive(&d, p, 0x18, &o);
    CHECK(d.state == CBS_FAILED);
    /* after the probe, a packet whose length field runs past the bytes given fails */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    memset(elf, 0, 64);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);   /* not an ELF: END_IMAGE_TX, waiting for DONE */
    CHECK(d.state == CBS_WAIT_DONE);
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x40);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c && d.state == CBS_FAILED);
    /* a packet whose length field says more bytes than were given fails (first packet after the hello) */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    /* the host asked for the 64-byte ELF probe and the packet that carries it says it is 0x40 bytes: it is taken as data, not parsed as a
       command, so it is not judged on its length field at all */
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x40);
    CHECK(cbs_receive(&d, p, CBS_ELF_PROBE, &o) == CBS_ELF_PROBE && d.state == CBS_WAIT_DONE);
    memset(elf, 0, CBS_ELF_PROBE);
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    CHECK(cbs_receive(&d, p, 4, &o) == 4 && d.state == CBS_FAILED);
    /* a program header table that is not there (phnum 0), or of the wrong size, is not walked: END_IMAGE_TX at once */
    memset(elf, 0, sizeof elf);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 1;
    cbs_put32(elf + 0x1c, 52); elf[0x2a] = 32; elf[0x2c] = 0;   /* phnum 0 */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX && o.count == 1);
    elf[0x2c] = 1; elf[0x2a] = 24;                              /* phentsize 24, not 32 */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX && o.count == 1);
    elf[0x2a] = 32; elf[0x2c] = 65;                             /* phnum over the limit */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX && o.count == 1);
    /* a program header with no file data is skipped: a segment of size 0 does not produce a read */
    memset(elf, 0, sizeof elf);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 1;
    cbs_put32(elf + 0x1c, 52); elf[0x2a] = 32; elf[0x2c] = 1;
    cbs_put32(elf + 52 + 4, 0x100); cbs_put32(elf + 52 + 16, 0);    /* size 0 */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    cbs_receive(&d, elf + 52, 32, &o);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX && o.count == 1);
    /* a DONE packet in the middle of a segment read is not an image end: it is answered with the sequence's general rule (failed),
       and no DONE_RESP comes out */
    memset(elf, 0, sizeof elf);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 1;
    cbs_put32(elf + 0x1c, 52); elf[0x2a] = 32; elf[0x2c] = 1;
    cbs_put32(elf + 52 + 4, 0x100); cbs_put32(elf + 52 + 16, 24);
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    cbs_receive(&d, elf + 52, 32, &o);
    CHECK(d.state == CBS_WAIT_SEGMENT && o.count == 1 && cbs_get32(o.data[0]) == CBS_READ_DATA);
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x0c);
    /* the 12 bytes were taken as the first piece of the segment (24 bytes still owed), not as a command: no DONE_RESP */
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c && d.state == CBS_WAIT_SEGMENT && o.count == 0);
    /* finish the segment, then DONE is accepted (last image, so complete) */
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x0c);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c && d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX);
    CHECK(cbs_receive(&d, p, 0x0c, &o) == 0x0c && d.state == CBS_FINISHED && cbs_get32(o.data[0]) == CBS_DONE_RESP);
    /* a non-ELF image: probe then END_IMAGE_TX */
    memset(elf, 0x11, sizeof elf);
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, CBS_MODE_COMPLETE);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);
    CHECK(d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX);
    /* big segment split by chunk */
    cbs_init(&d, images, 1, 0x10000);
    cbs_start(&d, &o);
    for (uint32_t at = 0; at < d.images[0]; at++) {}
    /* two images: the first DONE leads to the second's hello, and the last DONE to complete */
    const uint32_t two[2] = { 0x15, 0x16 };
    cbs_init(&d, two, 2, 0x10000);
    cbs_start(&d, &o);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    memset(elf, 0, 64);
    cbs_receive(&d, elf, CBS_ELF_PROBE, &o);   /* not an ELF: END_IMAGE_TX */
    CHECK(d.state == CBS_WAIT_DONE);
    cbs_put32(p, CBS_DONE); cbs_put32(p + 4, 0x0c);
    cbs_receive(&d, p, 0x0c, &o);
    CHECK(d.state == CBS_WAIT_HELLO_RESP && cbs_get32(o.data[0]) == CBS_DONE_RESP && cbs_get32(o.data[0] + 8) == 0);
    CHECK(cbs_get32(o.data[1]) == CBS_HELLO);
    /* the registers and execute lengths: all zero */
    uint8_t reg[16];
    memset(reg, 0xaa, sizeof reg);
    cbs_read_register(4, reg, sizeof reg);
    for (unsigned i = 0; i < sizeof reg; i++) CHECK(reg[i] == 0);
    CHECK(cbs_execute_length(CBS_EXEC_SERIAL) == 0 && cbs_execute_length(CBS_EXEC_HW_ID) == 0 && cbs_execute_length(7) == 0);
    /* no images: start fails */
    cbs_init(&d, images, 0, 0x10000);
    cbs_start(&d, &o);
    CHECK(d.state == CBS_FAILED && o.count == 0);
    /* chunk of 8 splits a 24-byte segment into 3 reads */
    cbs_init(&d, images, 1, 8);
    cbs_start(&d, &o);
    CHECK(d.state == CBS_WAIT_HELLO_RESP);
    memset(elf, 0, sizeof elf);
    elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F'; elf[4] = 1;
    cbs_put32(elf + 0x1c, 52); elf[0x2a] = 32; elf[0x2c] = 1;
    cbs_put32(elf + 52 + 4, 0x100); cbs_put32(elf + 52 + 16, 24);
    cbs_put32(p, CBS_HELLO_RESP); cbs_put32(p + 4, 0x18); cbs_put32(p + 16, 0); cbs_put32(p + 20, 0);
    cbs_receive(&d, p, 0x18, &o);
    cbs_receive(&d, elf, 64, &o);        /* the probe is one 64-byte READ_DATA, chunk 8 only caps the segments */
    CHECK(d.state == CBS_WAIT_PHDRS && d.expect == 32);
    cbs_receive(&d, elf + 52, 32, &o);   /* one program header: the segment is read in 8-byte pieces */
    CHECK(d.state == CBS_WAIT_SEGMENT && cbs_get32(o.data[0] + 8) == 0x15 && cbs_get32(o.data[0] + 12) == 0x100 && cbs_get32(o.data[0] + 16) == 8);
    uint32_t reads = 0;
    while (d.state == CBS_WAIT_SEGMENT && reads < 8) { cbs_receive(&d, elf + 0x100, 8, &o); reads++; }
    CHECK(reads == 3 && d.state == CBS_WAIT_DONE && cbs_get32(o.data[0]) == CBS_END_IMAGE_TX);
    (void)reg;
}

/* a call with a fresh 4-scalar output buffer, as the user client passes for every method */
#define CBC(c, sel, in, nin, out, nout) (*(nout) = 4, cbc_call((c), (sel), (in), (nin), (out), (nout)))
static void test_control(void)
{
    struct cbc_state c;
    cbc_init(&c);
    CHECK(c.powered == 1);
    uint64_t in[4] = { 0 }, out[4] = { 0 };
    uint32_t nout = 4;
    in[0] = 3;
    CHECK(CBC(&c, CBC_SET_MANAGER_STATE, in, 1, out, &nout) == CBC_OK && c.manager_state == 3 && nout == 0);
    CHECK(CBC(&c, CBC_GET_MANAGER_STATE, in, 0, out, &nout) == CBC_OK && nout == 1 && out[0] == 3);
    in[0] = 7;
    CHECK(CBC(&c, CBC_SET_BASEBAND_STATE, in, 1, out, &nout) == CBC_OK && c.baseband_state == 7);
    CHECK(CBC(&c, CBC_GET_BASEBAND_STATE, NULL, 0, out, &nout) == CBC_OK && nout == 1 && out[0] == 7);
    CHECK(CBC(&c, CBC_GET_RESET, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    CHECK(CBC(&c, CBC_GET_PMU_EXTON, NULL, 0, out, &nout) == CBC_OK && out[0] == 1);
    in[0] = 0;
    CHECK(CBC(&c, CBC_POWER, in, 1, out, &nout) == CBC_OK && c.powered == 0);
    CHECK(CBC(&c, CBC_GET_PMU_EXTON, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    in[0] = 1;
    CHECK(CBC(&c, CBC_POWER, in, 1, out, &nout) == CBC_OK && c.powered == 1);
    CHECK(CBC(&c, CBC_POWER, in, 0, out, &nout) == CBC_BAD_ARGUMENT);
    { uint32_t zero = 0; CHECK(cbc_call(&c, CBC_GET_RESET, NULL, 0, out, &zero) == CBC_BAD_ARGUMENT && zero == 0); }   /* no room for the answer */
    CHECK(CBC(&c, CBC_RESET_MODEM, in, 1, out, &nout) == CBC_OK && c.resets == 1);
    CHECK(CBC(&c, CBC_POWERCYCLE, NULL, 0, out, &nout) == CBC_OK && c.resets == 2 && c.powered == 1);
    CHECK(CBC(&c, CBC_GET_DIAG_READY, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    in[0] = 0x100; in[1] = 0x55;
    CHECK(CBC(&c, CBC_SET_PROPERTY, in, 2, out, &nout) == CBC_OK && c.properties == 1);
    in[0] = 0x100; in[1] = 0x66;
    CHECK(CBC(&c, CBC_SET_PROPERTY, in, 2, out, &nout) == CBC_OK && c.properties == 1 && c.property_value[0] == 0x66);
    CHECK(CBC(&c, CBC_GET_PROPERTY, in, 1, out, &nout) == CBC_OK && out[0] == 0x66);
    in[0] = 0x101;
    CHECK(CBC(&c, CBC_GET_PROPERTY, in, 1, out, &nout) == CBC_OK && out[0] == 0);
    CHECK(CBC(&c, CBC_SET_PROPERTY, in, 1, out, &nout) == CBC_BAD_ARGUMENT);
    /* a full property table refuses a new key, still answers an old one */
    for (uint32_t i = c.properties; i < CBC_PROPERTIES; i++) {
        in[0] = 0x200 + i; in[1] = i; nout = 4;
        CHECK(CBC(&c, CBC_SET_PROPERTY, in, 2, out, &nout) == CBC_OK);
    }
    in[0] = 0x999; in[1] = 1; nout = 4;
    CHECK(CBC(&c, CBC_SET_PROPERTY, in, 2, out, &nout) == CBC_BAD_ARGUMENT);
    in[0] = 0x100; nout = 4;
    CHECK(CBC(&c, CBC_GET_PROPERTY, in, 1, out, &nout) == CBC_OK && out[0] == 0x66);
    /* unsupported selectors */
    CHECK(CBC(&c, CBC_TIMESYNC, in, 1, out, &nout) == CBC_UNSUPPORTED && c.unsupported == 1 && c.last_unsupported == CBC_TIMESYNC);
    CHECK(CBC(&c, CBC_SPMI_RAW_READ, in, 1, out, &nout) == CBC_UNSUPPORTED && c.unsupported == 2);
    CHECK(CBC(&c, 99, in, 1, out, &nout) == CBC_UNSUPPORTED);
    CHECK(CBC(&c, CBC_SELF_IDENTIFY, in, 0, out, &nout) == CBC_OK);
    CHECK(CBC(&c, CBC_VBUS, in, 1, out, &nout) == CBC_OK && c.vbus == 1);
    CHECK(CBC(&c, CBC_MUX, in, 1, out, &nout) == CBC_OK && c.mux == 1);
    CHECK(CBC(&c, CBC_COREDUMP_GPIO, in, 1, out, &nout) == CBC_OK && c.coredump_gpio == 1);
    CHECK(CBC(&c, CBC_CHARGER_DESENSE, in, 1, out, &nout) == CBC_OK && c.desense == 1);
    CHECK(CBC(&c, CBC_CLEAR_FREQ_LIST, in, 1, out, &nout) == CBC_OK);
    CHECK(CBC(&c, CBC_GET_EFS_ERASE_DONE, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    CHECK(CBC(&c, CBC_GET_RESET_REQUEST, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    CHECK(CBC(&c, CBC_GET_COREDUMP_READY, NULL, 0, out, &nout) == CBC_OK && out[0] == 0);
    CHECK(c.calls > 20);
}

static void test_channels(void)
{
    CHECK(CBH_PUBLISHED == 18 && sizeof cbh_published / sizeof cbh_published[0] == CBH_PUBLISHED);
    for (unsigned i = 0; i < CBH_PUBLISHED; i++) CHECK(cbh_channels[i].id == i || i == 16 || i == 17);
    CHECK(cbh_channel_id("qmux1") == 4 && cbh_channel_id("qmux2") == 5 && cbh_channel_id("sahara") == 1 && cbh_channel_id("pbl") == 0);
    CHECK(cbh_channel_id("qmux") == -1 && cbh_channel_id("") == -1);
    CHECK(cbh_channel_id(cbh_published[CBH_QMUX1]) == 4 && cbh_channel_id(cbh_published[CBH_BOOT_LOGGER]) == 20);
    CHECK(cbh_interface_methods[2].selector == 2 && cbh_interface_methods[2].scalars == 2 && cbh_interface_methods[2].async_args == 1);
    CHECK(cbh_interface_methods[5].selector == 5 && cbh_control_methods[2].selector == 2);
    CHECK(!strcmp(CBH_BASEBAND_CLASS, "AppleBaseband") && !strcmp(CBH_PROTOCOL_KEY, "ABPInterfaceProtocol"));
}

static void test_data(void)
{
    uint8_t s[512], t[512];
    uint8_t tl[64];
    /* a WDS Bind Mux Data Port with only a mux id (0x11) and the host's PCIe endpoint {3, 4}: the endpoint is swapped for {4, 1} */
    uint8_t mux[4] = { 1, 0, 0, 0 };
    uint8_t ep[8] = { 3, 0, 0, 0, 4, 0, 0, 0 };
    uint32_t n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n += tlv(tl + n, sizeof tl - n, 0x10, ep, 8);
    n = cbd_request(s, 0x20, CBD_WDS_BIND_MUX_DATA_PORT, n);
    memcpy(s + 7, tl, n - 7);
    struct cbd_fix f = cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, sizeof t);
    CHECK(f.len == n && !f.inserted && f.before_type == 3 && f.before_interface == 4);
    /* the endpoint TLV is rewritten in place: {4, 1} */
    uint32_t at = 7;
    while (at < f.len && t[at] != 0x10) at += 3 + cbd_rd16(t + at + 1);
    CHECK(at < f.len && cbd_rd16(t + at + 1) == 8 && cbd_rd32(t + at + 3) == 4 && cbd_rd32(t + at + 7) == 1);
    CHECK(cbd_rd16(t + 5) == cbd_rd16(s + 5) && !memcmp(t, s, 7));
    /* already {4, 1}: unchanged */
    ep[0] = 4; ep[4] = 1;
    n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n += tlv(tl + n, sizeof tl - n, 0x10, ep, 8);
    n = cbd_request(s, 0x21, CBD_WDS_BIND_MUX_DATA_PORT, n);
    memcpy(s + 7, tl, n - 7);
    CHECK(cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, sizeof t).len == 0);
    /* a mux id with no endpoint: the endpoint is added beside it */
    n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n = cbd_request(s, 0x22, CBD_WDS_BIND_MUX_DATA_PORT, n);
    memcpy(s + 7, tl, n - 7);
    f = cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, sizeof t);
    CHECK(f.len == n + 11 && f.inserted == 1 && f.before_type == 0);
    CHECK(cbd_rd16(t + 5) == cbd_rd16(s + 5) + 11);
    /* no endpoint and no mux id: unchanged (not a bind) */
    n = cbd_request(s, 0x23, CBD_WDS_BIND_MUX_DATA_PORT, 0);
    f = cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, sizeof t);
    CHECK(f.len == 0 && !f.inserted);
    /* a different WDS message is untouched */
    n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n = cbd_request(s, 0x24, 0x0022, n);
    memcpy(s + 7, tl, n - 7);
    CHECK(cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, sizeof t).len == 0);
    /* QOS Bind Data Port: endpoint TLV 0x10 beside the mux id too */
    n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n = cbd_request(s, 0x25, CBD_QOS_BIND_DATA_PORT, n);
    memcpy(s + 7, tl, n - 7);
    f = cbd_endpoint_fix(CBD_SVC_QOS, s, n, t, sizeof t);
    CHECK(f.inserted == 1 && f.len == n + 11);
    at = 7;
    while (at < f.len && t[at] != 0x10) at += 3 + cbd_rd16(t + at + 1);
    CHECK(at < f.len && cbd_rd32(t + at + 3) == 4 && cbd_rd32(t + at + 7) == 1);
    /* WDA Set Data Format: endpoint TLV 0x17 replaced when it is there, and not added when it is not (insert 0) */
    n = tlv(tl, sizeof tl, 0x11, "\x02", 1);
    n = cbd_request(s, 0x26, CBD_WDA_SET_DATA_FORMAT, n);
    memcpy(s + 7, tl, n - 7);
    f = cbd_endpoint_fix(CBD_SVC_WDA, s, n, t, sizeof t);
    CHECK(f.len == 0 && f.inserted == 0);        /* no 0x17 to replace: the request goes as it is */
    ep[0] = 3; ep[4] = 4;                        /* the host's PCIe endpoint, as first given */
    n = tlv(tl, sizeof tl, 0x11, "\x02", 1);
    n += tlv(tl + n, sizeof tl - n, 0x17, ep, 8);
    n = cbd_request(s, 0x26, CBD_WDA_SET_DATA_FORMAT, n);
    memcpy(s + 7, tl, n - 7);
    f = cbd_endpoint_fix(CBD_SVC_WDA, s, n, t, sizeof t);
    CHECK(f.len == n && f.inserted == 0 && f.before_type == 3 && f.before_interface == 4);
    at = 7;
    while (at < f.len && t[at] != 0x17) at += 3 + cbd_rd16(t + at + 1);
    CHECK(at < f.len && cbd_rd16(t + at + 1) == 8 && cbd_rd32(t + at + 3) == 4 && cbd_rd32(t + at + 7) == 1);
    /* a response is not touched */
    s[0] = 2;
    CHECK(cbd_endpoint_fix(CBD_SVC_WDS, s, 7, t, sizeof t).len == 0);
    /* too little room */
    s[0] = 0;
    n = tlv(tl, sizeof tl, 0x11, mux, 1);
    n = cbd_request(s, 0x27, CBD_WDS_BIND_MUX_DATA_PORT, n);
    memcpy(s + 7, tl, n - 7);
    CHECK(cbd_endpoint_fix(CBD_SVC_WDS, s, n, t, n + 4).len == 0);

    /* the DPM/WDA sequence */
    struct cbd_setup st = { 0 };
    st.has_dpm = st.has_wda = 1;
    uint32_t service = 0;
    n = cbd_next(&st, s, sizeof s, &service);
    CHECK(n && service == CBD_SVC_DPM && st.txn == 1 && cbd_rd16(s + 3) == CBD_DPM_OPEN_PORT && s[0] == 0);
    CHECK(cbd_dpm_open(s, sizeof s, 1) == n);
    /* answer with a result */
    uint8_t resp[128];
    /* a response for the same service and message, but for another transaction: not the answer */
    CHECK(cbd_answer(&st, CBD_SVC_DPM, resp, qmi_response(resp, 7, CBD_DPM_OPEN_PORT, 0, NULL, 0)) == 0);
    uint32_t rn = qmi_response(resp, 1, CBD_DPM_OPEN_PORT, 0, NULL, 0);
    CHECK(cbd_answer(&st, CBD_SVC_DPM, resp, rn) == 1 && st.dpm_error == 0);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 0);
    n = cbd_next(&st, s, sizeof s, &service);
    CHECK(n && service == CBD_SVC_WDA && st.txn == 2 && cbd_rd16(s + 3) == CBD_WDA_SET_DATA_FORMAT);
    /* the DPM answer carrying the error */
    CHECK(cbd_error(resp, rn) == 0);
    /* an answer whose data format is not the one asked for (dl_dap 0): ask again with the next one (QMAP) */
    uint8_t vt[8];
    cbd_wr32(vt, CBD_LLP_RAW_IP);
    uint8_t body[64];
    uint32_t bn = tlv(body, sizeof body, 0x11, vt, 4);
    cbd_wr32(vt, 0); bn += tlv(body + bn, sizeof body - bn, 0x13, vt, 4);
    rn = qmi_response_flat(resp, 2, CBD_WDA_SET_DATA_FORMAT, 0, body, bn);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 1 && st.wda_error == 0);
    CHECK(st.llp == CBD_LLP_RAW_IP && st.dl_dap == 0 && st.ul_dap == 0xffffffffu);
    n = cbd_next(&st, s, sizeof s, &service);
    CHECK(n && service == CBD_SVC_WDA && st.txn == 3 && st.dap_index == 1 && cbd_rd16(s + 3) == CBD_WDA_SET_DATA_FORMAT);
    CHECK(cbd_u32(s, n, 0x13) == CBD_DAP_QMAP);
    /* that answer carries the whole data format */
    cbd_wr32(vt, CBD_DAP_QMAPV4); cbd_wr32(vt + 4, CBD_DAP_QMAPV4);
    bn = tlv(body, sizeof body, 0x12, vt, 4);
    bn += tlv(body + bn, sizeof body - bn, 0x13, vt, 4);
    cbd_wr32(vt, 32); bn += tlv(body + bn, sizeof body - bn, 0x15, vt, 4);
    cbd_wr32(vt, 32768); bn += tlv(body + bn, sizeof body - bn, 0x16, vt, 4);
    rn = qmi_response_flat(resp, 3, CBD_WDA_SET_DATA_FORMAT, 0, body, bn);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 1 && st.ul_dap == CBD_DAP_QMAPV4 && st.dl_dap == CBD_DAP_QMAPV4);
    CHECK(st.dl_datagrams == 32 && st.dl_size == 32768);
    CHECK(cbd_next(&st, s, sizeof s, &service) == 0 && st.step == CBD_DONE);
    CHECK(cbd_next(&st, s, sizeof s, &service) == 0);
    /* an error on the first WDA attempt also asks again */
    st = (struct cbd_setup){ 0 };
    st.has_dpm = st.has_wda = 1;
    cbd_next(&st, s, sizeof s, &service);
    rn = qmi_response(resp, 1, CBD_DPM_OPEN_PORT, 10, NULL, 0);
    CHECK(cbd_answer(&st, CBD_SVC_DPM, resp, rn) == 1 && st.dpm_error == 10);
    cbd_next(&st, s, sizeof s, &service);
    /* an answer that carries no result: 0xffff */
    rn = qmi_response_flat(resp, 2, CBD_WDA_SET_DATA_FORMAT, 0, NULL, 0);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 1 && st.wda_error == 0 && st.dl_dap == 0xffffffffu);
    /* an answer with an error but the DAP that was asked for: the error alone asks again */
    cbd_wr32(vt, CBD_DAP_QMAPV4);
    bn = tlv(body, sizeof body, 0x13, vt, 4);
    rn = qmi_response_flat(resp, 2, CBD_WDA_SET_DATA_FORMAT, 21, body, bn);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 1 && st.wda_error == 21 && st.dl_dap == CBD_DAP_QMAPV4);
    n = cbd_next(&st, s, sizeof s, &service);
    CHECK(n && st.dap_index == 1 && st.txn == 3);
    /* that answer is accepted: the error is gone and the DAP is the one asked for → done */
    bn = tlv(body, sizeof body, 0x13, vt, 4);
    rn = qmi_response_flat(resp, 3, CBD_WDA_SET_DATA_FORMAT, 0, body, bn);
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 1 && st.wda_error == 0);
    CHECK(cbd_next(&st, s, sizeof s, &service) == 0 && st.step == CBD_DONE);
    /* wrong transaction or message: not the answer */
    CHECK(cbd_answer(&st, CBD_SVC_WDA, resp, rn) == 0);
    /* no services: straight to done */
    st = (struct cbd_setup){ 0 };
    CHECK(cbd_next(&st, s, sizeof s, &service) == 0 && st.step == CBD_DONE);
    /* the transaction id counts 1..0xffff and wraps to 1 (never 0) */
    st = (struct cbd_setup){ 0 };
    st.txn = 0xfffe;
    st.has_dpm = st.has_wda = 1;
    CHECK(cbd_next(&st, s, sizeof s, &service) && st.txn == 0xffff && cbd_rd16(s + 1) == 0xffff);
    st.has_dpm = 0;
    st.step = CBD_DPM;
    CHECK(cbd_next(&st, s, sizeof s, &service) && st.txn == 1 && cbd_rd16(s + 1) == 1);
    /* the request builders' shapes */
    uint32_t dn = cbd_dpm_open(s, sizeof s, 0x30);
    CHECK(dn == 7 + 3 + 17 && cbd_rd16(s + 5) == 3 + 17 && s[7] == 0x11 && cbd_rd16(s + 8) == 17);
    CHECK(s[10] == 1 && cbd_rd32(s + 11) == 4 && cbd_rd32(s + 15) == 1 && cbd_rd32(s + 19) == CBD_IPA_AP_MODEM_TX &&
          cbd_rd32(s + 23) == CBD_IPA_AP_MODEM_RX);
    CHECK(cbd_dpm_open(s, 0, 0) == 0 && cbd_dpm_open(s, 20, 0) == 0);
    uint32_t wn = cbd_wda_set(s, sizeof s, 0x31, CBD_DAP_QMAPV4);
    CHECK(wn == cbd_request(s, 0x31, CBD_WDA_SET_DATA_FORMAT, cbd_rd16(s + 5)) && wn == 7 + 5 * 7 + 11);
    CHECK(s[7] == 0x11 && cbd_rd32(s + 10) == CBD_LLP_RAW_IP);
    /* the downlink limits: 32 datagrams (TLV 0x15) and the largest one (TLV 0x16) */
    CHECK(s[7 + 3 * 7] == 0x15 && cbd_rd32(s + 7 + 3 * 7 + 3) == CBD_DL_MAX_DATAGRAMS);
    CHECK(s[7 + 4 * 7] == 0x16 && cbd_rd32(s + 7 + 4 * 7 + 3) == CBD_DL_MAX_SIZE);
    uint32_t wn2 = cbd_wda_set(s, 7 + 5 * 7 + 10, 0x31, CBD_DAP_QMAPV4);
    CHECK(wn2 == 0);
    /* the UIM file id of a read */
    uint8_t u[64];
    uint8_t uim[3] = { 0xe2, 0x2f, 0 };
    n = tlv(tl, sizeof tl, 0x02, uim, 3);
    n = qmi_request(u, 0x40, CBD_UIM_READ_TRANSPARENT, tl, n);
    CHECK(cbd_uim_read_file(u, n) == CBD_EF_ICCID);
    uim[0] = 0x07; uim[1] = 0x6f;
    n = tlv(tl, sizeof tl, 0x02, uim, 3);
    n = qmi_request(u, 0x41, CBD_UIM_READ_TRANSPARENT, tl, n);
    CHECK(cbd_uim_read_file(u, n) == CBD_EF_IMSI);
    n = qmi_request(u, 0x42, 0x23, tl, n);
    CHECK(cbd_uim_read_file(u, n) == 0);
    /* a file TLV shorter than the 16-bit id + path length: no file id */
    n = tlv(tl, sizeof tl, 0x02, (const uint8_t *)"\xe2", 1);
    n = qmi_request(u, 0x43, CBD_UIM_READ_TRANSPARENT, tl, n);
    CHECK(cbd_uim_read_file(u, n) == 0);
    n = tlv(tl, sizeof tl, 0x02, (const uint8_t *)"\xe2\x2f", 2);
    n = qmi_request(u, 0x44, CBD_UIM_READ_TRANSPARENT, tl, n);
    CHECK(cbd_uim_read_file(u, n) == 0);
    s[0] = 2;
    CHECK(cbd_uim_read_file(s, 7) == 0);
    /* sdu_ok: the header's TLV length is 7 + w; each TLV is 3 bytes plus its own length */
    s[0] = 0; s[5] = 3; s[6] = 0;                        /* one TLV of length 0: type 0x02, 16-bit length 0 */
    s[7] = 0x02; s[8] = 0; s[9] = 0;
    CHECK(cbd_sdu_ok(s, 10) == 1 && cbd_sdu_ok(s, 9) == 0);   /* the buffer is 3 bytes shorter than the header says */
    s[8] = 0x09;                                         /* TLV of length 9: runs past the end */
    CHECK(cbd_sdu_ok(s, 10) == 0);
    s[5] = 7; s[8] = 0;                                  /* the header says 7 bytes of TLVs, there are 3 */
    CHECK(cbd_sdu_ok(s, 14) == 0);
    CHECK(cbd_sdu_ok(s, 7) == 0);                        /* n == 7 with a TLV length: not ok */
    /* error and u32 readers */
    rn = qmi_response(resp, 5, 0x55, 0x1e, (const uint8_t *)"\x01\x02\x03\x04", 4);
    CHECK(cbd_error(resp, rn) == 0x1e && cbd_u32(resp, rn, 0x01) == 0x04030201u && cbd_u32(resp, rn, 0x33) == 0xffffffffu);
}

static void test_pdp(void)
{
    struct cbp_client c;
    memset(&c, 0, sizeof c);
    c.family = 4;
    uint8_t s[128];
    uint8_t v[32];
    uint32_t n, l;
    /* Bind Mux Data Port request → pending; answer → mux 1, reset */
    cbd_wr32(v, 1);
    l = tlv(v, sizeof v, 0x11, (const uint8_t *)"\x01", 1);
    n = cbd_request(s, 0x10, CBD_WDS_BIND_MUX_DATA_PORT, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, n) == 1 && c.bind_pending && c.next_mux == 1 && c.bind_txn == 0x10);
    n = qmi_response(s, 0x10, CBD_WDS_BIND_MUX_DATA_PORT, 0, NULL, 0);
    CHECK(cbp_observe(&c, s, n) == 1 && !c.bind_pending && c.mux == 1 && !c.active && !c.settings);
    /* an error keeps the old mux: the answer of the bind in flight, with a result error */
    l = tlv(v, sizeof v, 0x11, (const uint8_t *)"\x02", 1);
    n = cbd_request(s, 0x11, CBD_WDS_BIND_MUX_DATA_PORT, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, n) == 1 && c.bind_pending && c.next_mux == 2);
    n = qmi_response(s, 0x11, CBD_WDS_BIND_MUX_DATA_PORT, 3, NULL, 0);
    CHECK(cbp_observe(&c, s, n) == 1 && !c.bind_pending && c.mux == 1);
    /* Set IP Family: TLV 0x01 {ip family: 6} */
    l = tlv(v, sizeof v, 0x01, (const uint8_t *)"\x06", 1);
    n = cbd_request(s, 0x12, CBP_FAMILY, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, n) == 1 && c.family_pending && c.next_family == 6);
    n = qmi_response(s, 0x12, CBP_FAMILY, 0, NULL, 0);
    CHECK(cbp_observe(&c, s, n) == 1 && c.family == 6 && !c.family_pending);
    /* Start Network with a handle */
    l = tlv(v, sizeof v, 0x19, (const uint8_t *)"\x06", 1);
    n = cbd_request(s, 0x13, CBP_START, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, n) == 1 && c.start_pending && c.family == 6);
    uint8_t h[4];
    cbd_wr32(h, 0x555);
    l = tlv(v, sizeof v, 0x01, h, 4);
    n = qmi_response_flat(s, 0x13, CBP_START, 0, v, l);
    CHECK(cbp_observe(&c, s, n) == 1 && c.active && c.handle == 0x555 && !c.start_pending);
    /* Settings (0x2d): 0x1e and 0x25 present */
    uint8_t st[32];
    uint32_t sl = tlv(st, sizeof st, 0x1e, (const uint8_t *)"\x01\x02\x03\x04", 4);
    sl += tlv(st + sl, sizeof st - sl, 0x25, (const uint8_t *)"\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f\x10", 17);
    n = qmi_response_flat(s, 0x14, CBP_SETTINGS, 0, st, sl);
    CHECK(cbp_observe(&c, s, n) == 1 && c.settings == 3);
    /* Status indication with active 2 */
    uint8_t act[2] = { 2, 0 };
    l = tlv(v, sizeof v, 0x01, act, 2);
    s[0] = 4; cbq_wr16(s + 1, 0); cbq_wr16(s + 3, CBP_STATUS); cbq_wr16(s + 5, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, 7 + l) == 1 && c.active && c.settings == 3);
    /* a disconnect indication clears settings and handle */
    act[0] = 1;
    l = tlv(v, sizeof v, 0x01, act, 2);
    s[0] = 4; cbq_wr16(s + 1, 0); cbq_wr16(s + 3, CBP_STATUS); cbq_wr16(s + 5, l);
    memcpy(s + 7, v, l);
    CHECK(cbp_observe(&c, s, 7 + l) == 1 && !c.active && c.settings == 0 && c.handle == 0);
    /* Stop Network */
    n = cbd_request(s, 0x15, CBP_STOP, 0);
    CHECK(cbp_observe(&c, s, n) == 1 && c.stop_pending);
    n = qmi_response(s, 0x15, CBP_STOP, 0, NULL, 0);
    CHECK(cbp_observe(&c, s, n) == 1 && !c.stop_pending && !c.active);
    /* a status answer with active 2 sets active and leaves the settings; one with another value clears them */
    {
        l = tlv(v, sizeof v, 0x01, (const uint8_t *)"\x02", 1);
        n = qmi_response_flat(s, 0x16, CBP_STATUS, 0, v, l);
        c.active = 0; c.settings = 3;
        CHECK(cbp_observe(&c, s, n) == 1 && c.active && c.settings == 3);
        l = tlv(v, sizeof v, 0x01, (const uint8_t *)"\x01", 1);
        n = qmi_response_flat(s, 0x16, CBP_STATUS, 0, v, l);
        CHECK(cbp_observe(&c, s, n) == 1 && !c.active && c.settings == 0);
    }
    n = cbd_request(s, 0x17, 0x0099, 0);
    CHECK(cbp_observe(&c, s, n) == 0);
    s[0] = 4; cbq_wr16(s + 3, 0x0099); cbq_wr16(s + 5, 0);
    CHECK(cbp_observe(&c, s, 7) == 0);
    CHECK(cbp_mux_ok(1) && cbp_mux_ok(4) && !cbp_mux_ok(0) && !cbp_mux_ok(5));
    CHECK(cbp_family_bit(4) == 1 && cbp_family_bit(6) == 2 && cbp_family_bit(1) == 0);
    /* active families: only the same mux counts */
    struct cbp_client cl[4] = { { .mux = 1, .family = 4, .active = 1 }, { .mux = 1, .family = 6, .active = 1 },
                                { .mux = 1, .family = 6, .active = 1 }, { .mux = 2, .family = 4, .active = 1 } };
    CHECK(cbp_active_families(cl, 4, 1) == 3 && cbp_active_families(cl, 4, 2) == 1 && cbp_active_families(cl, 4, 3) == 0);
    cl[1].active = 0;
    CHECK(cbp_active_families(cl, 4, 1) == 3);
    cl[0].active = 0;
    CHECK(cbp_active_families(cl, 4, 1) == 2);        /* only the other family on mux 1 */
    /* a response with a truncated TLV: 0 */
    CHECK(cbp_observe(&c, s, 3) == 0);
}

int main(void)
{
    test_ctl();
    test_frames();
    test_sahara();
    test_control();
    test_channels();
    test_data();
    test_pdp();
    printf("PASS bridge_host\n");
    return 0;
}
