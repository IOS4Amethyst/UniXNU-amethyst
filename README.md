# UniXNU for Xiaomi Redmi Note 14 Pro+ 5G (`amethyst`)

Device port of [UniXNU](https://github.com/UniXNU/UniXNU) for the Xiaomi Redmi Note 14 Pro+ 5G.

> **iOS 27.0.1 (`24A446`) boots to the home screen** with the iPhone17,2 / D94AP identity:
> GPU-composited UI and working touch/buttons. iPadOS 17.7.11 (`21H461`, V60) stays
> the hardware-tested fallback.

| Property | Value |
|---|---|
| Device | Xiaomi Redmi Note 14 Pro+ 5G |
| Codename | `amethyst` |
| SoC | `SM7635` (Adreno 810 GPU) |
| Architecture | ARM64 (arm64e for iOS 27) |
| Active OS target | iOS 27.0.1 (`24A446`), iPhone17,2 / D94AP identity |
| Fallback OS target | iPadOS 17.7.11 (`21H461`) |
| Device repository | [IOS4Amethyst/UniXNU-amethyst](https://github.com/IOS4Amethyst/UniXNU-amethyst) |
| UEFI repository | [IOS4Amethyst/uefi-amethyst](https://github.com/IOS4Amethyst/uefi-amethyst/tree/amethyst) |
| Status | **iOS 27 boots from RAM to the lock screen and home screen; GPU, touch and buttons work** |

## iOS 27 status (2026-11-22)

**b43** reached the home screen; **b46** hit a GPU stall and failed recovery.

- **Boot:** UEFI → DarwinBoot → XNU (RELEASE, arm64e, D94 prelink) → launchd → SpringBoard.
  First frame about 6 minutes after power-on. Setup is skipped on every boot: the kernel writes
  Setup's completion preferences to the fresh Data volume before launchd (`amethyst-skip-setup`,
  on by default).
- **GPU:** Metal runs on the Adreno 810 through the native Adreno kernel driver and the
  Metal → Vulkan (Turnip) add-on. backboardd, SpringBoard and apps render on the GPU, and the
  presenter copies completed frames; physical frame pacing is not yet measured.
- **Brightness:** `AmethystBacklight` presents itself to CoreBrightness as `AppleARMBacklight`
  and publishes `backlight-calibration-parameters` and `backlight-marketing-table`. Without the
  conformance QuartzCore waited 5 s per frame for the libEDR server; without the two
  properties backboardd crashed in `DisplayCreateWithCapabilitiesAndID`.
- **Touch and buttons:** the Goodix controller is delivered as a HID digitizer. The driver
  re-publishes the digitizer usage pair (0x0D, 4) whenever the DriverKit HID driver resets it,
  otherwise backboardd discards every touch. Side buttons work.
- **Launch policy:** `sheng-lite` and `sheng-disable-watchdogd` apply before launchd (from b24),
  turning off about 30 services that have nothing to do on this phone.

### Known issues (iOS 27)

- **GPU:** stalls can take down the UI. Newer addons can ghost in the app switcher.
- **Wi-Fi:** b43 confirmed firmware startup only; network connectivity is unverified.
- **Power off from iOS panics** on the way down: launchd unmounts the system cryptex and then
  faults running code from it (`initproc exited`). Data is already unmounted; harmless.
- **No persistence:** Data is fresh on every boot (`sheng-data-persist=0`).
- **Not implemented:** audio, Bluetooth, cellular, cameras, sensors, battery reporting,
  suspend. Brightness levels use estimated panel values (2–500 nits).

### iOS 27 hardware support

| Area | Status | Notes |
|---|---|---|
| UEFI boot (`fastboot boot`) | ✅ Working | RAM only, nothing is flashed |
| XNU kernel, SMP, CPU frequency | ✅ Working | RELEASE arm64e kernel with the D94 prelink |
| Root and Data | ✅ Working | Root from the `unixnu` partition; Data is volatile |
| Display | 🟡 Working | GPU-composited frames; physical frame pacing unverified |
| Brightness | 🟡 Working | Calibration values are estimates |
| GPU (Adreno 810, Metal) | 🟡 Working | Stalls cause lag |
| Touch | ✅ Working | |
| Buttons | ✅ Working | |
| Lock screen / Setup | ✅ Working | Setup skipped in-kernel; swipe up to the home screen |
| Persistence | ⏳ Not started | |
| Audio, Wi-Fi, Bluetooth, cellular, cameras, sensors | ⏳ Not started | |

The per-build record (CI runs, kernel hashes, boot arguments, log evidence) is in
[`scripts/bringup-24A446/HANDOFF.md`](scripts/bringup-24A446/HANDOFF.md) and
[IOS27-BRINGUP.md](IOS27-BRINGUP.md).

## iPadOS 17 fallback (2026-11-07)

Latest hardware-tested image: **V60** (RAM-only `fastboot boot`).

- **Boot:** UEFI → UniXNU → DarwinBoot → XNU → launchd → SpringBoard. Setup is
  skipped and the lock screen is dismissed (AppleKeyStore stand-in that reports
  "no passcode, unlocked").
- **GPU:** the UI is composited on the Adreno GPU. A native Adreno kernel driver
  and a Metal plugin translate Metal to Vulkan and run it on Mesa Turnip.
  backboardd, SpringBoard and apps render on the GPU (blur works).
- **Display:** the GPU copies each frame to the panel at 120 Hz vsync. Swaps
  finish in about 10 ms, so the UI is smooth. Text and icons render correctly
  since V52.
- **Touch:** Goodix touch controller, delivered to iOS as a HID digitizer.
  Taps, scrolling and edge swipes work (V60). Hardware buttons work.
- **Brightness:** the AMOLED panel's brightness is set over DSI commands; the
  Control Center slider works and the panel turns off and on with lock/unlock.
- **CPU:** all cores are online (SMP) and a CPU frequency governor is running.

### Known issues

- **Single touch only:** one finger at a time; some taps still move up to
  ~20 pt across the 18-row sensor axis.
- **No GPU restart:** the driver detects a GPU hang but cannot restart the GPU,
  so a hang freezes the UI. The one cause seen so far (V56: freed buffers a
  queued job still used) is fixed in V58.
- **GPU recovery events:** the log still shows occasional GPU stalls recovered
  by a kick. They are not visible in the UI.
- **Some GPU clients have no device:** mediaserverd, widget and poster renderers
  report `Vulkan -3` and fall back.
- **No persistence:** the Data volume is a RAM seed packed into the boot image,
  so nothing survives a reboot. watchdogd is disabled in that seed because there
  is no watchdog backend.
- **Not implemented:** audio, Wi-Fi, Bluetooth, cellular, cameras, sensors,
  battery/charging reporting, suspend.

### Hardware support

| Area | Status | Notes |
|---|---|---|
| UEFI boot (`fastboot boot`) | ✅ Working | RAM only, nothing is flashed |
| XNU kernel, SMP, CPU frequency | ✅ Working | All clusters online, governor running |
| Root and Data | ✅ Working | Root read from the `unixnu` partition; Data is a volatile RAM seed |
| Display | ✅ Working | GPU hand-off presenter, 120 Hz vsync; brightness and panel sleep over DSI DCS |
| GPU (Adreno 810) | ✅ Working | Native Adreno driver, Metal → Vulkan (Turnip) |
| Touch | ✅ Working | Single contact |
| Buttons | ✅ Working | |
| Lock screen / Setup | ✅ Skipped | Data seed + AppleKeyStore stand-in |
| Persistence | ⏳ Not started | Needs a validated write plan for the `unixnu` partition |
| Audio, Wi-Fi, Bluetooth, cellular, cameras, sensors | ⏳ Not started | |

**Status legend:** ✅ verified on the device · 🟡 works with known problems ·
⏳ no runtime evidence yet.

### Milestones

| Date | Image | Result |
|---|---|---|
| 2026-11-02 | `amethyst-cpu-present-scale2` | First Apple UI on screen (CPU presentation) — the `main` checkpoint |
| 2026-11-04 | Skip Setup v3 | Setup skipped, lock screen reached |
| 2026-11-04 → 05 | V18–V44 | Touch to iOS, SMP, CPU governor, Adreno power-up, command processor, first GPU draw |
| 2026-11-05 | V45–V47 | Metal accelerator published, GPU add-on installed, lock screen skipped |
| 2026-11-06 | V48–V51 | backboardd on the GPU, uncompressed framebuffers, GPU frame hand-off (smooth) |
| 2026-11-06 | V52 | Add-on rebuilt from the current asteroids stack: garbled UI and freezes fixed |
| 2026-11-07 | V54–V60 | Touch no longer dies or sticks, smooth swipes and taps; GPU freeze on freed buffers fixed; brightness |

The per-image record (hashes, boot arguments, log evidence) is in
[`scripts/log/WORKING-BOOT.md`](scripts/log/WORKING-BOOT.md). The device
record for the UniXNU site is [`porting.toml`](porting.toml). Earlier history is
in [ROOT-BRINGUP.md](ROOT-BRINGUP.md), [UFS-AUDIT.md](UFS-AUDIT.md) and
[`scripts/log/ABORT-AUDIT.md`](scripts/log/ABORT-AUDIT.md).

## Safety

- Every test image is started with `fastboot boot` and runs from RAM. Nothing is
  flashed, erased or made active.
- Android `userdata` is never written. On split devices, persistent Data and
  log/export opens are disabled because userdata is F2FS.
- The boot log is written only to the last 32 MiB of the dedicated `unixnu`
  partition and is pulled from LineageOS Recovery with
  [`scripts/log/pull-log.py`](scripts/log/pull-log.py).
- Board defaults keep `sheng-data-persist=0`, `sheng-log=0` and
  `payload.adt.persistent_data=false`; test images enable the log explicitly.
- iPadOS 17 board default: automatic UFS controller takeover is off (`native-ufs-root=0`).
  The iOS 27 D94 test images set `native-ufs-root=1` to read the root from the `unixnu` partition.
  See [UFS-AUDIT.md](UFS-AUDIT.md).
- iOS 27 images keep `sheng-data-persist=0`; the boot log is the only thing written to the phone.
- Proprietary firmware, IPSW-derived files and decrypted artifacts are kept out
  of git.

## Building

There are two paths.

### Hardware-tested images (`scripts/log`)

The images above are built by
[`scripts/log/pack-log.py`](scripts/log/pack-log.py) from a baseline image, a
prelinked kernel, the UEFI firmware, a Data seed and, for GPU images, the
add-on and owner trust bundle. These inputs come from local builds and CI
artifacts that contain proprietary or IPSW-derived files, so they are not in
the repository. `scripts/log/WORKING-BOOT.md` lists the exact inputs and options
for each image. A clean-checkout reproduction of these images is not available
yet.

### Base UniXNU build

These steps build the board kernel, payload, firmware and boot image with the
standard UniXNU tools.

#### Prerequisites

- Linux with the UniXNU open-source Mach-O toolchain, or macOS with Xcode.
- Git with recursive submodule support.
- Python 3.11+, mtools and dtc.

On Linux, install the toolchain once from the UniXNU checkout:

```bash
sudo scripts/linux/setup-toolchain.py -j "$(nproc)"
scripts/linux/setup-toolchain.py --check
```

The commands below assume both repositories are cloned side by side and run
from the UniXNU core repository.

#### 1. Clone the repositories

```bash
git clone --recurse-submodules --branch amethyst-embedded-payload \
  https://github.com/IOS4Amethyst/UniXNU.git

git clone --recurse-submodules \
  https://github.com/IOS4Amethyst/UniXNU-amethyst.git
```

#### 2. Prepare the bootstrap environment

```bash
cd UniXNU
DEVICE_DIR=../UniXNU-amethyst bash ../UniXNU-amethyst/scripts/ci-bootstrap-candidate.sh
```

#### 3. Configure and build the kernel

```bash
./unixnu defconfig amethyst_defconfig -D ../UniXNU-amethyst
./unixnu build kernel -D ../UniXNU-amethyst
```

#### 4. Clone the UEFI repository

```bash
git clone --recurse-submodules --branch amethyst \
  https://github.com/IOS4Amethyst/uefi-amethyst.git ../uefi-amethyst
```

#### 5. Build the payload and firmware

```bash
./unixnu build payload \
  --unique-chip-id 0x1234567890abcdef \
  --uefi ../uefi-amethyst \
  --edk2 ../uefi-amethyst/Mu_Basecore \
  -D ../UniXNU-amethyst

./unixnu build firmware --uefi ../uefi-amethyst -D ../UniXNU-amethyst
```

Replace the example chip identifier with your own value when required.

#### 6. Build the boot image

```bash
curl -fL \
  "https://raw.githubusercontent.com/IOS4Amethyst/uefi-amethyst/refs/heads/amethyst/Resources/DTBs/amethyst.dtb" \
  -o ../UniXNU-amethyst/live.dtb

./unixnu bootimg \
  --uefi ../uefi-amethyst \
  --dtb ../UniXNU-amethyst/live.dtb \
  -D ../UniXNU-amethyst
```

Amethyst's Android header-v4 bootloader exposes the installed vendor ramdisk
instead of the generic ramdisk given to `fastboot boot`. Until embedded payload
support is upstream, use UniXNU branch
`IOS4Amethyst/UniXNU:amethyst-embedded-payload` at or after `20437c1` with UEFI
branch `IOS4Amethyst/uefi-amethyst:amethyst` at or after `4e6782ba`.

#### UniXNU v2

The fork's core moves to UniXNU v2 (upstream `UniXNU/UniXNU#381`) on two branches:
`sync-upstream-v2` into `main`, which carries the embedded payload work, and `ios27-v2` into
`ios27-release-config-level`, which carries the iOS 27 RELEASE kernel work on top of it. Once
those merge, clone `main` in step 1 instead of `amethyst-embedded-payload`, or
`ios27-release-config-level` for the iOS 27 kernel.

What v2 changes for this board:

- **Pages:** v2 can build a 16K-page kernel. The iOS 27 profiles default to it; the iPadOS 17
  fallback stays on 4K. See [16K pages](#16k-pages).
- **GPU:** v2 makes NativeMetal the default backend for iOS 27 and macOS 27 runtime targets, but
  NativeMetal supports Adreno 740 and 750 only. The Adreno 810 stays on AdrenoMetal and Turnip. This
  board has no `[payload.runtime]` table, so nothing changes today; if one is added, set
  `gpu_backend = "m2v"` in it.
- **Runtime suites:** the Apple ID, Music, AirDrop and related runtime suites in v2 hang off
  `[payload.runtime]` as well, so they are not enabled here.

#### 16K pages

The iOS 27 kernel follows the [page tables guide](https://unixnu.com/porting/page-tables): 16 KiB CPU
pages with 4 KiB SMMU pages for the peripherals. `board.toml` maps both iOS 27 profiles to
`amethyst_16k_defconfig` (`ios27_data_16k_defconfig` for the Data mount):

```ini
CONFIG_XNU_ARM64_16K_PAGES=y
CONFIG_XNU_NATIVE_CS_HASH_CACHE=n
```

The 16K defconfigs match `amethyst_defconfig` and `ios27_data_defconfig` line for line apart from these
two lines; `python3 scripts/check-page-size.py defconfigs` keeps the pairs in step.

- **Core:** the 16K option is in the v2 core (`ios27-v2` or `sync-upstream-2026-12-19`), as
  `arm64-bcm2837-16k-option.patch` in the arm64e series. `ios27-release-config-level` before the v2
  merge does not have it. Run the iOS 27 kernel workflow with `core_ref: ios27-v2` and
  `defconfig: amethyst_16k_defconfig`; it stops before the build if the core lacks the option, and
  checks the kernel's compile records after it.
- **iPadOS 17:** the arm64 profile has no 16K patch, so `amethyst_defconfig` keeps 4K pages for it.
- **4K option:** `amethyst_defconfig` and `ios27_data_defconfig` stay selectable for iOS 27 with
  `./unixnu defconfig amethyst_defconfig --os ios-27.0.1-24A446-d94ap`.
- **GPU:** NativeAdreno (`drivers/Adreno740`) refuses GPU memory unless the kernel runs 4K pages
  (`NativeAdrenoQueryCpu4K`), so the D94 GPU full link stays on the 4K defconfigs and the GPU stays
  off on a 16K kernel until that driver maps 16K CPU pages as four 4K SMMU pages.
- **Clean tree:** the core cleans a changed page mode only in the DEVELOPMENT object tree, and this
  board builds RELEASE. Each defconfig builds in its own output directory, so switch with the 16K
  defconfig rather than by editing `CONFIG_XNU_ARM64_16K_PAGES` in a 4K one.

Local build:

```sh
./unixnu defconfig amethyst_16k_defconfig --os ios-27.0.1-24A446-d94ap -D ../UniXNU-amethyst
python3 ../UniXNU-amethyst/scripts/check-page-size.py core --core . --defconfig amethyst_16k_defconfig --os ios-27.0.1-24A446-d94ap
./unixnu build kernel --os ios-27.0.1-24A446-d94ap -D ../UniXNU-amethyst
```

#### Optional: userdata image

Needs about 16 GB of extra disk space.

```bash
./unixnu build userdata -D ../UniXNU-amethyst
```

## Reporting progress

Include the pulled boot log (`pull-log.py` output) or the build output, and say
where execution stops. A successful build is progress, but behaviour on the
device has to be verified separately.
