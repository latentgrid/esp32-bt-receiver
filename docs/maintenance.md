# Updates and troubleshooting

## Updates

After the first flash over USB, `./flash.sh` updates the receiver over Wi-Fi (on Windows, update over USB as in
the build guide). It sends the image to
`http://bt-receiver/update` with the update password (set `DEVICE` to the receiver's IP address if your network
doesn't resolve the name). The receiver drops the phone, writes the image and restarts. `flash.sh` waits until it
runs the new build and has reached MQTT, or Wi-Fi without a broker. A build that doesn't get there within 2 minutes
is rolled back by the bootloader, and `sensor.bluetooth_status` then says `rolled back`. If `flash.sh` was
interrupted, run it again: it sees the build that's already there.

The update password is `UPDATE_PASSWORD` from `secrets.h`, or the MQTT password if that isn't set; with neither,
the receiver takes no updates over Wi-Fi. `flash.sh` reads the password from `secrets.h` too, while the receiver
still expects the one it was built with: a build that changes it goes over USB (`./flash.sh --usb`). So does one
that switches Wi-Fi off.

## Troubleshooting

- **Phones don't see it.** It is visible only in pairing mode: hold the button for 3 seconds (two rising notes). If
  Home Assistant switched it off, this switches it on again.
- **It isn't in Home Assistant.** Look for `btrx/availability` with an MQTT client. If nothing is there, the Wi-Fi
  or broker settings in `secrets.h` are wrong; `idf.py -p /dev/ttyUSB0 monitor` in `firmware` shows what it does.
- **No sound, or noise.** Check the three I2S wires and that the DAC's SCK is tied to GND. On boards with jumpers on
  the back, XSMT must be high (not muted).
- **Dull sound, as if the treble were turned down.** Switch on **Treble correction** in Home Assistant; without
  Home Assistant, set `TREBLE_DEFAULT` to 1 in `firmware/main/main.c` and flash again. It plays 6 dB quieter to make
  room for the raised treble. The cause is the DAC board: mine, the one in the parts list, cuts 3 dB at 4.4 kHz and
  13 dB at 20 kHz, as a wrong capacitor after its output resistors would, and the correction is the inverse of that
  (`TREBLE_HZ` next to it is where the cut starts, should your board differ). On boards with jumpers on the back,
  check first that DEMP (H2L) is bridged to L: open or high, the chip cuts the treble itself.
- **The phone doesn't come back after a power cut or switching on.** Only the last two phones are called back, for
  2 minutes. Sometimes the first link drops after a few seconds and the next call brings it back.
- **Updates roll back, or it doesn't start, with the start reason `brownout`.** The 5 V sags when the radios start:
  look at the charger's port (mine had a bad contact; the other port works), the plug, the diode and the solder
  joints. On a laptop's USB it runs fine, which only tells you the fault is on the charger's side.
- **`flash.sh` can't reach the receiver.** Set `DEVICE` to its address (MQTT shows it on `btrx/ip`). A wrong
  password is answered with "wrong password".
- **`sensor.bluetooth_status` says `crashed`.** Its attributes hold the crash's addresses. Decode them with
  `xtensa-esp32-elf-addr2line -e firmware/build/bt_receiver.elf <addresses>`, using the build that crashed.
- **"ESP-IDF isn't set up"** from `flash.sh`: run `. ~/esp/esp-idf-v5.5.5/export.sh` and `idf.py --version` to see
  why. If it reports a missing Python environment, your system's Python is newer than the one ESP-IDF was installed
  with: set `IDF_PYTHON_ENV_PATH` to the environment under `~/.espressif/python_env/` and try again.

## Known limits

- SBC only (ESP-IDF's sink has no AAC, aptX or LDAC), one phone at a time, 2.4 GHz Wi-Fi only.
- Outside pairing mode it is invisible. A device that was never paired and knows its address can still open a link
  for a moment (Bluetooth's Just Works pairing asks nobody), but its pairing is taken back at once and it is dropped.
- A paired device that opens a Bluetooth link for something other than audio (some laptops look up its services now
  and then) takes over from the one playing.
- MQTT and updates aren't encrypted, and the image isn't signed: anyone on your network with the update password can
  install firmware. Use it on a network you trust.
