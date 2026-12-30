/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemTftp.h"
#include <string.h>

enum {OpRead = 1, OpWrite = 2, OpData = 3, OpAck = 4, OpError = 5, OpOack = 6};
enum {ErrOther = 0, ErrMissing = 1, ErrAccess = 2, ErrFull = 3, ErrIllegal = 4, ErrOption = 8};
enum {OptBlock, OptTimeout, OptSize, OptWindow, OptLength, OptSeek, Options};
static const char *const kOption[Options] = {"blksize", "timeoutms", "tsize", "wsize", "rsize", "seek"};

void modem_tftp_init(ModemTftp *t, uint32_t port, ModemTftpSend send, ModemTftpFile file, void *context)
{
    memset(t, 0, sizeof *t);
    t->port = port; t->send = send; t->file = file; t->context = context;
}

void modem_tftp_reset(ModemTftp *t) {memset(t->session, 0, sizeof t->session);}

void modem_tftp_poll(ModemTftp *t, uint32_t now)
{
    for (uint32_t i = 0; i < MODEM_TFTP_SESSIONS; ++i)
        if (t->session[i].used && now - t->session[i].touched >= MODEM_TFTP_IDLE_MS) t->session[i].used = 0;
}

static int out(ModemTftp *t, uint32_t port, uint32_t node, uint32_t to, const uint8_t *d, uint32_t n) {return t->send(t->context, port, node, to, d, n);}
static void error(ModemTftp *t, uint32_t port, uint32_t node, uint32_t to, uint8_t code)
{
    const uint8_t e[] = {0, OpError, 0, code, 'n', 'o', 0};
    if (code != ErrMissing) t->refused++;
    out(t, port, node, to, e, sizeof e);
}
static void ack(ModemTftp *t, const ModemTftpSession *s, uint32_t port, uint32_t block)
{
    const uint8_t a[4] = {0, OpAck, (uint8_t)(block >> 8), (uint8_t)block};
    out(t, port, s->node, s->peer, a, sizeof a);
}

/* Sends the window that starts at block first. */
static void window(ModemTftp *t, ModemTftpSession *s, uint32_t port, uint32_t first)
{
    for (uint32_t i = 0; i < s->window; ++i) {
        const uint32_t block = first + i;
        const uint64_t at = (uint64_t)(block - 1) * s->block;
        if (at > s->span || block > 0xffff) {s->used = 0; return;}
        const uint32_t left = s->span - (uint32_t)at, n = left < s->block ? left : s->block;
        t->frame[0] = 0; t->frame[1] = OpData; t->frame[2] = (uint8_t)(block >> 8); t->frame[3] = (uint8_t)block;
        if (n) memcpy(t->frame + 4, s->data + s->start + at, n);
        if (out(t, port, s->node, s->peer, t->frame, n + 4)) {s->used = 0; return;}
        t->bytes += n;
        s->begun = 1;
        s->last = block;
        s->final = n < s->block;
        if (s->final) return;
    }
}

/* One NUL-terminated field of the request; null at the end. */
static const char *field(const uint8_t *d, uint32_t n, uint32_t *at)
{
    const uint32_t begin = *at;
    while (*at < n && d[*at]) ++*at;
    if (*at >= n) return 0;
    ++*at;
    return (const char *)d + begin;
}
static int same(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        const char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static int number(const char *s, uint32_t *v)
{
    uint64_t x = 0;
    if (!*s) return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return -1;
        x = x * 10 + (uint32_t)(*s - '0');
        if (x > UINT32_MAX) return -1;
    }
    *v = (uint32_t)x;
    return 0;
}

static void request(ModemTftp *t, uint32_t node, uint32_t from, const uint8_t *d, uint32_t n, uint32_t now)
{
    static const char kImage[] = "/readonly/firmware/image/", kProbe[] = "/readwrite/server_check.txt";
    const int write = d[1] == OpWrite;
    uint32_t at = 2, given = 0, value[Options] = {512, 1000, 0, 1, 0, 0};
    t->requests++;
    const char *path = field(d, n, &at), *mode = path ? field(d, n, &at) : 0;
    if (!mode || !same(mode, "octet")) {error(t, t->port, node, from, ErrIllegal); return;}
    while (at < n) {
        const char *key = field(d, n, &at), *text = key ? field(d, n, &at) : 0;
        if (!text) {error(t, t->port, node, from, ErrOption); return;}
        for (uint32_t k = 0; k < Options; ++k) {
            if (!same(key, kOption[k])) continue;
            if ((given & 1u << k) || number(text, &value[k])) {error(t, t->port, node, from, ErrOption); return;}
            given |= 1u << k;
        }
    }
    if (value[OptBlock] < 8 || !value[OptWindow] || (write && (value[OptSeek] || value[OptSize] > sizeof t->probe))) {
        error(t, t->port, node, from, ErrOption); return;
    }
    if (value[OptBlock] > MODEM_TFTP_BLOCK) value[OptBlock] = MODEM_TFTP_BLOCK;
    if (value[OptWindow] > MODEM_TFTP_WINDOW) value[OptWindow] = MODEM_TFTP_WINDOW;
    if (write) value[OptWindow] = 1;

    uint32_t slot = MODEM_TFTP_SESSIONS;
    for (uint32_t i = 0; i < MODEM_TFTP_SESSIONS; ++i) {
        if (t->session[i].used && t->session[i].node == node && t->session[i].peer == from) {slot = i; break;}
        if (!t->session[i].used && slot == MODEM_TFTP_SESSIONS) slot = i;
    }
    if (slot == MODEM_TFTP_SESSIONS) {error(t, t->port, node, from, ErrOther); return;}
    ModemTftpSession *s = &t->session[slot];
    const uint32_t port = t->port + 1 + slot;
    memset(s, 0, sizeof *s);
    uint32_t size = 0;
    if (same(path, kProbe)) {
        if (!write && !t->probe_valid) {t->missing++; error(t, port, node, from, ErrMissing); return;}
        if (write) {
            for (uint32_t i = 0; i < MODEM_TFTP_SESSIONS; ++i)
                if (t->session[i].used && t->session[i].data == t->probe) {error(t, port, node, from, ErrAccess); return;}
            t->probe_valid = 0;
            t->probe_size = 0;
        }
        s->data = t->probe;
        size = t->probe_size;
    } else {
        if (write) {error(t, port, node, from, ErrAccess); return;}
        s->data = strncmp(path, kImage, sizeof kImage - 1) ? 0 : t->file(t->context, path + sizeof kImage - 1, &size);
        if (!s->data) {
            t->missing++;
            strlcpy(t->last_missing, path, sizeof t->last_missing);
            error(t, port, node, from, ErrMissing);
            return;
        }
    }
    if (value[OptSeek] > size) {error(t, port, node, from, ErrOption); return;}
    s->node = node; s->peer = from; s->size = size; s->start = value[OptSeek]; s->span = size - s->start;
    if ((given & 1u << OptLength) && value[OptLength] < s->span) s->span = value[OptLength];
    s->block = value[OptBlock]; s->window = value[OptWindow]; s->touched = now; s->write = (uint8_t)write; s->used = 1;
    if (s->span / s->block >= 0xffff) {s->used = 0; error(t, port, node, from, ErrOption); return;}
    if (!write) {t->served++; value[OptSize] = size;}
    if (given) {
        uint8_t o[160];
        uint32_t k = 2;
        o[0] = 0; o[1] = OpOack;
        for (uint32_t i = 0; i < Options; ++i) {
            if (!(given & 1u << i)) continue;
            const uint32_t len = (uint32_t)strlen(kOption[i]) + 1;   /* at most 10 + 11 bytes an option: fits */
            char digits[10];
            uint32_t v = value[i], c = 0;
            memcpy(o + k, kOption[i], len);
            k += len;
            do {digits[c++] = (char)('0' + v % 10); v /= 10;} while (v);
            while (c) o[k++] = (uint8_t)digits[--c];
            o[k++] = 0;
        }
        if (out(t, port, node, from, o, k)) s->used = 0;
    } else if (write) {
        ack(t, s, port, 0);
    } else {
        window(t, s, port, 1);
    }
}

void modem_tftp_receive(ModemTftp *t, uint32_t port, uint32_t node, uint32_t from, const uint8_t *d, uint32_t n, uint32_t now)
{
    if (n < 4 || d[0]) return;
    if (port == t->port) {
        if (d[1] == OpRead || d[1] == OpWrite) request(t, node, from, d, n, now);
        return;
    }
    if (port < t->port + 1 || port - t->port - 1 >= MODEM_TFTP_SESSIONS) return;
    ModemTftpSession *s = &t->session[port - t->port - 1];
    if (!s->used || s->node != node || s->peer != from) return;
    const uint32_t block = (uint32_t)d[2] << 8 | d[3];
    s->touched = now;
    if (d[1] == OpError) {s->used = 0; return;}
    if (s->write) {
        if (d[1] != OpData) return;
        if (block == s->last && block) {ack(t, s, port, block); return;}   /* a repeated block */
        if (block != s->last + 1 || n - 4 > s->block || n - 4 > sizeof t->probe - t->probe_size) {
            error(t, port, node, from, ErrFull); s->used = 0; return;
        }
        memcpy(t->probe + t->probe_size, d + 4, n - 4);
        t->probe_size += n - 4;
        s->last = block;
        ack(t, s, port, block);
        if (n - 4 < s->block) {t->probe_valid = 1; s->used = 0;}
        return;
    }
    if (d[1] != OpAck || n != 4 || block > s->last || (block == 0 && s->begun)) return;
    if (s->last - block >= s->window) return;                              /* an old one */
    if (block == s->last && s->final) {s->used = 0; return;}
    window(t, s, port, block + 1);                                          /* the next window, or again from the block that was lost */
}
