#!/bin/bash
# usage: prelink.sh REFERENCE OUTDIR [extra args] : the driver's own merge command with another reference kernel
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
L=$AMETHYST_ROOT/.scratch/localbuild; mkdir -p "$2"
cmd=$(grep "emit_prelink.py --kernel" "${BUILDLOG:?the log of run.sh}" | head -1 | sed 's/^+ //')
cmd=$(echo "$cmd" | sed -E "s#--fileset-reference [^ ]+#--fileset-reference $1#; s#--output [^ ]+#--output $2/kernel.macho#")
cd "$(ls -d $L/dev/unixnu-core/out/amethyst/*/ios27_data_16k/tree)"; exec $cmd "${@:3}"
