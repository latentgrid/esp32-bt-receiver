#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# First flash over USB with --usb. Later updates use Wi-Fi and wait for the receiver to confirm its build.
# See docs/build.md for setup and docs/maintenance.md for credentials, updates and recovery.
if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --usb ]; }; then
  echo "Usage: $0 [--usb]" >&2
  exit 2
fi
if ! command -v idf.py >/dev/null; then
  export IDF_PATH="${IDF_PATH:-$HOME/esp/esp-idf-v5.5.5}" IDF_PATH_FORCE=1
  # ESP-IDF's activation script expects unset variables.
  if [ -r "$IDF_PATH/export.sh" ]; then . "$IDF_PATH/export.sh" >/dev/null; fi
  command -v idf.py >/dev/null || { echo "ESP-IDF isn't set up. See docs/maintenance.md" >&2; exit 1; }
fi
set -eu
cd "$(dirname "$0")/firmware"
log=$(mktemp)
trap 'rm -f "$log"' EXIT
idf.py build >"$log" 2>&1 || { tail -30 "$log"; exit 1; }  # (a failed build mustn't send the previous one)
tail -1 "$log"
if [ "${1:-}" = --usb ]; then
  idf.py -p "${PORT:-/dev/ttyUSB0}" flash >"$log" 2>&1 || { tail -30 "$log"; exit 1; }
  tail -1 "$log"
  exit
fi
device=${DEVICE:-bt-receiver}
# /version reports the first nine hex digits of the ELF's SHA-256.
version=$(python3 -c 'import hashlib; print(hashlib.sha256(open("build/bt_receiver.elf", "rb").read()).hexdigest()[:9])')
running=$(curl -fsS --max-time 10 --retry 5 --retry-connrefused --retry-delay 2 "http://$device/version") ||
  { echo "can't reach $device: set DEVICE to its address"; exit 1; }  # (retried: the ESP32's Wi-Fi sleeps between beacons)
[ "$running" != "$version" ] || { echo "already running build $version"; exit; }
if [ "$running" = "$version trial" ]; then
  echo "waiting for build $version to finish its trial"
else
  # Use the SDK compiler so quoted strings, escapes and optional defines match the firmware.
  if ! xtensa-esp32-elf-gcc -I main -x c -c -o "$log" - 2>/dev/null <<'C'
#include "secrets.h"
#ifndef UPDATE_PASSWORD
#define UPDATE_PASSWORD MQTT_PASSWORD
#endif
const char password[] = UPDATE_PASSWORD;
C
  then
    echo "Wi-Fi updates require a password in secrets.h. See docs/maintenance.md." >&2
    exit 1
  fi
  password=$(xtensa-esp32-elf-objcopy -j .rodata -O binary "$log" /dev/stdout | tr -d '\000')
  [ -n "$password" ] || { echo "Wi-Fi updates are disabled by the empty password. Use --usb." >&2; exit 1; }
  echo "sending build $version to $device (running $running)"
  printf 'Authorization: Bearer %s\n' "$password" |  # (from stdin: not in the process list)
    curl -sS --fail-with-body --max-time 300 -H @- --data-binary @build/bt_receiver.bin "http://$device/update"
fi
i=0
while [ "$(curl -fsS --max-time 3 "http://$device/version" 2>/dev/null || true)" != "$version" ]; do
  i=$((i + 1))
  [ $i -lt 60 ] || { echo "not running build $version (check the receiver's network settings and rollback status)"; exit 1; }
  sleep 3
done
echo "running build $version"
