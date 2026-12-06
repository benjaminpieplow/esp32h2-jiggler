# esp32h2-jiggler

AI Disclaimer: This project is *hella* vibe-coded. Documentation is mixed, because I find LLMs just too 😀 fucking 🙌🏻 flamboyant 🧑🏻‍🩰 when writing docs, but I am also too lazy to format tables in markdown.

## Overview

The ESP-Jiggler emulates a PC mouse, and moves the cursor to the left, then to the right, every 3 minutes. You can adjust the distance in `config.h` (hint: this project includes a GitHub build pipeline, so you can fork it, update it, and build your own firmware, without downloading any tools). 

## My whole damn life story

This project solves a simple problem plaguing modern office spaces; a co-worker comes over to your desk and asks a "quick question", you talk for a few minutes and your PC locks. Now you have to remember the password you changed a week ago, and there is yet another context switch before you can get back to work. It's a small inconvenience, and luckily, an esy fix - just move the mouse every few minutes! I noticed the habit building in my co-workers, an obsessive tick to poke their mouse every few minutes to prevent their PC from going to sleep, and I thought, hey - I bet I can automate that.

Here we are 😉

Before I rant any further, I want to address the elephant in the room: information security. These auto-lock policies exist for a reason, so if you are going to tamper with them, make sure you know what you are doing.

- This device effectively creates a "trusted zone" around it. When you are in its proximity, you are solely responsible for locking your PC. You should be doing this already.
- This device is not intended for use in home-office. It could, *theoretically* be used to keep your PC active while you are faffing off, but that is not its intended purpose; namely the problem it solves (pesky coworkers) does not exist in my Cave of Productivity. If you're going to do it anyways, grab a cheaper ESP and power it over USB.
- Bluetooth is not an implicitly secure protocol. I put in *some* effort to check for common errors (like using static private keys) but I am also quite lazy; notably the project does not encrypt flash so if you lose the ESP32, you have a problem and need to unpair that mouse.
- If you work somewhere that needs to guard against malicious state actors, this project is **not** for you. Talk to your infosec team and tell them to stop solving a human problem with human measures; they need a technology like [WAVE ID](https://www.rfideas.com/products/readers): proximity-based smart cards that lock their PC when they wander off to the coffee machine, in the same device as the card they need to access the building doors.

This project is designed to run on an ESP32-H2, which can be purchased from AliExpress for a favorably low price. The H2 model was chosen specifically, because it includes a built-in LiPo battery charger and has incredibly low standby power consumption, making it an easy gadget to stuff into a drawer and mostly forget about. This power mode is only leveraged when using the ESP-compiled firmware (the Arduino IDE toolchain does not support it). I have not tested this yet, as I do not own any precision voltage/current monitoring tools.

## Behaviour

| Action | Result |
|---|---|
| First boot (nothing paired) | Pairing mode until the first host pairs (LED: short blue blink every second) |
| Short press **BOOT** | Jiggle right now (for testing) |
| Hold **BOOT** ≥ 3 s | LED turns solid blue. Release to open pairing mode for 120 s |
| Hold **BOOT** ≥ 10 s | LED turns solid red. Release to forget all hosts, then pairing mode starts |
| New host paired | Green flash, pairing mode ends |

- It shows up as **"ESP Mouse"** (HID mouse, Just Works pairing, bonded).
- Up to 3 hosts can be connected at the same time, and 5 can be remembered. Each jiggle goes to every connected host.
- Outside pairing mode the device advertises as non-discoverable. Only hosts it has already paired with can reconnect. If any other host pairs anyway, its bond is deleted and it is disconnected.

## Power

- **Deep sleep is not used**, because it turns the radio off and the host would see the mouse disconnect every time.
- Instead the chip uses **automatic light sleep** (`CONFIG_PM_ENABLE` + tickless idle + `CONFIG_BT_LE_SLEEP_ENABLE`). It sleeps between BLE connection events and wakes on the 3-minute timer or on the BOOT button.
- About 8 s after a host connects, the device asks for a slow connection: 90–120 ms interval, slave latency 4. That lets it skip most radio events while idle.
- When every remembered host is connected, the device stops advertising. While a remembered host is missing, it advertises quickly (30–50 ms) for 30 s, then once per second.
- TX power is +3 dBm instead of the default +9 dBm.
- The LED is off except while pairing. On a DevKit, the board itself (power LED, USB-UART bridge, the WS2812's own idle current) will draw more than the chip. On battery, that hardware is where the next savings are.
- The BLE sleep clock is the main crystal, which is the reliable choice without an external 32.768 kHz crystal. A board with that crystal could switch to it in menuconfig for lower sleep current.

## Arduino IDE

Open `esp-jiggle.ino`; the folder already has the name the Arduino IDE expects. The sketch uses `ble_mouse.c`, `ble_mouse.h`, `status_led.h` and `config.h` from the same folder. It needs Arduino core **esp32 3.3.x** and no extra libraries.

Tools menu:
- Board: **ESP32H2 Dev Module**
- Zigbee Mode: **Disabled**
- Partition Scheme: **Default 4MB with spiffs** (or Huge APP)
- Erase All Flash Before Sketch Upload: **Enabled** for the first upload only (this clears the old Zigbee data), then **Disabled**. If you leave it on, every upload deletes the pairings, and you'll have to remove "ESP Mouse" from Windows and pair it again.

**Power caveat:** the Arduino core's prebuilt configuration for the H2 has power management and BLE sleep turned off (`CONFIG_PM_ENABLE`, `CONFIG_BT_LE_SLEEP_ENABLE`), and a sketch can't change that. The Arduino build therefore keeps the CPU awake: expect milliamps instead of the sub-milliamp average of the ESP-IDF build. Everything else behaves the same.

## Flashing the prebuilt binary (no install needed)

Download `esp-jiggle-esp32h2.bin` from the [latest release](https://github.com/benjaminpieplow/esp32h2-jiggler/releases/latest). It is a merged image (bootloader + partition table + app). `SHA256SUMS.txt` next to it has the checksum.

1. Open <https://espressif.github.io/esptool-js/> in Chrome or Edge.
2. Set the baud rate to 460800, click **Connect** and pick the board's COM port. The log shows the detected chip; it must say **ESP32-H2**.
3. Use flash address **0x0**, choose the `.bin` file, click **Program**.
4. Press **RESET** on the board (or unplug and replug it).
5. Pair it on the PC: *Settings → Bluetooth & devices → Add device → Bluetooth → "ESP Mouse"*.

If the board doesn't enter download mode by itself: hold BOOT, tap RESET, release BOOT, then connect.

## Building from source

Needs ESP-IDF v5.5.x.

```
idf.py set-target esp32h2
idf.py build
idf.py -p COMx flash monitor
```

Timings, pins and connection parameters are in `main/config.h`.
The pins (BOOT = GPIO9, LED = GPIO8) are the same on the C6 and C3 DevKits. For those chips, only `set-target` changes.

## GitHub build pipeline

`.github/workflows/firmware.yml` builds the ESP-IDF firmware on every push and pull request. The `.bin` is attached to each run as an artifact (Actions tab → the run → *Artifacts*), so a fork can change `main/config.h`, push, and download its own build.

To publish a release, push a version tag:

```
git tag v1.0.0
git push origin v1.0.0
```

The workflow builds the tag and creates a GitHub Release with the merged `.bin` and its checksum. Tags with a hyphen (`v1.1.0-rc1`) become pre-releases. The firmware reports the tag as its app version (`git describe`).

## Files

- `main/main.c`: power management, 3-minute jiggle task, BOOT button handling
- `main/ble_mouse.c`: NimBLE HID-over-GATT mouse, pairing/bond logic, advertising, connection parameters
- `main/status_led.c`: minimal WS2812 driver (RMT is on only while sending, so it doesn't block sleep)
- `main/config.h`: all tunables
- `sdkconfig.defaults`: BLE + low-power configuration
