# Design

The receiver is a Bluetooth audio sink on a classic ESP32 without PSRAM. Bluetooth works on its own, Wi-Fi adds
updates and MQTT adds Home Assistant. It is written for plain ESP-IDF: my first version, on Arduino with
[ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) plus Wi-Fi and MQTT, was left with about 27 KB of memory,
crashed now and then and paused the audio every second.

## Bluetooth, Wi-Fi and MQTT in one ESP32

**Memory is the first limit.** Only Bluetooth Classic is switched on, and the memory reserved for Bluetooth LE is
given back. Wi-Fi gets fewer buffers and the network stack fewer sockets. About 57 KB stays free while it plays.

**Wi-Fi and Bluetooth share one radio.** Whenever Wi-Fi takes it, audio arrives late. So Wi-Fi sleeps between the
router's beacons, and the audio goes through a buffer that holds 90 ms before it starts playing: that is how late a
phone's packets were measured to arrive. During an update the phone is dropped, because there isn't air time for
both.

**The phone and the DAC run on different clocks.** When the phone's runs ahead the buffer fills up, and a packet is
dropped rather than letting the delay grow.

**Both radios starting together is the hardest moment for the power supply,** and a weak charger browns out right
there. So Wi-Fi starts 2 s after Bluetooth, and at reduced power until it is connected. Just plugged in, or after a
brownout, the receiver waits 1.5 s before it starts anything.

## Pairing and connecting

**It is visible only in pairing mode.** Holding the button for 3 seconds drops the current phone and makes the
receiver visible for 2 minutes, or until a phone connects; two rising notes say so. With no phone paired yet, it
starts in pairing mode.

**A device that was never paired doesn't get in,** even if it knows the receiver's address. Bluetooth pairs such a
device without asking the firmware, so the firmware takes the pairing back the moment it is made, which also drops
the link.

**It calls its phones back.** At power-on, and when a phone is lost (out of range, not disconnected on purpose), it
calls the last two phones in turn, every 10 s for 2 minutes, like a car stereo.

**The newest device wins.** It plays one device at a time: pick the receiver on the laptop while the phone plays,
and it drops the phone and connects the laptop. The dropped device is refused for 15 s, so the two can't keep taking
turns, and it isn't called back. A paired device that opens a link for something other than audio takes over too:
the Bluetooth stack gives the firmware nothing to tell the two apart.

**Off means off.** Switched off in Home Assistant, it drops the phone, is invisible and refuses connections, for
instance while the amplifier plays something else. The setting is kept in the ESP32, so after a power cut it comes
back as it was. Holding the button switches it on again.

## Sound

**The volume is set in the receiver, not in the phone.** A phone that can't control a receiver's volume turns the
sound down by shrinking it before sending, which loses resolution. Here the phone always sends at full level and
reports where its slider is, and the receiver scales the samples right before the DAC, over 50 dB. The DAC gets 32-bit
words, so turning down costs none of the 16 bits. When a phone goes, the volume returns to full for the next one, and
what the gone phone still had in the buffer is dropped: played at the new volume, the last tenth of a second of a
phone that was turned down came out at full volume.

**The quality is up to the sender.** SBC is the only codec ESP-IDF can receive. The receiver accepts every SBC
setting, and what the phone chose shows in Home Assistant: 328 kbit/s is the usual best, Linux's SBC-XQ reaches 450
to 550.

**Playing or paused comes from the phone itself,** where it reports it. The audio stream alone doesn't tell: phones
keep it open for about 3 s after a pause.

**Some DAC boards cut the treble.** A switch raises it again: see
[Troubleshooting](maintenance.md#troubleshooting).

## Staying up

**A hang restarts it.** ESP-IDF's watchdog only logs by default, so a hang would last until someone replugs the
receiver. Here the watchdog restarts it, and so do 5 minutes without MQTT while nothing plays. How it last started,
with a crash summary, shows in Home Assistant.

**A failed update undoes itself.** A new version that doesn't get onto the network within 2 minutes is rolled back.

## The button

Two pieces held by a screw through the case wall: a plunger inside, a head outside. A one-piece cap slipped off the
switch.
