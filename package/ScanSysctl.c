// SPDX-License-Identifier: BSD-2-Clause-Patent
// hw.unixnu_dpu_ubwc_scanout, UniXNU's name: the GPU driver reads it before it draws the screen compressed. 2: every process may, 0: off.
// Read only here; the switch is /chosen amethyst-scan-packed (AmethystDpuScanout.h).
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
extern bool native_board_scan_packed_ready(void) __attribute__((weak_import));
static int unixnu_dpu_ubwc_scanout SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = native_board_scan_packed_ready && native_board_scan_packed_ready() ? 2 : 0;
    return SYSCTL_OUT(req, &value, sizeof value);
}
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, unixnu_dpu_ubwc_scanout, "I", "compressed screen buffers");
