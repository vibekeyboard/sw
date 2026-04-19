This project is named Vibe Keyboard. Its core design goal is to provide Claude Code with an external physical device to accelerate the user's vibe-coding experience.

A Bridge Server runs on the PC that the device is connected to, handling communication between Claude Code and the hardware. **The project is currently focused on the UI/interaction layer of the hardware device.**

The project is built around an ESP32-S2F main controller, with a screen, 8 mechanical keys, a 3-pin rotary switch, and one WS2816 LED under each mechanical key. The ESP32-S2 is enumerated on the host as a USB serial device for communication.

The firmware uses esp-idf, and the screen UI uses lvgl. For peripheral drivers, first search GitHub for existing components and only implement your own if none is available.

Hardware pinout is documented in `hardware.md`.

The ESP32-S2 serial port is already connected for firmware flashing and debugging. The serial device is `/dev/cu.usbserial-5B0B0251311`. Unless fonts or similar assets need to be reflashed, only the app partition needs to be flashed each time (instead of the full flash).
