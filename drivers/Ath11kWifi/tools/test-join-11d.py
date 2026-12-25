#!/usr/bin/env python3
"""Run ath11k's prepared 11d start: no country scan while a join runs, and the next ordinary scan still starts it.

Every caller in mac.c (both in hw_scan, and the channel context release after a failed access point) goes through this function."""
import shutil
import subprocess
from pathlib import Path
from source_fragments import function

root = Path(__file__).resolve().parents[1]
out = root / "out/join-11d-test"
subprocess.run(["bash", str(root / "tools/prepare-ath11k.sh")], check=True, stdout=subprocess.DEVNULL)
out.mkdir(parents=True, exist_ok=True)
assert "ath11k:mac.c" in (root / "tools/sources.txt").read_text().split()
prepared = (root / "out/ath11k-src/mac.c").read_text()
assert prepared.count("ath11k_wmi_send_11d_scan_start_cmd(") == 1, "a second way to start the country scan"
harness = r"""
#include <stdio.h>
typedef unsigned u32;
struct mutex { int held; };
struct completion { int done; };
struct wmi_11d_scan_start_params { u32 vdev_id, scan_period_msec, start_interval_msec; };
struct ath11k_base { struct mutex vdev_id_11d_lock; struct { unsigned long svc_map; } wmi_ab; };
struct ath11k { struct ath11k_base *ab; u32 vdev_id_11d_scan; int regdom_set_by_user, state_11d; struct completion completed_11d_scan; };
enum { ATH11K_11D_IDLE, ATH11K_11D_PREPARING, ATH11K_11D_RUNNING };
enum { ATH11K_11D_INVALID_VDEV_ID = 0xffff, WMI_TLV_SERVICE_11D_OFFLOAD = 118, ATH11K_SCAN_11D_INTERVAL = 600000, ATH11K_DBG_MAC };
#define ath11k_dbg(...) ((void)0)
#define ath11k_warn(...) ((void)0)
#define mutex_lock(m) ((m)->held++)
#define mutex_unlock(m) ((m)->held--)
#define test_bit(n, m) ((void)(m), 1)
#define complete(c) ((c)->done++)
static int ath11k_mac_vif_ap_active_any(struct ath11k_base *ab) { (void)ab; return 0; }
static int joining, started;
int nw_mainline_joining(void) { return joining; }
static int ath11k_wmi_send_11d_scan_start_cmd(struct ath11k *ar, struct wmi_11d_scan_start_params *p) { (void)ar; (void)p; started++; return 0; }
"""
main = r"""
int main(void) {
  struct ath11k_base ab = {0};
  struct ath11k ar = { .ab = &ab, .vdev_id_11d_scan = ATH11K_11D_INVALID_VDEV_ID, .state_11d = ATH11K_11D_PREPARING };
  joining = 1;
  for (int i = 0; i < 3; i++) ath11k_mac_11d_scan_start(&ar, 0);
  if (started || ar.state_11d != ATH11K_11D_PREPARING || ab.vdev_id_11d_lock.held) { printf("FAIL: %d country scans during a join\n", started); return 1; }
  joining = 0; ath11k_mac_11d_scan_start(&ar, 0);
  if (started != 1 || ar.state_11d != ATH11K_11D_RUNNING || ab.vdev_id_11d_lock.held) { printf("FAIL: the next scan did not start it\n"); return 1; }
  puts("PASS: no country scan during a join; the next ordinary scan starts it");
  return 0;
}
"""
def run(name, body):
    (out / f"{name}.c").write_text(harness + body + main)
    subprocess.run([shutil.which("clang"), "-std=gnu11", "-w", str(out / f"{name}.c"), "-o", str(out / name)], check=True)
    return subprocess.run([str(out / name)], capture_output=True, text=True, timeout=10)
body = function(prepared, "ath11k_mac_11d_scan_start")
result = run("join", body)
print(result.stdout, end="")
if result.returncode: raise SystemExit(result.returncode)
guard = "if (nw_mainline_joining())"
assert body.count(guard) == 1
if run("without", body.replace(guard, "if (0)")).returncode == 0: raise SystemExit("FAIL: the test passes without the fix")
print("PASS: the test fails without the fix")
