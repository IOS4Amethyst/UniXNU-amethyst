# iOS 27 on amethyst: current state (2026-12-28)

iOS 27.0.1 (`24A446`), iPhone17,2 / D94AP identity, 16 KB pages, started from RAM with `fastboot boot`. Older entries, from the
iPhone15,4 images to b43, are in [HISTORY.md](HISTORY.md). User-visible status is in the [README](../../README.md).

## Last image tested on the phone: `gpu42-16kaud67-clockfix`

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
- **Persistent Data** is in the tree but off, and has not been tested on the phone. `sheng-data-persist=0` everywhere.
- Bluetooth, USB and modem code is off or incomplete. No microphone, motion sensors or cameras.

## Building

- Kernel: [OBJECT-BUILD.md](../../OBJECT-BUILD.md) for Linux, or `ios27-kernel.yml` with `gpu_full_link=true`. Then `prepare-d94-kernel.py`.
- **The GPU archive pinned in `scripts/prepare-d94-gpu-link.py` is older than the patches here.** It has neither the driver map call nor the
  two service classes. Build and qualify it again (`d94-gpu-compile.yml`) before expecting a CI kernel to match the image above.
- Driver: `d94-native-metal-addon.yml` with `nativemetal_ref`.
- The command line has room for 1,023 bytes.

## Rules

- RAM only. Never flash, erase or change slots.
- `modemst1`, `modemst2`, `fsg`, `fsc` and `persist` are read only. The modem gets a copy in RAM.
- Do not raise the speaker drive: there is only a fixed 6 dB cut, no real protection.
- Vendor firmware, IPSW-derived files, trust caches and shader packs stay out of git.
