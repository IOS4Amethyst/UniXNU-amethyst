/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The modem's file service (QRTR service 4096, instance 1): TFTP as linux-msm/tqftpserv speaks it (RFC 1350, 2347-2349, 7440), after
 * marble's MarbleModemTftp. Reads come from the caller's file function (ModemFiles.c: the phone's firmware partition, read only). The one
 * writable name is the modem's own probe, server_check.txt, kept in RAM. */
#ifndef AMETHYST_MODEM_TFTP_H
#define AMETHYST_MODEM_TFTP_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MODEM_TFTP_SERVICE 4096u
#define MODEM_TFTP_INSTANCE 1u
#define MODEM_TFTP_SESSIONS 4u
#define MODEM_TFTP_BLOCK 7680u
#define MODEM_TFTP_WINDOW 4u
#define MODEM_TFTP_IDLE_MS 15000u

typedef int (*ModemTftpSend)(void *context, uint32_t port, uint32_t node, uint32_t to, const uint8_t *data, uint32_t length);
/* The bytes of a file below image/ (they stay valid until the sessions are reset), 0 when there is none. */
typedef const uint8_t *(*ModemTftpFile)(void *context, const char *name, uint32_t *size);
typedef struct {
    uint32_t node, peer, size, start, span, block, window, last, touched;
    const uint8_t *data;
    uint8_t used, write, final, begun;
} ModemTftpSession;
typedef struct {
    uint32_t port;                    /* requests on port, sessions on port + 1 + index */
    ModemTftpSend send;
    ModemTftpFile file;
    void *context;
    ModemTftpSession session[MODEM_TFTP_SESSIONS];
    uint8_t probe[512], frame[MODEM_TFTP_BLOCK + 4];
    uint32_t probe_size;
    uint8_t probe_valid;
    uint32_t requests, served, missing, refused, bytes;
    char last_missing[64];
} ModemTftp;
void modem_tftp_init(ModemTftp *t, uint32_t port, ModemTftpSend send, ModemTftpFile file, void *context);
void modem_tftp_receive(ModemTftp *t, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length, uint32_t now_ms);
void modem_tftp_poll(ModemTftp *t, uint32_t now_ms);
void modem_tftp_reset(ModemTftp *t);
#ifdef __cplusplus
}
#endif
#endif
