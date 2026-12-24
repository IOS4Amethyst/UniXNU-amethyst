/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stands in for AmethystModem.cpp in builds without the modem driver: the kernel's linker needs every weak symbol defined. The modem is never
 * wanted, and its doorbell is ignored. */
#include <stdint.h>
int amethyst_modem_wanted(void);
int amethyst_modem_wanted(void) {return 0;}
void amethyst_modem_doorbell(uint32_t signal);
void amethyst_modem_doorbell(uint32_t signal) {(void)signal;}
