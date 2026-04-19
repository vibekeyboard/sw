# VibeKeyboard

English | [简体中文](README_zh.md)

> **A Claude Code Keyboard, built with Claude Code!**

ESP32-S2F 8-key mechanical keyboard firmware with an ILI9488 3.5" display, WS2816B RGB backlight, rotary switch, and USB CDC serial communication.

See an early demo of the device in action: [@latyasobaka on X](https://x.com/latyasobaka/status/2030690581886689733).

## Gallery

| | |
| --- | --- |
| ![Ready to vibe](assets/figure1.jpeg) | ![AskUserQuestion](assets/figure2.jpeg) |
| ![Multi-question ask](assets/figure3.jpeg) | ![Permission prompt](assets/figure4.jpeg) |

## Origin

This project started as a gift. My friends and I are all big fans of Claude Code, and I wanted to build something special for them — a little physical companion that makes vibe-coding with Claude Code even more fun. That's why a dedicated "gift build" flow exists (see the [Gift Build](#gift-build) section below) to customize the firmware for a specific recipient.

## Contributing

Contributions are very welcome! If you're into Claude Code and enjoy hacking on hardware, come build the Claude Code hardware peripheral ecosystem with us — new features, bug fixes, peripheral drivers, UI ideas, and completely new device designs are all encouraged. Open an issue to discuss larger changes, or send a pull request directly for focused improvements.

## Companion Bridge

This project relies on the [cc-remote-control-server](https://github.com/ly0/cc-remote-control-server) project to bridge Claude Code and the hardware device. If you prefer a different integration, you can also write your own `bridge_server.py` to customize how the host interacts with the device.

## Hardware

- **MCU:** ESP32-S2F
- **Display:** ILI9488 320x480 (landscape), i8080 8-bit parallel interface
- **Keys:** 8 mechanical keys + 3-way rotary switch (left/right/press)
- **Backlight:** 8 WS2816B RGB LEDs, daisy-chained
- **Comms:** USB CDC serial

See [hardware.md](hardware.md) for detailed pin assignments.

## Build

### 1. Install ESP-IDF v5.4

```bash
mkdir -p ~/esp && cd ~/esp
git clone -b v5.4.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s2
```

### 2. Activate the ESP-IDF environment

Run this in every new terminal:

```bash
source ~/esp/esp-idf/export.sh
```

### 3. Set the target chip

Run this once before the first build:

```bash
cd /path/to/vibekeyboard
idf.py set-target esp32s2
```

### 4. Build

```bash
idf.py build
```

Managed components (ILI9488 driver, LVGL, TinyUSB, LED Strip) are downloaded to `managed_components/` automatically on the first build.

### 5. Flash

Flash the full image (bootloader + partition table + app) to the device:

```bash
idf.py flash
```

Or specify a serial port:

```bash
idf.py -p /dev/ttyUSB0 flash
```

Once the bootloader and partition table are already on the device and you are only iterating on firmware, you can flash the application partition only — this is much faster because it skips the bootloader and partition-table writes and leaves other partitions (such as fonts) untouched:

```bash
idf.py app-flash
```

### 6. View logs

```bash
idf.py monitor
```

Flash and monitor in one step:

```bash
idf.py flash monitor
```

## Gift Build

To build a personalized firmware with the gift layer enabled (custom splash / recipient name), layer `sdkconfig.gift` on top of the defaults:

```bash
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.gift" build
```

`sdkconfig.gift` enables `CONFIG_GIFT_MODE` and sets `CONFIG_GIFT_RECIPIENT` to the recipient's name. Edit `sdkconfig.gift` to customize the message before building. After building, flash as usual with `idf.py flash` or `idf.py app-flash`.

## USB Serial Protocol

The device reports key events over USB CDC serial in JSON format:

**Key events:**
```json
{"type":"key","id":0,"state":"press"}
{"type":"key","id":0,"state":"release"}
```

**Rotary events:**
```json
{"type":"rotary","dir":"left"}
{"type":"rotary","dir":"right"}
{"type":"rotary","dir":"click"}
```

**LED control command (PC -> device):**
```json
{"cmd":"led","id":0,"r":255,"g":0,"b":0}
```

## Project Layout

```
vibekeyboard/
├── CMakeLists.txt
├── sdkconfig.defaults
├── main/
│   ├── CMakeLists.txt
│   ├── idf_component.yml    # Managed component dependencies
│   ├── main.c               # Entry point
│   ├── display.c/h          # ILI9488 + LVGL
│   ├── keys.c/h             # Key scanning
│   ├── leds.c/h             # WS2816B LED
│   └── usb_serial.c/h       # USB CDC serial
└── managed_components/       # Auto-downloaded, not committed
```
