#!/bin/bash
# usage: mac-build.sh SHA PACKSCRIPT   two GitHub ARM Mac runs plus the laptop when it is online; the first success is packed, the rest cancelled
# PACKSCRIPT is called as: PACKSCRIPT RUN REPO
# optional after PACKSCRIPT: runs that are already going, for slot 0, 1 (GitHub) and 2 (laptop)
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
P=IOS4Amethyst/UniXNU-amethyst; Q=${AMETHYST_LAPTOP_REPO:-};   # Q: optional private repository with a self-hosted Mac runner
SHA=$1; PACK=$2
[ ${#SHA} = 40 ] && [ -x "$PACK" ] || { echo "usage: mac-build.sh SHA PACKSCRIPT"; exit 1; }
gh api repos/IOS4Amethyst/NativeMetal/branches --paginate --jq '.[].commit.sha' | grep -x $SHA >/dev/null || { echo "$SHA is not the tip of a public branch: push it first"; exit 1; }
R=($P $P $Q); W=(d94-native-metal-addon.yml d94-native-metal-addon.yml laptop-build.yml); B=(main main build); A=("$3" "$4" "$5"); L=("" "" ""); D=(0 0 0); S=(0 0 0); n=0
new(){ gh workflow run ${W[$1]} -R ${R[$1]} --ref ${B[$1]} -f nativemetal_ref=$SHA 2>&1 | grep -oE 'runs/[0-9]+' | cut -d/ -f2; }
online(){ [ -n "$Q" ] && [ "$(gh api repos/$Q/actions/runners --jq '[.runners[]|select(.status=="online")]|length' 2>/dev/null)" -gt 0 ] 2>/dev/null; }
stop(){ for j in 0 1 2; do [ $j = "$1" ] || [ -z "${A[$j]}" ] || gh run cancel ${A[$j]} -R ${R[$j]} >/dev/null 2>&1; done; }
end=$(($(date +%s)+6900))
while [ $(date +%s) -lt $end ]; do
  for i in 0 1 2; do
    [ ${D[$i]} = 0 ] || continue
    if [ -z "${A[$i]}" ]; then
      [ $n -lt 20 ] || continue; [ $i != 2 ] || online || continue
      A[$i]=$(new $i); S[$i]=$(date +%s); n=$((n+1)); echo "$(date +%H:%M) slot $i run ${A[$i]:-dispatch failed}"; continue; fi
    u=${A[$i]}; r=${R[$i]}; s=$(gh run view $u -R $r --json status,conclusion --jq '.status+" "+.conclusion' 2>/dev/null); [ -n "$s" ] || continue
    [ "$s" = "${L[$i]}" ] || { echo "$(date +%H:%M) slot $i run $u $s"; L[$i]=$s; }
    # a GitHub run without a Mac after 8 minutes: cancel it and start a new one
    if [ $i != 2 ] && [ "$s" = "queued " ] && [ $n -lt 20 ]; then [ ${S[$i]} != 0 ] || S[$i]=$(date +%s)
      if [ $(($(date +%s)-S[$i])) -ge 480 ]; then echo "$(date +%H:%M) slot $i run $u: no runner in 8 minutes, new run"; gh run cancel $u -R $r >/dev/null 2>&1; A[$i]=; L[$i]=; continue; fi; fi
    case "$s" in
      "completed success") stop $i; exec "$PACK" $u $r;;
      completed*) N=$(gh run view $u -R $r --json jobs --jq '[.jobs[].steps|length]|add'); [ -n "$N" ] || continue
        if [ "$N" = 0 ]; then A[$i]=; L[$i]=
        elif [ $i = 2 ]; then echo "laptop build failed ($N steps ran), GitHub runs go on"; D[2]=1; A[2]=
        else echo "real failure ($N steps ran)"; stop $i; exit 2; fi;;
    esac
  done
  sleep 20
done; echo "time limit"; stop 9; exit 3
