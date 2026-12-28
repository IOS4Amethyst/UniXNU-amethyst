<!-- Published copy of a working note: private paths, the device serial and personal details are taken out. Paths under .scratch are local and not in this repository. -->

# SmallProject — agent guide (amethyst iOS/iPadOS bring-up)

Porting XNU (iOS 27.0.1 / 24A446, iPhone17,2 / D94AP identity; iPadOS 17 as the working fallback) to the
**Xiaomi Redmi Note 14 Pro+ 5G "amethyst"** (SoC SM7635) via UniXNU + DarwinBoot. All hardware tests
are **RAM-only** — never flash.

---

## RULE 0 — check for an existing fix online/on another device FIRST

Before implementing, debugging, or hand-deriving any fix, **check whether it is already solved
elsewhere.** Another device repo or upstream almost certainly hit the same wall. This saves hours and
tokens. In order:

1. **`shengfull/`** — a local copy of **`UniXNU/UniXNU-sheng`**, which has booted iPadOS 27.0.1/24A446
   (the same OS build) to SpringBoard. Its `porting.toml`, `patches/`, `board.toml` (boot args),
   and `scripts/` are the single best reference. Grep it first.
2. **`UniXNU/kits/XnuPrelink/fixtures/fileset-24A446-symbols.json`** — reviewed function/data/site
   identity matches for 24A446 (resolved by content/symbol, re-matched per kernelcache).
3. **GitHub** — `github.com/UniXNU/XnuPrelink`, `github.com/IOS4Amethyst/UniXNU`, and other
   `UniXNU/*` device repos. Check for commits newer than the local pin:
   `git -C UniXNU/kits/XnuPrelink fetch && git -C UniXNU/kits/XnuPrelink log --oneline HEAD..origin/main`. Upstream actively
   adds 24A446 bindings. Code-search API needs a token; `git clone --sparse` / `fetch` do not.
4. Only after none of the above covers it, derive your own — and record it so the next agent doesn't
   repeat the work.

**Match the exact donor.** The D94 kernelcache SHA-256 is `fa07057bf34f33af1ec26681ad0c87c13e5aaa548a300740eddb0e92876e5f95`. The iPad fixture (`38e6d9fa…`) and historical iPhone15,4 fixture (`b508b34e…`) are references only. Use the board’s `scripts/prepare-d94-build.py` and D94 profile. Verify missing references and stubs in the actual prelink report; do not assume symbol addresses carry across builds.

---

## Booting (RAM-only, from WSL)

- Boot only on an explicit user request. “Recovery” means pull logs, then leave the phone there. Save the current log and hash-check the Windows image copy before booting.
- **Device fastboot serial: `SERIAL`.** The phone must be in fastboot (`adb -s SERIAL reboot bootloader`).
- **Linux `fastboot` in WSL does NOT see the device** (no USB passthrough). Use **Windows
  `fastboot.exe`**: `/mnt/c/Users/NAME/AppData/Local/Android/Sdk/platform-tools/fastboot.exe`.
- Copy the image to a Windows path first, then boot with a **Windows path argument**:
  ```sh
  cp staging/amethyst-d94-bNN/Mu-amethyst-d94-bNN.img /mnt/c/Users/NAME/Downloads/amethyst/
  fastboot.exe -s SERIAL boot 'C:\Users\NAME\Downloads\amethyst\Mu-amethyst-d94-bNN.img'
  ```
- **WSL distro name is `Ubuntu-26.04`** (NOT `Ubuntu`). `\\wsl.localhost\Ubuntu\...` fails fastboot
  with "cannot load ...: Invalid argument". Prefer `/mnt/c/...` for images given to fastboot.exe.
- **NEVER** `flash`, `erase`, `set_active`, `oem`, or `fastboot boot` to persistent storage. Always
  `fastboot boot` (loads to RAM). Keep `sheng-data-persist=0`.
- **`modemst1`, `modemst2`, `fsg`, `fsc` and `persist` are read only.** The modem may only get a copy in RAM: bad data there loses the IMEI and signal on Android too.
- User captures are phone photos/OCR — digits can be misread (e.g. 627361 vs 627364, dropped dashes).
  Prefer measuring against the binary over trusting a transcribed register value.

---

## Building the D94 RAM image

1. **Kernel:** locally in `.scratch/localbuild` (`dev/` is the source tree, `buildNN-chain.sh` builds, prepares and checks). CI alternative: `ios27-kernel.yml` on `main` with `gpu_full_link=true` and `donor_policy_run=50244592375`. "Incomplete pairing: 798 unresolved" and rc 1 from the `functions` check are normal locally; every other check must be rc 0.
2. **Metal driver:** NativeMetal worktree `.scratch/nm-ui`. `localbuild/push-both.sh BRANCH` (ask the user first), then `localbuild/mac-build.sh SHA PACKSCRIPT` uses two GitHub Macs and the laptop at once and packs the first success.
3. **Image:** `UEFI_FD=.scratch/uefi-ui/fw-simple.fd localbuild/pack.sh NAME BASE_UFP KERNEL ADT SEED`. Compare with the previous image using `research_notes/turnip-rp-reasons/compare-images.py`; only the parts you meant to change may differ. The command line has a 1,023-byte limit.
4. Keep PAC, signatures and Sandbox checks intact. Read only the current boot's log rows; the log region keeps slots of older boots.
5. CI artifacts are encrypted. The passphrase is in `.artifact-passphrase` (mode 600). Never put it in a command line, a commit, a log or a PR.

## Repositories / directories

| Path | What it is |
| --- | --- |
| `.scratch/pr9/` | **Board repo, active worktree** (IOS4Amethyst/UniXNU-amethyst). `main` = tested on the phone, `d94-drivers-wip` = not yet tested |
| `.scratch/nm-ui/` | **NativeMetal, active worktree.** `main` = tested driver, `renderbox-formats` = being tested. Pushed to the public repo and to a private copy |
| `.scratch/localbuild/` | Local kernel build, pack scripts, build watcher |
| `.scratch/gpu-thermal/` | Sources of the GPU kernel archive's changed members |
| `.scratch/recovery-*` | Pulled boot logs. They contain network names: do not publish |
| `staging/` | Numbered RAM images with `BUILD.txt` and `SHA256SUMS` |
| `Amethyst-XNU-DualBooter/` | Dual-boot menu (private repo). Not run on the phone yet |
| `dual_boot_system/` | Partitioner. The phone is already split: do not run Apply, `revert` or `grow` |
| `UniXNU/`, `uefi-asteroids/` | UniXNU core and UEFI firmware |
| `UniXNU-amethyst/` | iPadOS 17.7.11 fallback (V60) |
| `shengfull/` | Copy of UniXNU-sheng, the 24A446 reference. Not built here |
| `reports/`, `research_notes/`, `old-notes/` | Earlier findings. History, not current state |

Old one-off branches are kept as `archive/...` tags on GitHub.

## Current state

Read [handoff.md](handoff.md). It is the only file that describes the present; older notes are in `old-notes/`.

## Attribution for commits/PRs

End commit messages with `Co-Authored-By: Claude Opus 6.9 <noreply@anthropic.com>`. Commit and push only when asked. `main` is
fast-forwarded to work that was tested on the phone, with the user's OK; everything else goes on a branch. Never merge PRs: cherry-pick
or fast-forward. Keep IPSW, Apple and vendor files (trust caches, images, firmware, shader packs) out of git.
