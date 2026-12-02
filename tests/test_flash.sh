#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Run without a receiver. A stand-in for ESP-IDF supplies a small built image.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp "$(dirname "$0")/../flash.sh" "$tmp/"
cd "$tmp"
mkdir -p firmware/main firmware/build bin
printf abc >firmware/build/bt_receiver.elf
printf image >firmware/build/bt_receiver.bin
cat >bin/idf.py <<'STUB'
#!/bin/sh
[ "$1" = build ]
STUB
cat >bin/curl <<'STUB'
#!/bin/sh
for url do :; done
echo "$url" >>requests
case "$url" in
    */version) head -n 1 versions; tail -n +2 versions >next; mv next versions ;;
    */update) cat >authorization ;;
    *) exit 1 ;;
esac
STUB
ln -s "$(command -v cc)" bin/xtensa-esp32-elf-gcc
ln -s "$(command -v objcopy)" bin/xtensa-esp32-elf-objcopy
chmod +x bin/idf.py bin/curl
export PATH="$tmp/bin:$PATH"

# An option typo must stop before deployment.
if ./flash.sh --ubs >output 2>&1 || ! grep -qi usage output || [ -e firmware/requests ]; then
    echo "invalid options must stop before contacting the receiver" >&2
    exit 1
fi

# A retry while the same build is on trial waits for confirmation without uploading.
printf '%s\n' 'ba7816bf8 trial' ba7816bf8 >firmware/versions
./flash.sh
[ ! -e firmware/authorization ]

# An empty update password disables uploads, even with an MQTT password.
printf '%s\n' previous ba7816bf8 >firmware/versions
cat >firmware/main/secrets.h <<'HEADER'
#define UPDATE_PASSWORD ""
#define MQTT_PASSWORD "test-broker-password"
HEADER
if ./flash.sh >output 2>&1 || [ -e firmware/authorization ]; then
    echo "disabled updates must never send the broker password" >&2
    exit 1
fi

# An omitted update password selects the same quoted MQTT password as the firmware.
printf '%s\n' previous ba7816bf8 >firmware/versions
cat >firmware/main/secrets.h <<'HEADER'
#define MQTT_PASSWORD "sender\\" "\042" "token"
HEADER
./flash.sh
grep -Fxq 'Authorization: Bearer sender\"token' firmware/authorization

# An incomplete build cannot be verified and must stop before contacting the receiver.
rm firmware/build/bt_receiver.elf firmware/requests
if ./flash.sh >output 2>&1 || [ -e firmware/requests ]; then
    echo "missing firmware ELF must stop deployment" >&2
    exit 1
fi
