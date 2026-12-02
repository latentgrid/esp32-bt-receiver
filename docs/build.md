# Building and installing the receiver

## What you need

| Part | What I used | Notes |
|---|---|---|
| ESP32 board | [AZDelivery ESP32 NodeMCU Dev Kit C](https://www.amazon.de/dp/B074RG86SR) (DevKitC V2, ESP32-WROOM-32, 38 pins) | 55 x 27.6 mm, pin rows 25.4 mm apart; no PSRAM needed |
| DAC | [TECNOIOT GY-PCM5102 board](https://www.amazon.de/dp/B07VKQKT9H) with a 3.5 mm jack | 32.2 x 16.9 mm, SCK tied to GND on the board; the case fits only a board of this size |
| USB charger | [GEJIN dual USB charger](https://www.amazon.de/dp/B0CKYVGQFM), 5 V / 2 A, Europlug | the case is built around its body (36.7 x 39.5 x 24.7 mm), which stays closed |
| USB cable | any USB-A cable | only its USB-A plug and its red and black wires are used; the plug may be up to 25 x 16 x 8 mm |
| Diode | 1N5817 Schottky | in the red wire, stripe towards the ESP32 |
| Button | [KHT36PV5 key switch](https://www.berrybase.at/kurzhubtaster-vertikale-printmontage-3-5x6mm-h-5-0mm), 3.5 x 6 mm, 5.0 mm high | |
| Screws | 4 x M2 x 8 countersunk self-tapping | 3 for the back plate, 1 for the button |
| Wire | any thin hookup wire | |
| Audio cable | 3.5 mm stereo cable to your amplifier | |

The case fits exactly these boards and this charger. For other parts, change it:
[case.FCStd](../case/print/case.FCStd) is the case assembled, with everything that goes inside, for
[FreeCAD](https://www.freecad.org) 1.1.

Tools: a 3D printer, a soldering iron, a multimeter, a wire stripper, flush cutters and a small screwdriver.

You also need a computer with Linux or macOS. Windows works too, see [step 5](#5-flash-the-esp32).

## 1. Print the case

Print the five parts in [case/print](../case/print/); they lie as they print. Use PETG or ASA, not PLA: a charger
gets warm. The case is 54.6 × 39.65 × 70.9 mm, plus the charger's prongs.

| File | Supports |
|---|---|
| `shell.stl` | yes, also inside the button holder |
| `lid.stl` | none |
| `back_plate.stl` | none |
| `button.stl` (the plunger) | under the flange |
| `button_head.stl` | none |

Cut the support inside the button holder out in small pieces with flush cutters: levering it out in one go can break
the holder.

## 2. Wire it

**Mains safety.** The charger is the only part that touches mains voltage, and its own housing is what keeps you
away from it: never open it, and use one with a proper safety mark. Solder, measure and assemble only with it out of
the wall.

First pull the black plastic strips off the ESP32's pin headers and cut the pins 1.75 mm under the board, so it lies
flat on its shelf. Then solder everything outside the case, onto the tops of the ESP32's pins. The lengths below
leave the slack to lay each wire along its route later.

| From | To (ESP32 pin, counted from the antenna end) | Cut the wire to |
|---|---|---|
| USB plug red, through the diode | 5V (left row, pin 19) | 135 mm |
| USB plug black | GND (left row, pin 14) | 125 mm |
| DAC VIN | 5V (left row, pin 19) | 90 mm |
| DAC GND | GND (left row, pin 14) | 90 mm |
| DAC LCK | GPIO14 (left row, pin 12) | 90 mm |
| DAC DIN | GPIO26 (left row, pin 10) | 95 mm |
| DAC BCK | GPIO33 (left row, pin 8) | 95 mm |
| Button | GPIO23 (right row, pin 2) | 90 mm |
| Button | GND (right row, pin 1) | 105 mm |

The left row is the one on the DAC's side. The USB plug's two wires are its own cable's, cut to these lengths. Measure
which of them is 5 V and which is ground before soldering: red and black is the usual, not a promise. The diode keeps
the computer's USB from feeding the charger while you flash.

<img src="photos/dac-wired.jpg" width="600" alt="The DAC wired, front and back (the back calls LCK &quot;LRCK&quot;)">

Other pins: set them at the top of `firmware/main/main.c`.

## 3. Install ESP-IDF and get the code

The firmware is built with ESP-IDF v5.5.5. Install the [packages it
needs](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/linux-macos-setup.html#step-1-install-prerequisites)
for your system first, then:

```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v5.5.5 --recursive https://github.com/espressif/esp-idf.git esp-idf-v5.5.5
./esp-idf-v5.5.5/install.sh esp32
cd ~ && git clone https://github.com/latentgrid/esp32-bt-receiver.git && cd esp32-bt-receiver
```

`flash.sh` looks for ESP-IDF in `~/esp/esp-idf-v5.5.5`. Somewhere else? Set `IDF_PATH`.

## 4. Optional: Home Assistant and Wi-Fi

Just want Bluetooth? Skip this. With it, you get an on/off switch, the connected phone and a play/pause switch
in Home Assistant, and updates over Wi-Fi. Already running a broker? Skip to the last point.

1. **Settings → Add-ons → Add-on store**: install **Mosquitto broker** and start it.
2. **Settings → Devices & services**: Home Assistant offers the discovered MQTT integration. Click **Configure**
   and **Submit**.
3. **Settings → People → Users** (only visible with advanced mode on in your profile): add a user called
   `bt-receiver` with a password. That's the receiver's MQTT login.
4. Note the broker's address: `mqtt://`, Home Assistant's IP address and `:1883`, for example
   `mqtt://192.168.0.10:1883`.

Now your settings:

```sh
cp firmware/main/secrets.example.h firmware/main/secrets.h
```

Fill in `firmware/main/secrets.h`: Wi-Fi name and password (2.4 GHz only), the broker's address and the MQTT login.
For updates over Wi-Fi without Home Assistant, fill in just the Wi-Fi and set `UPDATE_PASSWORD`. The settings end up
inside the firmware, so don't hand your build around.

## 5. Flash the ESP32

Connect the ESP32 to your computer over USB, charger still unplugged, and run this in the repository's folder:

```sh
./flash.sh --usb
```

The first build takes a few minutes.

- **Linux:** the ESP32 shows up as `/dev/ttyUSB0`. "Permission denied"? Add yourself to the group that owns it
  (`dialout` on Debian and Ubuntu, `uucp` on Arch) and log out and back in.
- **macOS:** the port is called something like `/dev/cu.usbserial-0001`; run `PORT=/dev/cu.usbserial-0001
  ./flash.sh --usb`. Older macOS versions need the board's
  [CP210x driver](https://www.silabs.com/developer/usb-to-uart-bridge-vcp-drivers).
- **Windows:** `flash.sh` doesn't run there. Open the ESP-IDF PowerShell from
  [Espressif's installer](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32/get-started/windows-setup.html)
  and run `idf.py -p COM3 flash` in the `firmware` folder (with your board's COM port).

**Check, before it goes into the case:** plug headphones into the DAC, leave the ESP32 on USB, pair your phone with
**Bluetooth Receiver** (visible for 2 minutes after it starts) and play something. With Home Assistant set up, a
device **Bluetooth** also shows up under **Settings → Devices & services → MQTT**. Then unplug the USB cable.

## 6. Assemble

With the lid and the back plate off, everything goes in from above or from the back:

1. Drop the button's plunger into its recess behind the front wall, the taller side of its flange up, and slide its
   shaft forward through the hole. Screw the head onto it from outside.
2. Seat the switch in its holder behind the plunger, legs out the back through their slots.
3. Slide the DAC into its grooves from the back, jack down.
4. Plug the USB plug into the charger's upper port and slide the charger in from the back.
5. Lay the ESP32 on its shelf from above, USB end at the back.
6. Lay the wires along their routes, slide the lid in from the back and screw the back plate on, which locks it.

![Inside before the lid goes on: the ESP32 on its shelf over the charger, the DAC's wires on the left; right, the antenna end with the button's two wires](photos/inside.jpg)

## 7. Use it

Plug it into a wall socket and the DAC's jack into your amplifier's line input. Paired phones connect by themselves
when in range.

- **Press** the button to play or pause.
- **Hold** it for 3 seconds to pair another phone: two rising notes, then it's visible for 2 minutes.
- Connect another paired phone or laptop and it takes over from the one playing.

## Next

- How it behaves and why: [design.md](design.md).
- Entities and MQTT topics: [home-assistant.md](home-assistant.md).
- Later updates go over Wi-Fi with `./flash.sh`: see [updates and troubleshooting](maintenance.md).
