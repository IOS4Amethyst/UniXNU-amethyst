# iOS 27 on amethyst: current state (2027-01-01)

iOS 27.0.1 (`24A446`), iPhone17,2 / D94AP identity, 16 KB pages, started from RAM with `fastboot boot`. Older entries, from the
iPhone15,4 images to b43, are in [HISTORY.md](HISTORY.md). User-visible status is in the [README](../../README.md).

## Last image tested on the phone: `perf-sensors-s23-packed-clock24-saved` (2027-01-01)

- Kernel: `sensors-s23`, this tree without the `[bo later]` log row (compiled, not run). Metal driver: NativeMetal `4e7e326`.
- Added switches in `/chosen`: `amethyst-timebase-hz=24000000`, `amethyst-sensors=243`, `amethyst-video-mhz=444`, `amethyst-edge-spill=1`,
  `amethyst-work-top`. Without them everything is as before.
- **Video drops fixed:** 0 frames once a 1080p60 video plays, about 150 of 6000 in total (was 19 %). iOS has a 24 MHz clock written into its code
  in 158 places and the counter here runs at 19.2 MHz, so its video clock ran 20 % slow and jumped with every audio block.
  `patches/xnu/native-timebase-24mhz.patch` gives user space a 24 MHz clock through the time trap (at most about 69000 traps a second).
- Aquarium 60 / 60 / 28 fps at 1 / 500 / 5000 fish, with tiled mipmapped textures in the driver.
- Open: the first ten seconds of a video (the CPU is full), no wallpaper on the lock screen in landscape, the camera LED stays dark.
- Never run on the phone: `amethyst-camera` (ISP power-up and test picture).

## Before: `perf-sensors-s13-packed-land-saved` (2026-12-31)

- Kernel: this tree, kernel `sensors-s13`, with the GPU archive rebuilt from the patches here. Metal driver: NativeMetal `710fe11`.
- Switches in `/chosen`: `amethyst-sensors=115`, `amethyst-l3=2`, `amethyst-gpu-bank=14`, `amethyst-scan-packed=1`. All are off by default.
- Works: rotation, compass and level, edge swipes in both directions, glass elements in landscape, the compressed screen buffer
  (a full-screen tiled pass takes 2.1 ms instead of 4.4), the lock screen wallpaper in portrait.
- Fixed: drawings were lost when the kernel answered "busy" (missing wallpaper). `a810-submit-retry.patch` waits and submits again.
- Open: no lock screen wallpaper in landscape or after using it (cause not known); landscape is not faster with the compressed turned
  picture; 1080p60 video dropped about 19 % of its frames (fixed since, see above).
- Every boot, `lsd` registers all apps again and Shortcuts then indexes about 400. `ls-store-reuse=1` should end that; not run on the phone.

## Earlier: `gpu42-16kaud67-clockfix`

- Kernel: this tree. Metal driver: [NativeMetal](https://github.com/IOS4Amethyst/NativeMetal) `17e5d03` (its `main`).
- Result: the lock screen's glass clock is back, Safari's tab view is right, WebGL pages start in seconds instead of a minute.
- The aquarium sample: 19 to 20 fps with 5000 fish. With 1 fish it was 40 fps in kaud64.

## What changed since the README of 2026-12-23

| Area | Change |
| --- | --- |
| Wi-Fi | 5 GHz tried first, spaced authentication retries, an empty first scan runs again, sleep-clock writes to the PMIC are checked |
| Wi-Fi password box | Opened after about a minute because sharingd waited for Bluetooth. A seed preference ends the wait (`seed-keyboard-dictation.py`) |
| GPU access | Buffers are mapped through the driver where a sandbox filters the call. The service has Apple's two classes, so apps and SpringBoard may both open it |
| Display | Direct scanout with `dpu=8`: no copy per frame |
| Heat | CPU and GPU slow down at 41, 43 and 45 degrees of battery temperature (`/chosen amethyst-comfort = 0` turns it off) |
| Touch | A second finger is a contact of its own (pinch) |
| Video | The hardware decoder works. 1080p60 still drops about 20 % of its frames, after decoding |
| Startup | The `__PRELINK_DATA` marker stays in `__DATA`. Without it a larger kernel hangs right after boot services end |

## Open

- **Glass clock.** It disappears when SpringBoard's RenderBox draws with the GPU. The driver makes RenderBox use the CPU there; the fault itself
  is not found.
- **GPU speed.** The full-screen pass behind the aquarium has 9 draws and takes about 11 ms. 1050 MHz is reached at times, but the clock during
  that pass is not known. Everything is drawn directly, not in tiles.
- **Shader compile time.** 32 WebGL shader libraries take 16 s (88 s before), still about 0.5 s each.
- **5 GHz join** can go unanswered.
- **Persistent Data** works on the phone and is off by default (`sheng-data-persist=0`).
- **Modem:** registers on LTE and carried test data, off by default. iOS has no mobile data. No cameras, light or proximity sensor.

## Building

- Kernel: [scripts/local-linux-build](../local-linux-build/README.md) for Linux (this is how the tested kernels are made; see also [OBJECT-BUILD.md](../../OBJECT-BUILD.md)), or `ios27-kernel.yml` with `gpu_full_link=true`. Then `prepare-d94-kernel.py`.
- **The GPU archive pinned in `scripts/prepare-d94-gpu-link.py` is older than the patches here.** It has neither the driver map call nor the
  two service classes, nor the submit retry, the LPDDR4X bank setting or the compressed screen support. Build and qualify it again (`d94-gpu-compile.yml`) before expecting a CI kernel to match the image above.
- Driver: `d94-native-metal-addon.yml` with `nativemetal_ref`.
- The command line has room for 1,023 bytes.

## Rules

- RAM only. Never flash, erase or change slots.
- `modemst1`, `modemst2`, `fsg`, `fsc` and `persist` are read only. The modem gets a copy in RAM.
- Do not raise the speaker drive: there is only a fixed 6 dB cut, no real protection.
- Vendor firmware, IPSW-derived files, trust caches and shader packs stay out of git.
