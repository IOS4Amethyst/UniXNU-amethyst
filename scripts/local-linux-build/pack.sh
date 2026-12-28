#!/bin/bash
# usage: pack.sh NAME BASE_UFP KPREP ADT [SEED]   (names under .scratch; replaces only kernel + ADT in a copy of BASE's payload)
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
S=$AMETHYST_ROOT/.scratch; R=$AMETHYST_ROOT; N=$1; B=$S/$2; K=$S/$3; A=$S/$4; O=$S/ufp-$N; I=$R/staging/amethyst-d94-$N; W=${AMETHYST_IMAGE_DIR:?where a copy of the image goes, for example a Windows folder fastboot.exe can read}
[ ! -e "$O" ] && [ ! -e "$I" ] || { echo exists; exit 1; }
# Every image needs the arguments: kaud77 (build71, touch on by default, no arguments) had no touch. TOUCH_TEST=1 skips this for the test images.
if grep -qE " (amethyst-touch-(snapshot|loopback|goodix|events)|sheng-touch-hid|amethyst-buttons)=0" "$B/unixnu.toml"; then echo "touch is switched off"; exit 1; fi
[ "${TOUCH_TEST:-0}" = 1 ] || for t in amethyst-touch-snapshot=2 amethyst-touch-loopback=1 amethyst-touch-goodix=1 sheng-touch-hid=1 amethyst-buttons=1; do grep -q -- " $t " "$B/unixnu.toml" || { echo "no touch without $t"; exit 1; }; done
n=$(sed -n 's/^args = "\(.*\)"$/\1/p' "$B/unixnu.toml" | tr -d '\n' | wc -c); [ "$n" -gt 0 ] && [ "$n" -le 1023 ] || { echo "boot line is $n bytes, limit 1023"; exit 1; }
mkdir -p "$O"; cp "$B/payload.fat" "$B/unixnu.toml" "$O/"
mcopy -o -i "$O/payload.fat" "$K/kernel.macho" ::/EFI/UniXNU/Payloads/kernel.macho
mcopy -o -i "$O/payload.fat" "$A/kernel.macho.adt" ::/EFI/UniXNU/Payloads/kernel.macho.adt
if [ -n "${5:-}" ]; then mcopy -o -i "$O/payload.fat" "$S/$5" ::/EFI/UniXNU/Payloads/scratch-data.img; mcopy -i "$O/payload.fat" ::/EFI/UniXNU/Payloads/scratch-data.img - | cmp - "$S/$5"; fi
for f in kernel.macho kernel.macho.adt; do T=$K/$f; [ $f = kernel.macho.adt ] && T=$A/$f; mcopy -i "$O/payload.fat" ::/EFI/UniXNU/Payloads/$f - | cmp - "$T"; done
python3 $AMETHYST_BOARD/scripts/pack-ios27.py --container $R/staging/amethyst-d94-b57/Mu-amethyst-d94-b57.img --payload "$O/payload.fat" --uefi-fd "${UEFI_FD:-$S/uefi-darwinboot/fw-db16k.fd}" --out "$I" > "$O/pack.log" 2>&1 || { tail "$O/pack.log"; exit 1; }
F=$(ls $I/*.img); cp "$F" $W/; H=$(sha256sum "$F" | cut -c1-64); [ "$H" = "$(sha256sum "$W/$(basename $F)" | cut -c1-64)" ]; grep -q "$H" $I/SHA256SUMS
echo "PACKED $N $H"
