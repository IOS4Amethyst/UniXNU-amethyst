# Where this comes from

- Base: github.com/UniXNU QcomIris at `aff7b7f` (GPL-2.0-only; `kernel/VtParavirt.cpp` BSD-2-Clause-Patent; see each file's header and LICENSE).
- VPU2 (IRIS2, two pipes) support: the changes marble (SM7475) made on `99942eb`: the `vpu2` flag and hardware mode. Its missing COMV count and late, empty RESUME were
  dropped again: Linux and Qualcomm's driver for this SoC (volcano) send both as on VPU3.
- `tools/fetch-sources.py` downloads four files of Linux v7.3.3 (GPL-2.0-only), checked by hash; they are not stored here.
- `amethyst/AmethystVideoCc.*`: marble's MarbleVideoCc with SM7635's offsets (GPL-2.0-only). `amethyst/AmethystVideoTest.*`: new (GPL-2.0-only).

Changes made here, worth sending upstream:

- `IrisHfi.c`, `IrisCore.c`, `IrisSession.c`: lengths, indices and picture sizes that the firmware writes are range-checked (tests/hostile_host.c).
- `IrisMedia.cpp`: a completion for a slot that was not queued is ignored; data longer than the slot is an error; `QCOM_IRIS_MAX_4K`.
- `IrisCore.c`: `ubwc_hbb` per board. `VtParavirt.cpp`: `VT_BOARD_REGISTER` registers the classes with OSKextRegisterBoardClasses.
- The host tests build on Linux as well as macOS.
