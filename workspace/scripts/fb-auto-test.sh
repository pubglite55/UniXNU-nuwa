#!/usr/bin/env bash
# Wait for the phone to come back, take it to the bootloader, boot one image, report.
#
#   bash scripts/fb-auto-test.sh <boot.img> [wait-seconds] [--boot]
#
# Flashes boot by default: `fastboot boot` leaves ABL in a state where the next
# attempt fails with "Failed to load/authenticate boot image", and the flashed
# path is what the device will actually use. Pass --boot for the non-destructive
# RAM-only path.
#
# Handles both entry states: already in fastboot, or booted into Android with adb.
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
FB="$HERE/.tools/platform-tools/fastboot.exe"
ADB="$HERE/.tools/platform-tools/adb.exe"
IMG=${1:?usage: fb-auto-test.sh <boot.img> [wait-seconds] [--boot]}
WAIT=${2:-240}
MODE=${3:-flash}

[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }

deadline=$((SECONDS + WAIT))
mode=""
while [ $SECONDS -lt $deadline ]; do
  if [ -n "$("$FB" devices 2>/dev/null | tr -d '\r')" ]; then mode=fastboot; break; fi
  if "$ADB" devices 2>/dev/null | grep -q "device$"; then mode=android; break; fi
  sleep 3
done
[ -n "$mode" ] || { echo "no device within ${WAIT}s (dial 长按电源 15 秒 if the phone is stuck)"; exit 1; }
echo "device appeared in $mode after ${SECONDS}s"

if [ "$mode" = android ]; then
  echo "rebooting to bootloader"
  "$ADB" reboot bootloader >/dev/null 2>&1
  deadline=$((SECONDS + 60))
  while [ $SECONDS -lt $deadline ]; do
    [ -n "$("$FB" devices 2>/dev/null | tr -d '\r')" ] && break
    sleep 2
  done
fi

[ -n "$("$FB" devices 2>/dev/null | tr -d '\r')" ] || { echo "fastboot never came up"; exit 1; }

# A failed handover leaves ABL refusing further boots until it re-initialises.
"$FB" reboot-bootloader >/dev/null 2>&1
sleep 6

if [ "$MODE" = "--boot" ]; then
  echo "--- fastboot boot $(basename "$IMG") (RAM only) ---"
  "$FB" boot "$IMG" 2>&1 | tail -3
else
  echo "--- fastboot flash boot $(basename "$IMG") ---"
  "$FB" flash boot "$IMG" 2>&1 | tail -3
  echo "--- reboot ---"
  "$FB" reboot >/dev/null 2>&1
fi

echo "--- watching 40s ---"
for i in $(seq 1 10); do
  sleep 4
  f=$("$FB" devices 2>/dev/null | tr -d '\r')
  a=$("$ADB" devices 2>/dev/null | grep -c "device$")
  echo "  t+$((i*4))s fastboot:[${f:-空}] adb:$a"
done

if [ -z "$("$FB" devices 2>/dev/null | tr -d '\r')" ]; then
  echo "RESULT: the device left fastboot and stayed away -> firmware is running"
else
  echo "RESULT: back in fastboot -> the image was rejected or crashed early"
fi
