/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The WCN6750's Bluetooth firmware, by the names btqca.c asks for, from the GPU add-on in RAM (the way the Wi-Fi firmware comes,
 * AmethystWifiAddonFiles.cpp). Nothing is read from storage. The first version took a WCN7850's names (hmtbtfw, hmtnv) and refused all of these. */
#include <string.h>
#include <sys/errno.h>
#include <IOKit/IOLib.h>
#include "BluetoothFirmware.h"
#include "bluetooth/AmethystBtPolicy.h"
extern int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) __attribute__((weak_import));
int sheng_bt_firmware_read(const char *name, uint8_t **data, size_t *size)
{
    if (!data || !size) return EINVAL;
    *data = NULL;
    *size = 0;
    const int kind = amethyst_bt_file_kind(name);
    if (!kind || !asteroids_modem_file) return ENOENT;
    const int e = asteroids_modem_file(name, data, size);
    if (e) {*data = NULL; *size = 0; return e;}
    if (amethyst_bt_file_ok(kind, *data, *size)) return 0;
    sheng_bt_firmware_release(*data, *size);
    *data = NULL;
    *size = 0;
    return EFTYPE;
}
void sheng_bt_firmware_release(uint8_t *data, size_t size) {if (data) IOFreeData(data, size);}
