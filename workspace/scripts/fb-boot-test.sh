#!/usr/bin/env bash
# Boot a test image and watch whether the device actually leaves fastboot mode.
#
# A failed handover usually re-enumerates USB at least once (fastboot -> kernel -> fastboot).
# If the sampled state never changes, ABL accepted the command but never switched modes,
# which on some Xiaomi ABLs means `fastboot boot` is a no-op stub.
#
#   bash scripts/fb-boot-test.sh <boot.img> [seconds]
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
P="$HERE/.tools/platform-tools/fastboot.exe"
IMG=${1:?usage: fb-boot-test.sh <boot.img> [seconds]}
DURATION=${2:-20}

[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }

sample() {
  local state
  state=$("$P" devices 2>/dev/null | tr -d '\r' | awk 'NF {print $2} NF==0 {print "DISCONNECTED"}')
  printf '%s\n' "${state:-DISCONNECTED}"
}

echo "image: $IMG"
echo "before: $(sample)"

( end=$((SECONDS + DURATION)); while [ $SECONDS -lt $end ]; do sample; sleep 0.4; done ) > /tmp/fb-sample.txt &
SAMPLER=$!

sleep 1
echo "--- fastboot boot ---"
"$P" boot "$IMG" 2>&1 | tail -3
echo "--- waiting ---"
wait "$SAMPLER" 2>/dev/null

echo "after : $(sample)"
echo "--- USB state timeline (collapsed) ---"
uniq -c /tmp/fb-sample.txt | awk '{printf "  %3dx %s\n", $1, $2}'
