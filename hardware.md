This project is a hardware keyboard with a 3.5" display and backlight. It has 8 mechanical keys and a 3-way rotary switch. The main controller is an ESP32-S2F and the display is driven by an ILI9488 at 320x480 resolution in landscape orientation.

It connects to a PC over USB and presents itself as a serial device via the USB device peripheral built into the ESP32-S2 (an emulated USB interface).

## Main Chip

ESP32-S2F

## Display

Controller: ILI9488

Resolution: 320x480

Orientation: Landscape (480x320)

### Key IO

Note: /CS is tied low (always enabled) and /RD is tied high (always disabled).

| Pin                           | MCU IO                                                       |
| ----------------------------- | ------------------------------------------------------------ |
| DB0                           | GPIO9                                                        |
| DB1                           | GPIO7                                                        |
| DB2                           | GPIO6                                                        |
| DB3                           | GPIO5                                                        |
| DB4                           | GPIO4                                                        |
| DB5                           | GPIO3                                                        |
| DB6                           | GPIO2                                                        |
| DB7                           | GPIO1                                                        |
| RST                           | GPIO18                                                       |
| RS                            | GPIO17                                                       |
| /WR                           | GPIO16                                                       |
| LEDK1/K2/K3 (LED cathode end) | GPIO14 (all three are switched through an S8055 driven by GPIO14) |

## Rotary Switch

Active low.

### Key IO

| Pin   | MCU IO |
| ----- | ------ |
| LEFT  | GPIO34 |
| RIGHT | GPIO39 |
| CLICK | GPIO33 |

## Keys and Key Backlight

Layout, WS2816B LED pin routing, and key pin assignments. Pressing a key closes the circuit to GND.

The first WS2816 DIN is driven by GPIO36.

| (1,1)<br />WS2816 - DIN: GPIO36, DOUT: (1,2) DIN<br />KEY: GPIO8, GND | (1,2)<br />WS2816 - DIN: (1,1) DOUT; DOUT: (1,3) DIN<br />KEY: GPIO10, GND | (1,3)<br />WS2816 - DIN: (1,2) DOUT; DOUT: (1,4) DIN<br />KEY: GPIO11, GND | (1,4)<br />WS2816 - DIN: (1,3) DOUT; DOUT: (2,1) DIN<br />KEY: GPIO12, GND |
| ------------------------------------------------------------ | ------------------------------------------------------------ | ------------------------------------------------------------ | ------------------------------------------------------------ |
| (2,1)<br />WS2816 - DIN: (1,4) DOUT; DOUT: (2,2) DIN<br />KEY: GPIO37, GND | (2,2)<br />WS2816 - DIN: (2,1) DOUT; DOUT: (2,3) DIN<br />KEY: GPIO38, GND | (2,3)<br />WS2816 - DIN: (2,2) DOUT; DOUT: (2,4) DIN<br />KEY: GPIO35, GND | (2,4)<br />WS2816 - DIN: (2,3) DOUT; DOUT: NC<br />KEY: GPIO13, GND |
