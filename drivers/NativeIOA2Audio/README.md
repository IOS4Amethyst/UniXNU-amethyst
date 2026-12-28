# NativeIOA2Audio

Pure-kernel `IOAudio2Device` audio driver for UniXNU ARM64 platforms targeting stock prelinked `com.apple.iokit.IOAudio2Family` on iOS 27.0.1 (`24A446`).

By subclassing `IOAudio2Device` directly inside the kernel via late `OSMetaClass` registration, stock `audiomxd` (`HALS_IOA2Manager`) discovers and drives built-in endpoints (`Speaker`, `Receiver`, `HPMic`, and an optional `Actuator`) with **zero** userspace HAL plugins (`.pdev` / `.driver`) and **zero** modifications to Apple OS files.

> 中文说明见 [README.zh-CN.md](README.zh-CN.md)。

## Design & Boundary

- **Board- and haptics-agnostic core**: `NativeIOA2Audio` contains no board-specific headers, no boot-arg parsing, no DSP/codec/amplifier drivers, no voice/modem graph logic, and no haptics driver symbols.
- **Configurable endpoints & timing (`NativeIOA2Config`)**:
  - Selectable `endpoint_mask` (`NATIVE_IOA2_EP_SPEAKER`, `NATIVE_IOA2_EP_RECEIVER`, `NATIVE_IOA2_EP_MIC`; default all three) and per-endpoint channel counts (`1..8`).
  - Fixed 48 kHz 16-bit signed packed LPCM with a 8192-frame power-of-two shared ring buffer (32 KiB stereo) allocated via `IOBufferMemoryDescriptor` (`kIOMemoryKernelUserShared`).
  - Configurable output/input/actuator latency and safety offsets, custom `manufacturer` string (defaults to `"Apple"`), and optional 8-element `service_counters` telemetry array.
- **Optional 3-wrap ZTS startup slew**:
  - CoreAudio `24A446` `HALS_IOClock` assumes Apple's 24.0 MHz host clock (500 ticks/frame at 48 kHz) at start.
  - Slew is **disabled by default** (exact 1:1 wrap spacing for 24.0 MHz platforms).
  - Non-24 MHz platforms can supply a monotonic 3-wrap cumulative extra-frame curve; `native_ioa2_config_set_slew_19_2mhz()` provides `{716, 1126, 1280}` per 4096 ring frames (`470 -> 440 -> 415 -> 400` ticks/frame) for 19.2 MHz ARM generic timers (e.g. Qualcomm SM8550).
- **Phase-locked DMA clock with fallback timer**:
  - Hardware PCM backends call `native_ioa2_on_output_dma()` / `native_ioa2_on_input_dma()` to interpolate exact wrap host timestamps with a strictly monotonic `mHostTime` guard.
  - A `thread_call` fallback timer advances zero-timestamps before DMA latches or after 250 ms of DMA inactivity.
- **Optional haptic actuator sink (`NativeIOA2ActuatorOps`)**:
  - When `enable_actuator` is set and `actuator_ops->start` is provided (and returns `0`), publishes an additional mono `Actuator` endpoint (`'pact'`) and drains 7-bit peak envelopes (`0..127`) per configurable bucket via `enqueue_sample` / `reset_cancel` / `cancel`.
  - When omitted (or if `start` returns non-zero), audio endpoints remain published without any haptics dependency.
- **PCM backend contract (not included here)**:
  - `NativeIOA2Audio` owns the `IOAudio2Device` endpoints, shared rings, volume curve (`-36 dB .. 0 dB`, 101-point Q15 linear-in-dB table), and `IOAudio2EngineStatus` timestamps.
  - A separate SoC/board PCM backend reads/writes `NativeIOA2SharedState` rings and drives the DSP/codec/amp hardware (for Qualcomm AudioReach/GPR platforms, see UniXNU's [DSP, audio and power guide](https://unixnu.com/porting/power#audio) and `UniXNU-sheng`'s `ShengGpr` / `ShengAudioReach` protocol helpers).
  - Callers needing a fixed caller-owned state struct can pass it to `native_ioa2_audio_publish_into()`.

## Repository Layout

| Path | Description |
| --- | --- |
| `include/NativeIOA2Audio.h` | Public C11/C++20 driver API, configuration, actuator ops, and shared state |
| `include/NativeIOA2Core.h` | Pure-C (zero XNU headers) core math and state-machine declarations |
| `include/OriginalIOAudio2ABI.h` | iOS 27.0.1 (`24A446`) `IOAudio2Device` class layout and 29 vtable slots |
| `src/NativeIOA2Core.c` | Integer-only, GPR-only, freestanding volume/timebase/slew/clock/envelope helpers |
| `src/NativeIOA2Audio.cpp` | `NativeIOA2Device : public IOAudio2Device` IOKit driver and late `OSMetaClass` registration |
| `abi/ios27-24A446/IOAudio2Bindings.S` | `vm_kernel_slide` + BTI jump thunks into stock `com.apple.iokit.IOAudio2Family` (`24A446`) |
| `scripts/patch_ioa2_asm.py` | Strips `__DATA,__mod_init_func`, exports the initializer, patches 6 unnamed slot PAC discriminators, and optionally checks 197/197 slots against a local kernelcache |
| `scripts/run_host_tests.sh` | Builds and runs C11/C++20 host unit tests and assembly-patcher tests |
| `tests/` | Host unit tests (`test_native_ioa2.cpp`, `test_native_ioa2_c11.c`, `test_patch_ioa2_asm.py`) |

## Build & Integration

### 1. Host tests

```sh
./scripts/run_host_tests.sh
```

Set `CC=clang CXX=clang++` (and `SAN_FLAGS=""` if `libclang_rt.asan` is not installed) to test with Clang.

### 2. Kernel cross-compile (`arm64e-apple-ios27.0`)

1. Compile `src/NativeIOA2Core.c` with `-std=c11 -Oz -mkernel -fapple-kext -ffreestanding -mgeneral-regs-only -I include` to `NativeIOA2Core.o` (`-Oz` is recommended when `__TEXT_EXEC` headroom is tight; `patch_ioa2_asm.py` preserves `.zerofill __MergedGlobals` emitted by Clang under `-Oz`).
2. Assemble `abi/ios27-24A446/IOAudio2Bindings.S` to `IOAudio2Bindings.o`.
3. Compile `src/NativeIOA2Audio.cpp` with `-S` (using your XNU IOKit C++2b `-fapple-kext -mkernel -mgeneral-regs-only` flags and `-I include`) to `NativeIOA2Audio.raw.s`.
4. Post-process the assembly (pass your own local decompressed `24A446` kernelcache to verify all 197/197 PAC vtable discriminators):
   ```sh
   python3 scripts/patch_ioa2_asm.py \
     --in NativeIOA2Audio.raw.s \
     --out NativeIOA2Audio.s \
     --kernelcache /path/to/kernelcache.decompressed
   ```
5. Assemble `NativeIOA2Audio.s` to `NativeIOA2Audio.late.o`.
6. Link `NativeIOA2Core.o`, `NativeIOA2Audio.late.o`, `IOAudio2Bindings.o`, and your thin board adapter into your kernel, ensuring `com.apple.iokit.IOAudio2Family` is prelinked in the fileset.

### Minimal board adapter example

```c
#include "NativeIOA2Audio.h"

int board_audio_publish(void) {
    struct NativeIOA2Config cfg;
    native_ioa2_config_init_defaults(&cfg);
    native_ioa2_config_set_slew_19_2mhz(&cfg); // omit on 24 MHz platforms
    return native_ioa2_audio_publish(&cfg);
}
```

## Verification State

- **Host**: `scripts/run_host_tests.sh` passes with `-Wall -Wextra -Werror` under GCC 15.2 (`-fsanitize=address,undefined`) and Clang 21.1 (`SAN_FLAGS=""`), covering the real `NativeIOA2Core.c` implementation, pure-C11 header compilation, and `patch_ioa2_asm.py` (including `-Oz` `.zerofill` preservation).
- **Cross-compile & strict prelink (`arm64e-apple-ios27.0`, `clang-24`, `-Oz`)**:
  - `NativeIOA2Core.o` (only `_memcpy` undefined at `-Oz`; 0 undefined at `-O2`), `NativeIOA2Audio.late.o` (197/197 PAC vtable discriminators verified exact against `24A446` `kernelcache.decompressed`, 0 `__mod_init_func`), and `IOAudio2Bindings.o` compile cleanly with zero board includes, 0 FP/SIMD instructions, and 0 board/haptics/boot-arg/128-bit-division/userspace-mutation symbols.
  - Linked into an iOS 27.0.1 (`24A446`) `xigua` kernel (`__TEXT_EXEC=0xaf0000`, `4,254 B` smaller total `__TEXT` than the prior monolithic object at `-O2`) and passed strict fileset prelink (`167` relocated vtables verified, 0 unresolved closure references, 0 stubbed functions).
- **Hardware** (OnePlus Ace 2 Pro `xigua`, SM8550, iOS 27.0.1 `24A446`, temporary RAM boots, `2026-12-16`):
  - **Stage 2 (120 s)**: Clean boot and return to Android (`phone_writes=false`, 0 panics, 0 Sahara resets); published `Speaker`, `Receiver`, `HPMic`, and `Actuator` (`ring=4096 slew=1`) with optional board haptics hook returning `fault=0`.
  - **Stage 5 (180 s, unattended)**: Clean boot and return to Android (`phone_writes=false`, 0 panics, 0 Sahara resets); `audiomxd` discovered and mapped endpoints (`maps=10`, `service ready status=0 stage=80 published=1`), actively ran `Speaker` (`startIO`/`stopIO`, `mixed=486720` frames, `speaker_peak=293`, `ctrl=1`, `gap=2894`, `1019/1019` ADSP PCM writes returned with `fault=0`) and `Actuator` (`startIO`/`stopIO`, `env=0` idle), and exited cleanly (`service end status=0 stage=70`).
  - **Not yet re-exercised after extraction**: Active `Receiver` playback, `HPMic` capture, and non-zero `Actuator` haptic envelope waveforms (`rcvr:0`, `mic:0`, `env:0` in the unattended run; previously verified on the pre-extraction monolithic baseline).

## Proprietary Inputs & Attribution

This repository contains no Apple IPSW files, kernelcaches, binaries, private keys, or vendor firmware blobs. Users must supply their own OS kernelcache and XNU headers to cross-compile and verify PAC discriminators.

The late-bound `IOAudio2Device` subclassing pattern (`OriginalIOAudio2ABI.h` + stripped `__mod_init_func` + explicit `OSMetaClass::preModLoad`/`postModLoad`) follows `UniXNU/SoftwareAES`. Licensed under `BSD-2-Clause-Patent`; see [LICENSE](LICENSE).
