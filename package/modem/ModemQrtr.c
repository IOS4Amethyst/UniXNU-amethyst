/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemQrtr.h"

static uint32_t le32(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}

static int emit(ModemQrtr *q, uint32_t type, uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length)
{
    uint8_t h[QCOM_QRTR_HEADER];
    if (!q->up || length > MODEM_QRTR_MAX_PACKET - QCOM_QRTR_HEADER || (length && !body)) {q->tx_refused++; return -1;}
    const uint32_t words[8] = {1, type, MODEM_QRTR_NODE, from, 0, length, node, port};
    for (unsigned i = 0; i < 8; ++i) put32(h + 4 * i, words[i]);
    if (q->ops.send(q->ops.context, h, body, length)) {q->tx_refused++; return -1;}
    q->tx++;
    return 0;
}

static int control(ModemQrtr *q, uint32_t command, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint8_t body[20];
    const uint32_t words[5] = {command, a, b, c, d};
    for (unsigned i = 0; i < 5; ++i) put32(body + 4 * i, words[i]);
    return emit(q, command, QCOM_QRTR_PORT_CTRL, q->remote, QCOM_QRTR_PORT_CTRL, body, sizeof body);
}

static int announce(ModemQrtr *q, uint32_t i)
{
    return control(q, QCOM_QRTR_NEW_SERVER, q->published[i].service, q->published[i].instance, MODEM_QRTR_NODE, q->published[i].port);
}

static void forget(ModemQrtr *q)
{
    while (q->servers) {
        q->servers--;
        q->ops.service(q->ops.context, q->server[q->servers].service, q->server[q->servers].instance, q->server[q->servers].node,
                       q->server[q->servers].port, 0);
    }
}

void modem_qrtr_init(ModemQrtr *q, const ModemQrtrOps *ops)
{
    *q = (ModemQrtr){0};
    q->ops = *ops;
    q->remote = QCOM_QRTR_NODE_BROADCAST;
}

void modem_qrtr_link(ModemQrtr *q, int up)
{
    forget(q);
    q->remote = QCOM_QRTR_NODE_BROADCAST;
    q->hello_received = 0;
    q->up = up != 0;
    q->hello_sent = up && !control(q, QCOM_QRTR_HELLO, 0, 0, 0, 0);
}

int modem_qrtr_publish(ModemQrtr *q, uint32_t service, uint32_t instance, uint32_t port)
{
    if (!service || !port || port >= QCOM_QRTR_PORT_CTRL || q->published_count == MODEM_QRTR_PUBLISHED) return -1;
    const uint32_t i = q->published_count++;
    q->published[i].service = service; q->published[i].instance = instance; q->published[i].port = port;
    return q->hello_received ? announce(q, i) : 0;
}

int modem_qrtr_send(ModemQrtr *q, uint32_t from, uint32_t node, uint32_t port, const void *body, uint32_t length)
{
    return emit(q, QCOM_QRTR_DATA, from, node, port, body, length);
}
int modem_qrtr_close_port(ModemQrtr *q, uint32_t port) {return control(q, QCOM_QRTR_DEL_CLIENT, MODEM_QRTR_NODE, port, 0, 0);}

uint32_t modem_qrtr_service_at(const ModemQrtr *q, uint32_t node, uint32_t port)
{
    for (uint32_t i = 0; i < q->servers; ++i) if (q->server[i].node == node && q->server[i].port == port) return q->server[i].service;
    return 0;
}

static void server(ModemQrtr *q, const uint8_t *w, int add)
{
    const uint32_t service = le32(w), instance = le32(w + 4), node = le32(w + 8), port = le32(w + 12);
    uint32_t i = 0;
    if (!service || !port || node != q->remote) return;   /* the end of a listing, or not the modem's own */
    while (i < q->servers && (q->server[i].node != node || q->server[i].port != port)) ++i;
    if (i < q->servers) {
        if (add && q->server[i].service == service && q->server[i].instance == instance) return;
        const uint32_t old = q->server[i].service, old_instance = q->server[i].instance;
        q->server[i] = q->server[--q->servers];
        q->ops.service(q->ops.context, old, old_instance, node, port, 0);
    }
    if (!add) return;
    if (q->servers == MODEM_QRTR_SERVICES) {q->services_dropped++; return;}
    i = q->servers++;
    q->server[i].service = service; q->server[i].instance = instance; q->server[i].node = node; q->server[i].port = port;
    q->ops.service(q->ops.context, service, instance, node, port, 1);
}

void modem_qrtr_receive(ModemQrtr *q, const uint8_t *p, uint32_t length)
{
    if (length < QCOM_QRTR_HEADER || le32(p) != 1) {q->rx_bad++; return;}
    const uint32_t type = le32(p + 4), node = le32(p + 8), from = le32(p + 12), confirm = le32(p + 16), size = le32(p + 20);
    const uint32_t to_node = le32(p + 24), port = le32(p + 28);
    const uint8_t *body = p + QCOM_QRTR_HEADER;
    if (size > length - QCOM_QRTR_HEADER) {q->rx_bad++; return;}
    q->rx++;
    if (type == QCOM_QRTR_DATA) {
        if (!q->hello_received || node != q->remote) {q->rx_bad++; return;}
        q->ops.data(q->ops.context, port, node, from, body, size);
        if (confirm) {
            uint8_t resume[20] = {0};
            put32(resume, QCOM_QRTR_RESUME_TX); put32(resume + 4, to_node); put32(resume + 8, port);
            if (!emit(q, QCOM_QRTR_RESUME_TX, port, node, from, resume, sizeof resume)) q->resumes++;
        }
        return;
    }
    if (size < 4 || le32(body) != type) {q->rx_bad++; return;}
    switch (type) {
    case QCOM_QRTR_HELLO:
        if (node == MODEM_QRTR_NODE || node == QCOM_QRTR_NODE_BROADCAST) {q->rx_bad++; return;}
        if (q->hello_received && node != q->remote) forget(q);
        q->remote = node;
        if (!q->hello_sent) q->hello_sent = !control(q, QCOM_QRTR_HELLO, 0, 0, 0, 0);
        q->hello_received = 1;
        for (uint32_t i = 0; i < q->published_count; ++i) announce(q, i);
        break;
    case QCOM_QRTR_NEW_SERVER:
    case QCOM_QRTR_DEL_SERVER:
        if (size >= 20 && q->hello_received) server(q, body + 4, type == QCOM_QRTR_NEW_SERVER);
        break;
    case QCOM_QRTR_BYE:
        forget(q);
        q->hello_received = 0;
        break;
    default: break;
    }
}
