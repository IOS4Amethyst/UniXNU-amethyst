# Building the D94 kernel and image on Linux

The scripts behind the `gpu42-16kaud*` images. They build the iOS 27.0.1 (24A446, d94ap) kernel without a Mac, compare it with a
Mac-built one, and pack a RAM-only boot image. They are the author's working scripts with the private paths taken out, not a
one-command build: several inputs below cannot be published.

## Settings

Copy these to `~/.config/amethyst-build.env` (or export them):

    AMETHYST_ROOT=/path/to/project              # everything happens in $AMETHYST_ROOT/.scratch
    AMETHYST_IMAGE_DIR=/mnt/c/Users/NAME/Downloads/amethyst
    AMETHYST_PASSPHRASE_FILE=/path/to/file      # mode 600; only for the encrypted CI artifacts
    AMETHYST_LAPTOP_REPO=owner/private-repo     # optional: a private repository with a self-hosted Mac runner

## Steps

| Script | What it does |
| --- | --- |
| `build.sh prep` | prepares `.scratch/localbuild/dev` (board checkout) and `dev/unixnu-core` as CI does |
| `run.sh LOG` | builds the kernel. It stops at "Incomplete pairing: 798 unresolved"; that is expected |
| `verify-all.sh LOG OUTREF PREPDIR` | prelinks with the Mac-built reference kernel, prepares it, then runs every check in `checks/` |
| `mac-build.sh SHA PACKSCRIPT` | graphics driver on GitHub's Macs (and your own); the first success is packed |
| `pack.sh NAME BASE KERNEL ADT SEED` | packs the image. `pack-driver.example.sh` shows a whole run with its checks |
| `compare-images.py OLD NEW` | names the parts that differ. Only what you meant to change may differ |
| `slots2txt.py` | turns a pulled boot log into text |

`verify-all.sh`: every check must be rc 0 except `functions`, which lists differences from the Mac kernel for reading
(`checks/functions-reviewed.json` holds the reviewed ones).

## Toolchain

`toolchain/llvm-all.patch` adds what Apple's clang has and upstream lacks (`__ptrauth` option `authenticates-null-values`,
`__builtin_load_member_function_pointer`). It goes on the llvm-project commit pinned in the UniXNU core's `scripts/linux/setup-toolchain.py`.
Without the second one the kernel builds, but the display never powers on. `toolchain/core-linux-arm64e.patch` goes on UniXNU core c161c9b.
Put `brew` and `xcrun` first in `PATH` as `.scratch/ownclang/shims`.

## Not included

Apple's kernelcache and policy files, the Mac-built reference kernel (CI run 50965664623), vendor firmware, seeds, images and logs.

## Tested

2026-12-28: `verify-all.sh` and `pack.sh` in this form gave the kernel 071c1f69 and the same image contents as `gpu42-16kaud100-saved`.
`build.sh`, `run.sh` and `mac-build.sh` were only syntax-checked after the paths were taken out.

`HANDOFF.md` and `AGENTS-local.md` are copies of the working notes from the same day.
