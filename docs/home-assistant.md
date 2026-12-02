# Home Assistant and MQTT

The receiver shows up through MQTT discovery as the device "Bluetooth". Phones see it as "Bluetooth Receiver".

| Entity | What |
|---|---|
| `switch.bluetooth` | off = the phone is dropped and nothing connects; kept over a power cut |
| `sensor.bluetooth_phone` | the connected phone's name, `-` when none |
| `sensor.bluetooth_audio` | what that phone sends, e.g. `44.1 kHz joint stereo, 328 kbit/s` |
| `switch.bluetooth_playing` | play or pause (needs a phone with AVRCP) |
| `switch.bluetooth_pairing` | pairing mode, as holding the button for 3 s: on drops the phone and lets new ones pair for 2 minutes; off ends it and calls the last phones back |
| `switch.bluetooth_treble_correction` | for a DAC board that cuts the treble: see [Troubleshooting](maintenance.md#troubleshooting) |
| `sensor.bluetooth_firmware` | the running build |
| `sensor.bluetooth_status` | how it last started: `ok`, `crashed` or `rolled back`; the reason and a crash summary as attributes |

`crashed` also shows after the receiver restarted itself, 5 minutes without MQTT and nothing playing.

<img src="home-assistant.jpg" width="360" alt="The Bluetooth device in Home Assistant: the Bluetooth, Pairing and Playing switches; the Audio and Phone sensors; Treble correction; Firmware and Status">

## MQTT topics

| Topic | Direction | Payload |
|---|---|---|
| `btrx/bluetooth/set` | to the receiver | `ON` / `OFF` |
| `btrx/bluetooth` | from it, retained | `ON` / `OFF` |
| `btrx/phone` | from it, retained | phone name or `-` |
| `btrx/audio` | from it, retained | what the phone sends, e.g. `44.1 kHz joint stereo, 328 kbit/s`, or `-` |
| `btrx/playing/set` | to the receiver | `ON` (play) / `OFF` (pause) |
| `btrx/playing` | from it, retained | `ON` / `OFF` |
| `btrx/pairing/set` | to the receiver | `ON` / `OFF`, not retained |
| `btrx/pairing` | from it, retained | `ON` while in pairing mode |
| `btrx/treble/set` | to the receiver | `ON` / `OFF` |
| `btrx/treble` | from it, retained | `ON` / `OFF` |
| `btrx/version`, `btrx/status`, `btrx/status/attributes` | from it, retained | build, start state, its details (JSON) |
| `btrx/availability` | from it, retained | `online` / `offline` |
| `btrx/ip` | from it, retained | its IP address |
| `btrx/heap`, `btrx/buffer`, `btrx/debug` | from it | diagnostics: free memory, how the audio buffer fared, Bluetooth link events |

Names and topics are fixed in `firmware/main/main.c` (`NAME`, `HOST` and the `btrx` topics), so it's one receiver
per broker unless you change them.
