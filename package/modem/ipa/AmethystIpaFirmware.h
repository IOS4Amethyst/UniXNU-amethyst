/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stages the IPA/GSI firmware (ipa_fws, PAS id 15) for the secure world. Forked from the marble port's MarbleIpaFirmware.h.
 * The region is the one Xiaomi's devicetree gives the IPA driver (volcano-ipa.dtsi:30 -> volcano-reserved-memory.dtsi:155-158,
 * ipa_gsi_mem), not ipa_fw_mem (0x9ea80000 + 0x10000), which mainline devicetrees use. */
#ifndef AMETHYST_IPA_FIRMWARE_H
#define AMETHYST_IPA_FIRMWARE_H
#include "QcomMdt.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AIPA_FW_BASE 0x9ea90000ull
#define AIPA_FW_SIZE 0xa000u
#define AIPA_FW_PAS 15u
/* Fills AIPA_FW_SIZE bytes of ordinary scratch memory with the image as it must appear at AIPA_FW_BASE. The caller then does, in
 * this order: PAS init_image(15, metadata from qcom_mdt_metadata), mem_setup(15, AIPA_FW_BASE, qcom_mdt_span), copy scratch to
 * AIPA_FW_BASE, auth_and_reset(15). Reads through the callback only. Returns a QcomMdt code. */
/* Joins the split firmware (ipa_fws.bNN = piece NN). headers: the start of ipa_fws.mdt. Returns a QcomMdt code, *size the joined bytes. */
int aipa_firmware_join(const uint8_t *headers, size_t bytes, QcomMdtPieceRead read, void *context, uint8_t *joined, size_t capacity,
                       uint64_t *size);
int aipa_firmware_stage(QcomMdtImage *mdt, uint64_t file_size, QcomMdtRead read, void *context, uint8_t *scratch, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
