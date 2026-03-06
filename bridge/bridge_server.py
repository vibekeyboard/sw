#!/usr/bin/env python3
"""VibeKeyboard Bridge Server — USB CDC communication with ESP32-S2 device."""

import argparse
import json
import sys

import serial
import serial.tools.list_ports

ESPRESSIF_VID = 0x303A


class BridgeServer:
    def __init__(self, port=None, baudrate=115200):
        self.port = port
        self.baudrate = baudrate
        self.ser = None

    def connect(self):
        if not self.port:
            self.port = self._find_device()
        self.ser = serial.Serial(self.port, self.baudrate, timeout=1)
        print(f"Connected to {self.port}")

    def disconnect(self):
        if self.ser and self.ser.is_open:
            self.ser.close()
            print("Disconnected")

    def send_tool_activity(self, session_id, badge_color, toolname, tool_args, tool_results=None):
        msg = {
            "cmd": "tool",
            "sid": session_id,
            "color": badge_color,
            "name": toolname,
            "args": tool_args,
            "results": tool_results or [],
        }
        self._send_json(msg)

    def send_led(self, led_id, r, g, b):
        msg = {"cmd": "led", "id": led_id, "r": r, "g": g, "b": b}
        self._send_json(msg)

    def send_mode(self, mode):
        """mode: 'plan' / 'bypass' / 'accept' / 'none'"""
        self._send_json({"cmd": "mode", "mode": mode})

    def _send_json(self, obj):
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        self.ser.write(line.encode("utf-8"))
        self.ser.flush()

    @staticmethod
    def _find_device():
        for port in serial.tools.list_ports.comports():
            if port.vid == ESPRESSIF_VID:
                print(f"Found Espressif device: {port.device} ({port.description})")
                return port.device
        print("No Espressif USB device found. Available ports:")
        for port in serial.tools.list_ports.comports():
            print(f"  {port.device}: {port.description} (VID={port.vid:#06x})" if port.vid else f"  {port.device}: {port.description}")
        sys.exit(1)


def demo_cli(bridge):
    """Interactive demo: send test tool activities."""
    print("\nVibeKeyboard Bridge — Interactive Demo")
    print("Commands:")
    print("  t  — send a test tool activity")
    print("  s  — set session name")
    print("  l  — set LED color")
    print("  m  — set Claude Code mode")
    print("  q  — quit\n")

    demo_tools = [
        ("Read", "main/ui.c", "4EC9B0", ["Read 287 lines"]),
        ("Edit", "main/ui.c", "4EC9B0", ["+12 -3 lines"]),
        ("Bash", "idf.py build", "4EC9B0", ["Build passed"]),
        ("Grep", '"LV_FLEX", main/*.c', "4EC9B0", ["Found 8 matches"]),
        ("Bash", "npm test", "F44747", ["2 tests failed"]),
    ]
    tool_idx = 0

    while True:
        try:
            cmd = input("> ").strip().lower()
        except (EOFError, KeyboardInterrupt):
            print()
            break

        if cmd == "q":
            break
        elif cmd == "t":
            name, args, color, results = demo_tools[tool_idx % len(demo_tools)]
            bridge.send_tool_activity("vibekeyboard — demo", color, name, args, results)
            print(f"  Sent: {name}({args})")
            tool_idx += 1
        elif cmd == "s":
            try:
                name = input("  session name: ").strip()
            except (EOFError, KeyboardInterrupt):
                print()
                continue
            if name:
                bridge.send_tool_activity(name, "4EC9B0", "Session", "update", [f"Switched to {name}"])
                print(f"  Session set to: {name}")
        elif cmd == "l":
            try:
                lid = int(input("  LED id (0-7): "))
                r = int(input("  R (0-255): "))
                g = int(input("  G (0-255): "))
                b = int(input("  B (0-255): "))
            except (ValueError, EOFError, KeyboardInterrupt):
                print("  Invalid input")
                continue
            bridge.send_led(lid, r, g, b)
            print(f"  LED {lid} set to ({r},{g},{b})")
        elif cmd == "m":
            try:
                mode = input("  mode (plan/bypass/accept/none): ").strip().lower()
            except (EOFError, KeyboardInterrupt):
                print()
                continue
            if mode in ("plan", "bypass", "accept", "none"):
                bridge.send_mode(mode)
                print(f"  Mode set to: {mode}")
            else:
                print("  Invalid mode. Use plan/bypass/accept/none")
        else:
            print("  Unknown command. Use t/s/l/m/q")


def main():
    parser = argparse.ArgumentParser(description="VibeKeyboard Bridge Server")
    parser.add_argument("--port", "-p", help="Serial port (auto-detect if omitted)")
    parser.add_argument("--baud", "-b", type=int, default=115200, help="Baud rate")
    args = parser.parse_args()

    bridge = BridgeServer(port=args.port, baudrate=args.baud)
    bridge.connect()
    try:
        demo_cli(bridge)
    finally:
        bridge.disconnect()


if __name__ == "__main__":
    main()
