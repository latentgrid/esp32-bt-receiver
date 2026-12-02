# Bluetooth Receiver

ESP32 firmware and a printed case for a Bluetooth audio receiver that plugs into the wall and feeds any amplifier
through a PCM5102A DAC. It works on its own; with Wi-Fi and MQTT it also shows up in Home Assistant.

![The receiver closed, and with the lid and back plate off: the ESP32 over the USB charger, the DAC at the side](docs/case.jpg)

## Features

- **Seamless device switching:** pick it on the laptop while the phone plays, and the laptop takes over.
- **Auto reconnect:** at power-on and after a phone drops out of range, it calls the last two phones back itself.
- **One button:** press to play or pause, hold to pair.
- **Volume on the receiver:** the phone's slider sets it, and the phone keeps sending full resolution.
- **MQTT control:** on/off, play/pause, pairing and the connected phone in Home Assistant, updates over Wi-Fi. Optional, it
  works fine on its own.

How it works and why: [docs/design.md](docs/design.md).

## Build

An ESP32 DevKitC, a GY-PCM5102 DAC board, a small USB wall charger, a Schottky diode, a key switch, four M2 screws,
a printed [case](docs/build.md#1-print-the-case) and [ESP-IDF v5.5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/).
Every step is in the [build guide](docs/build.md); the short version, charger unplugged and the ESP32 on USB:

```sh
cp firmware/main/secrets.example.h firmware/main/secrets.h   # only for Wi-Fi and Home Assistant
./flash.sh --usb                                             # first time
./flash.sh                                                   # updates over Wi-Fi
```

Then pair your phone with **Bluetooth Receiver**. Entities and topics: [docs/home-assistant.md](docs/home-assistant.md).
Updates and troubleshooting: [docs/maintenance.md](docs/maintenance.md).

## License

Firmware, scripts and documentation: [GPL-3.0-or-later](LICENSE) · Case files and pictures:
[CC BY-NC-SA 4.0](case/print/LICENSE) · [Contributing](CONTRIBUTING.md)

Built on [ESP-IDF](https://github.com/espressif/esp-idf) (Apache 2.0), not included. The partition table is the
layout of arduino-esp32's `min_spiffs.csv`.
